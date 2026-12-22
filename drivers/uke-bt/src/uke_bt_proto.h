// SPDX-License-Identifier: MIT
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_bt_u8;
typedef UINT16 uke_bt_u16;
typedef UINT32 uke_bt_u32;
typedef INT32  uke_bt_s32;
#else
#include <stdint.h>
typedef uint8_t  uke_bt_u8;
typedef uint16_t uke_bt_u16;
typedef uint32_t uke_bt_u32;
typedef int32_t  uke_bt_s32;
#endif

/* H4 UART packet types */
#define UKE_BT_H4_CMD               0x01U
#define UKE_BT_H4_ACL               0x02U
#define UKE_BT_H4_SCO               0x03U
#define UKE_BT_H4_EVT               0x04U
#define UKE_BT_RX_RING_SIZE 4096U
#define UKE_BT_RX_WORD_BUDGET 64U
#define UKE_BT_RX_DRAIN_MAX_BATCHES 16U
#define UKE_BT_S_CMD_START_READ     0x08000000U
#define UKE_BT_S_IRQ_CMD_MASK       0x3FU /* Done, overrun, illegal, failure, cancel, abort */
#define UKE_BT_S_IRQ_FIFO_RD_ERR    (1U << 24)
#define UKE_BT_S_IRQ_FIFO_WR_ERR    (1U << 25)
#define UKE_BT_RX_FAULT_MASK        (UKE_S_IRQ_ERR_MASK | UKE_BT_S_IRQ_FIFO_RD_ERR | \
                                     UKE_BT_S_IRQ_FIFO_WR_ERR | UKE_BT_S_IRQ_CMD_MASK)
#define UKE_BT_RX_IRQ_MASK          (UKE_S_IRQ_RX_DATA_MASK | UKE_BT_RX_FAULT_MASK)
#define UKE_SE_IRQ_EN_S_ONLY        0x00000008U

static inline uke_bt_u32 UkeBtRxRingUsed(uke_bt_u32 Write, uke_bt_u32 Read)
{
    return (Write - Read) & (UKE_BT_RX_RING_SIZE - 1U);
}

static inline uke_bt_u32 UkeBtRxWordBytes(uke_bt_u32 BytesLeft)
{
    return BytesLeft > 4U ? 4U : BytesLeft;
}

static inline int UkeBtRxUsesIrq(int resourcePresent)
{
    return resourcePresent != 0;
}

static inline int UkeBtRxWorkPending(uke_bt_u32 read, uke_bt_u32 write, int masked, int live)
{
    return read != write || (masked && live);
}

typedef uke_bt_u32 (*UKE_BT_RX_DRAIN_BATCH)(void *context, int *pending);

static inline uke_bt_u32 UkeBtRxDrainBatches(UKE_BT_RX_DRAIN_BATCH drainBatch, void *context)
{
    uke_bt_u32 total = 0U;
    int pending = 1;

    for (uke_bt_u32 i = 0U; i < UKE_BT_RX_DRAIN_MAX_BATCHES && pending; ++i) {
        total += drainBatch(context, &pending);
    }
    return total;
}

#define UKE_BT_IBS_WAKE_IND         0xFDU
#define UKE_BT_IBS_SLEEP_IND        0xFEU
#define UKE_BT_IBS_WAKE_ACK         0xFCU

typedef struct _UKE_BT_RX_IO {
    uke_bt_u32 (*Read)(void *Context, uke_bt_u32 Register);
    void (*Write)(void *Context, uke_bt_u32 Register, uke_bt_u32 Value);
    void (*Stall)(void *Context);
} UKE_BT_RX_IO;

typedef enum _UKE_BT_IRQ_ACTION {
    UkeBtIrqNotPending,
    UkeBtIrqReceive,
    UkeBtIrqQuiesced,
    UkeBtIrqMaskFailed
} UKE_BT_IRQ_ACTION;

typedef struct _UKE_BT_RX_SNAPSHOT {
    uke_bt_u32 GeniStatus;
    uke_bt_u32 SIrqStatus;
    uke_bt_u32 SIrqEn;
    uke_bt_u32 FifoStatus;
    uke_bt_u32 GeniIos;
    uke_bt_u32 SeIrqEn;
    uke_bt_u32 MIrqStatus;
    uke_bt_u32 MIrqEn;
} UKE_BT_RX_SNAPSHOT;

typedef struct _UKE_BT_RX_WATCHDOG_STATE {
    uke_bt_u32 LastIsrEntries;
    int SawPending;
} UKE_BT_RX_WATCHDOG_STATE;

int UkeBtRxNeedsRecovery(uke_bt_u32 GeniStatus, uke_bt_u32 SIrqStatus);
int UkeBtRxNeedsService(const UKE_BT_RX_SNAPSHOT *Snapshot, int Masked, int ArmIrq);
int UkeBtRxWatchdogMissedIrq(UKE_BT_RX_WATCHDOG_STATE *State,
                            const UKE_BT_RX_SNAPSHOT *Snapshot, uke_bt_u32 IsrEntries);
int UkeBtQuiesceUartIrqs(const UKE_BT_RX_IO *Io, void *Context);
UKE_BT_IRQ_ACTION UkeBtUartClaimIrq(const UKE_BT_RX_IO *Io, void *Context,
                                  int ReceiveEnabled, uke_bt_u32 *Sources);
void UkeBtRxMaskIrq(const UKE_BT_RX_IO *Io, void *Context);
int UkeBtRxStageFifo(const UKE_BT_RX_IO *Io, void *Context, uke_bt_u32 Sources,
                     uke_bt_u8 *Ring, uke_bt_u32 Read, uke_bt_u32 *Write, int ArmIrq);
int UkeBtRxStopAndFlush(const UKE_BT_RX_IO *Io, void *Context, uke_bt_u32 *Sources);
int UkeBtRxStartSequencer(const UKE_BT_RX_IO *Io, void *Context);

typedef enum _UKE_BT_IBS_HOST_TX {
    UkeBtIbsHostAwake,
    UkeBtIbsHostAsleep,
    UkeBtIbsHostWaking
} UKE_BT_IBS_HOST_TX;

typedef struct _UKE_BT_IBS_STATE {
    UKE_BT_IBS_HOST_TX HostTx;
    int PeerTxAwake;
} UKE_BT_IBS_STATE;

#define UKE_BT_RX_WATCHDOG_MS 500U
#define UKE_BT_RX_WATCHDOG_ASLEEP_MS 1500U

typedef uke_bt_s32 (*UKE_BT_RADIO_INIT)(void *Context);
typedef void (*UKE_BT_RADIO_RESET)(void *Context);

uke_bt_s32 UkeBtStartRadio(void *Context, UKE_BT_RADIO_INIT Init, UKE_BT_RADIO_RESET Reset, uke_bt_s32 CancelStatus);
uke_bt_u32 UkeBtRxWatchdogDelay(const UKE_BT_IBS_STATE *Ibs, int IrqHealthy, int Activity);

void UkeBtIbsReceive(UKE_BT_IBS_STATE *State, uke_bt_u8 Byte);
int UkeBtIbsWakeRequired(const UKE_BT_IBS_STATE *State, int CtsBlocked);
int UkeBtIbsFinishWake(UKE_BT_IBS_STATE *State);

/* HCI events & opcodes */
#define UKE_BT_EVT_CMD_COMPLETE     0x0EU
#define UKE_BT_EVT_CMD_STATUS       0x0FU
#define UKE_BT_EVT_VENDOR           0xFFU

#define UKE_BT_OP_HCI_RESET         0x0C03U
#define UKE_BT_OP_READ_FEATURES     0x1003U
#define UKE_BT_OP_READ_EXT_FEATURES 0x1004U
#define UKE_BT_OP_WRITE_LE_HOST     0x0C6DU
#define UKE_BT_OP_LE_READ_FEATURES  0x2003U
#define UKE_BT_OP_LE_READ_ADV_TX_PWR 0x2007U
#define UKE_BT_OP_READ_BD_ADDR      0x1009U
#define UKE_BT_OP_QCA_EDL           0xFC00U
#define UKE_BT_OP_QCA_PRE_SHUTDOWN  0xFC08U
#define UKE_BT_OP_QCA_WRITE_BD_ADDR 0xFC14U
#define UKE_BT_OP_QCA_DISABLE_LOG   0xFC17U
#define UKE_BT_OP_QCA_SET_BAUD      0xFC48U

#define UKE_BT_HCI_ERR_CMD_DISALLOWED 0x0CU

#define UKE_BT_LE_TX_PWR_PROBE_RETRIES 3U
#define UKE_BT_LE_TX_PWR_CMD_RETRIES   4U
#define UKE_BT_LE_TX_PWR_RETRY_MS      25U
#define UKE_BT_LE_TX_PWR_WAIT_MS       250U

/* QCA EDL sub-opcodes */
#define UKE_BT_EDL_PATCH_VER_REQ    0x19U
#define UKE_BT_EDL_PATCH_TLV_REQ    0x1EU
#define UKE_BT_EDL_PATCH_CONFIG     0x28U
#define UKE_BT_EDL_MAX_SEG_SIZE     243U

#define UKE_BT_EDL_TAG_BD_ADDR      2U
#define UKE_BT_EDL_TAG_HCI          17U
#define UKE_BT_EDL_TAG_DEEP_SLEEP   27U

#define UKE_BT_DL_MODE_NONE         0U
#define UKE_BT_DL_MODE_SKIP_VSE     1U
#define UKE_BT_DL_MODE_SKIP_CC      2U
#define UKE_BT_DL_MODE_SKIP_VSE_CC  3U

/* QCA baudrate codes (btqca.h) */
#define UKE_BT_QCA_BAUD_115200      0x00U
#define UKE_BT_QCA_BAUD_230400      0x05U
#define UKE_BT_QCA_BAUD_460800      0x07U
#define UKE_BT_QCA_BAUD_921600      0x0AU
#define UKE_BT_QCA_BAUD_1000000     0x0BU
#define UKE_BT_QCA_BAUD_2000000     0x0DU
#define UKE_BT_QCA_BAUD_3000000     0x0EU
#define UKE_BT_QCA_BAUD_3200000     0x11U

#define UKE_BT_MAX_HCI_PKT_LEN      2048U

typedef struct _UKE_BT_SOC_VER {
    uke_bt_u32 ProductId;
    uke_bt_u16 PatchVer;
    uke_bt_u16 RomVer;
    uke_bt_u32 SocId;
    uke_bt_u32 SocVerCombined;
    uke_bt_u8  RomVerByte;
} UKE_BT_SOC_VER;

typedef enum _UKE_BT_H4_STATE {
    UkeBtH4Type = 0,
    UkeBtH4Hdr  = 1,
    UkeBtH4Body = 2
} UKE_BT_H4_STATE;

typedef struct _UKE_BT_H4_PARSER {
    UKE_BT_H4_STATE State;
    uke_bt_u8       PktType;
    uke_bt_u32      HdrNeed;
    uke_bt_u32      ExpectedLen;
    uke_bt_u32      Pos;
    uke_bt_u32      IbsIgnored;
    uke_bt_u32      SyncDrops;
    uke_bt_u8       Buf[UKE_BT_MAX_HCI_PKT_LEN];
} UKE_BT_H4_PARSER;

typedef void (*UKE_BT_H4_PKT_CB)(
    void *Context,
    uke_bt_u8 PktType,
    const uke_bt_u8 *Payload,
    uke_bt_u32 PayloadLen
);

void UkeBtH4ParserInit(UKE_BT_H4_PARSER *Parser);
void UkeBtH4ParserResetFrame(UKE_BT_H4_PARSER *Parser);

void UkeBtH4ParserFeed(
    UKE_BT_H4_PARSER *Parser,
    const uke_bt_u8 *Bytes,
    uke_bt_u32 Len,
    UKE_BT_H4_PKT_CB Callback,
    void *Context
);

int UkeBtBaudToQcaCode(uke_bt_u32 BaudRate, uke_bt_u8 *OutCode);

uke_bt_u32 UkeBtBuildHciCmd(
    uke_bt_u16 Opcode,
    const uke_bt_u8 *Params,
    uke_bt_u8 ParamLen,
    uke_bt_u8 *OutWire,
    uke_bt_u32 OutCap
);

uke_bt_u32 UkeBtBuildEdlVerReq(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildSetBaudCmd(uke_bt_u8 QcaBaudCode, uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildPatchConfigCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildTlvSegCmd(const uke_bt_u8 *Seg, uke_bt_u8 SegLen, uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildDisableLogCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildHciResetCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildWriteLeHostCmd(uke_bt_u8 LeSupported, uke_bt_u8 Simultaneous, uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildLeReadAdvTxPowerCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildWriteBdAddrCmd(const uke_bt_u8 BdAddr[6], uke_bt_u8 *OutWire, uke_bt_u32 OutCap);
uke_bt_u32 UkeBtBuildPreShutdownCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap);

/* Startup uses synchronous commands only. A successful Command Status
 * acknowledges acceptance, never completion. */
typedef enum _UKE_BT_REPLY {
    UkeBtReplyPending,
    UkeBtReplySuccess,
    UkeBtReplyRejected
} UKE_BT_REPLY;

typedef enum _UKE_BT_ADV_TX_PWR_ACTION {
    UkeBtAdvTxPwrPass = 0,
    UkeBtAdvTxPwrRetry,
    UkeBtAdvTxPwrDeliver
} UKE_BT_ADV_TX_PWR_ACTION;

UKE_BT_REPLY UkeBtMatchReply(uke_bt_u16 Opcode, uke_bt_u8 EdlCommand,
                             const uke_bt_u8 *Event, uke_bt_u32 Length);
int UkeBtHasLeController(const uke_bt_u8 *Event, uke_bt_u32 Length);
int UkeBtVerifyAddress(const uke_bt_u8 *Event, uke_bt_u32 Length, const uke_bt_u8 Address[6]);
int UkeBtParseLeAdvTxPower(const uke_bt_u8 *Event, uke_bt_u32 Length,
                            uke_bt_u8 *OutStatus, uke_bt_s32 *OutDbm);
int UkeBtIsAdvTxPowerCmd(const uke_bt_u8 *HciCmd, uke_bt_u32 Len);
UKE_BT_ADV_TX_PWR_ACTION UkeBtCheckAdvTxPowerReply(const uke_bt_u8 *Event, uke_bt_u32 Length,
                                                   uke_bt_u32 RetriesLeft, uke_bt_u8 *OutStatus);

/* D0 startup diagnostic. Never retain HCI data, addresses or link keys. */
#define UKE_BT_STARTUP_COMMANDS 80U
typedef struct _UKE_BT_COMMAND_RESULT {
    uke_bt_u16 Opcode;
    uke_bt_u8 Event;
    uke_bt_u8 Status;
} UKE_BT_COMMAND_RESULT;

typedef struct _UKE_BT_STARTUP {
    uke_bt_u32 D0;
    uke_bt_u32 Count;
    uke_bt_u32 Responses;
    uke_bt_u32 LeFlags;
    UKE_BT_COMMAND_RESULT Commands[UKE_BT_STARTUP_COMMANDS];
} UKE_BT_STARTUP;

#define UKE_BT_LE_CONTROLLER        0x01U
#define UKE_BT_LE_HOST_REQUESTED    0x02U
#define UKE_BT_LE_HOST_ACCEPTED     0x04U
#define UKE_BT_LE_HOST_REPORTED     0x08U
#define UKE_BT_LE_FEATURES_READ     0x10U

void UkeBtRecordCommand(UKE_BT_STARTUP *Startup, const uke_bt_u8 *Cmd, uke_bt_u32 Len);
void UkeBtRecordReply(UKE_BT_STARTUP *Startup, const uke_bt_u8 *Event, uke_bt_u32 Len);

int UkeBtParseCmdComplete(
    const uke_bt_u8 *EvtPayload,
    uke_bt_u32 EvtLen,
    uke_bt_u16 ExpectedOpcode,
    const uke_bt_u8 **OutReturnParams,
    uke_bt_u32 *OutReturnLen
);

int UkeBtParseSocVersionResp(
    const uke_bt_u8 *EvtPayload,
    uke_bt_u32 EvtLen,
    UKE_BT_SOC_VER *OutVer
);

int UkeBtInspectRampatch(
    const uke_bt_u8 *FwData,
    uke_bt_u32 FwLen,
    uke_bt_u8 *OutIsElf,
    uke_bt_u8 *OutDlMode
);

int UkeBtPatchNvmBuffer(
    uke_bt_u8 *NvmData,
    uke_bt_u32 NvmLen,
    uke_bt_u8 QcaBaudCode,
    int DisableSleepAndIbs,
    uke_bt_u8 OutNvmBdAddr[6],
    uke_bt_u32 *OutTagsPatched
);
