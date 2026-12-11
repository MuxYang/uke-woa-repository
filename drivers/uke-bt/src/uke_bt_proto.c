// SPDX-License-Identifier: MIT
#include "uke_bt_proto.h"
#include "uke_qup_uart_hw.h"

int UkeBtRxNeedsRecovery(uke_bt_u32 GeniStatus, uke_bt_u32 SIrqStatus)
{
    return (GeniStatus & UKE_GENI_S_ACTIVE) == 0U || (SIrqStatus & UKE_BT_RX_FAULT_MASK) != 0U;
}

int UkeBtRxNeedsService(const UKE_BT_RX_SNAPSHOT *Snapshot, int Masked, int ArmIrq)
{
    return Masked || (ArmIrq && Snapshot->SIrqEn != UKE_BT_RX_IRQ_MASK) ||
           (Snapshot->SIrqStatus & UKE_BT_RX_IRQ_MASK) != 0U ||
           UkeUartDecodeRxFifoBytes(Snapshot->FifoStatus) != 0U ||
           (Snapshot->GeniStatus & UKE_GENI_S_ACTIVE) == 0U;
}

int UkeBtRxWatchdogMissedIrq(UKE_BT_RX_WATCHDOG_STATE *State,
                            const UKE_BT_RX_SNAPSHOT *Snapshot, uke_bt_u32 IsrEntries)
{
    int pending = (Snapshot->SIrqStatus & Snapshot->SIrqEn & UKE_BT_RX_IRQ_MASK) != 0U &&
                  (Snapshot->FifoStatus & UKE_FIFO_WC_MASK) != 0U;
    int missed = pending && State->SawPending && State->LastIsrEntries == IsrEntries;
    State->SawPending = pending;
    State->LastIsrEntries = IsrEntries;
    return missed;
}

void UkeBtRxMaskIrq(const UKE_BT_RX_IO *Io, void *Context)
{
    Io->Write(Context, UKE_GENI_S_IRQ_EN, 0U);
    (void)Io->Read(Context, UKE_GENI_S_IRQ_EN);
}

int UkeBtRxStageFifo(const UKE_BT_RX_IO *Io, void *Context, uke_bt_u32 Sources,
                     uke_bt_u8 *Ring, uke_bt_u32 Read, uke_bt_u32 *Write, int ArmIrq)
{
    uke_bt_u32 budget = UKE_BT_RX_WORD_BUDGET;
    uke_bt_u32 pending;
    uke_bt_u32 status;

    /* Only acknowledge the old LAST here. A new LAST retains its own latch. */
    if ((Sources & UKE_S_IRQ_RX_FIFO_LAST) != 0U) {
        Io->Write(Context, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_RX_FIFO_LAST);
    }
    pending = UkeUartDecodeRxFifoBytes(Io->Read(Context, UKE_GENI_RX_FIFO_STATUS));
    while (pending != 0U && budget != 0U) {
        uke_bt_u8 bytes[4];
        uke_bt_u32 count = UkeBtRxWordBytes(pending);
        if (UKE_BT_RX_RING_SIZE - 1U - UkeBtRxRingUsed(*Write, Read) < count) {
            break;
        }
        UkeUartExtractFifoWord(Io->Read(Context, UKE_GENI_RX_FIFO0), count, bytes);
        for (uke_bt_u32 i = 0U; i < count; ++i) {
            Ring[*Write] = bytes[i];
            *Write = (*Write + 1U) & (UKE_BT_RX_RING_SIZE - 1U);
        }
        pending -= count;
        --budget;
        if (pending == 0U) {
            pending = UkeUartDecodeRxFifoBytes(Io->Read(Context, UKE_GENI_RX_FIFO_STATUS));
        }
    }

    if (pending != 0U) {
        UkeBtRxMaskIrq(Io, Context);
        return 1;
    }
    /* WM is level-latched. Retire it only after draining below its threshold. */
    status = Io->Read(Context, UKE_GENI_S_IRQ_STATUS);
    if (((Sources | status) & UKE_S_IRQ_RX_FIFO_WM) != 0U) {
        if ((Io->Read(Context, UKE_GENI_RX_FIFO_STATUS) & UKE_FIFO_WC_MASK) != 0U) {
            UkeBtRxMaskIrq(Io, Context);
            return 1;
        }
        Io->Write(Context, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_RX_FIFO_WM);
    }
    status = Io->Read(Context, UKE_GENI_S_IRQ_STATUS);
    pending = UkeUartDecodeRxFifoBytes(Io->Read(Context, UKE_GENI_RX_FIFO_STATUS));
    if (pending != 0U || (status & UKE_BT_RX_IRQ_MASK) != 0U) {
        UkeBtRxMaskIrq(Io, Context);
        return 1;
    }
    if (!ArmIrq) {
        if (Io->Read(Context, UKE_GENI_S_IRQ_EN) != 0U) {
            UkeBtRxMaskIrq(Io, Context);
        }
        return 0;
    }
    if (Io->Read(Context, UKE_GENI_S_IRQ_EN) != UKE_BT_RX_IRQ_MASK) {
        Io->Write(Context, UKE_GENI_S_IRQ_EN, UKE_BT_RX_IRQ_MASK);
    }
    pending = UkeUartDecodeRxFifoBytes(Io->Read(Context, UKE_GENI_RX_FIFO_STATUS));
    status = Io->Read(Context, UKE_GENI_S_IRQ_STATUS);
    if (pending != 0U || (status & UKE_BT_RX_IRQ_MASK) != 0U) {
        UkeBtRxMaskIrq(Io, Context);
        return 1;
    }
    return 0;
}

static int UkeBtRxWaitForActive(const UKE_BT_RX_IO *Io, void *Context, int Active)
{
    for (uke_bt_u32 i = 0U; i < 200U; ++i) {
        if (((Io->Read(Context, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) == Active) {
            return 1;
        }
        Io->Stall(Context);
    }
    return ((Io->Read(Context, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) == Active;
}

int UkeBtRxStopAndFlush(const UKE_BT_RX_IO *Io, void *Context, uke_bt_u32 *Sources)
{
    *Sources = 0U;
    if ((Io->Read(Context, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) {
        Io->Write(Context, UKE_GENI_S_CMD_CTRL, UKE_CMD_CTRL_CANCEL);
        if (!UkeBtRxWaitForActive(Io, Context, 0)) {
            Io->Write(Context, UKE_GENI_S_CMD_CTRL, UKE_CMD_CTRL_ABORT);
            if (!UkeBtRxWaitForActive(Io, Context, 0)) {
                return 0;
            }
        }
    }
    for (uke_bt_u32 i = 0U; i < UKE_BT_RX_WORD_BUDGET; ++i) {
        if ((Io->Read(Context, UKE_GENI_RX_FIFO_STATUS) & UKE_FIFO_WC_MASK) == 0U) {
            break;
        }
        (void)Io->Read(Context, UKE_GENI_RX_FIFO0);
    }
    if ((Io->Read(Context, UKE_GENI_RX_FIFO_STATUS) & UKE_FIFO_WC_MASK) != 0U) {
        return 0;
    }
    /* The old command is inactive and its FIFO empty. Retire its latched causes. */
    *Sources = Io->Read(Context, UKE_GENI_S_IRQ_STATUS) & UKE_BT_RX_IRQ_MASK;
    if (*Sources != 0U) {
        Io->Write(Context, UKE_GENI_S_IRQ_CLEAR, *Sources);
    }
    return 1;
}

int UkeBtRxStartSequencer(const UKE_BT_RX_IO *Io, void *Context)
{
    Io->Write(Context, UKE_GENI_S_CMD0, UKE_BT_S_CMD_START_READ);
    return UkeBtRxWaitForActive(Io, Context, 1);
}

void UkeBtIbsReceive(UKE_BT_IBS_STATE *State, uke_bt_u8 Byte)
{
    switch (Byte) {
    case UKE_BT_IBS_WAKE_IND:
        State->PeerTxAwake = 1;
        break;
    case UKE_BT_IBS_SLEEP_IND:
        State->PeerTxAwake = 0;
        /* A sleeping peer may also have stopped listening. Require a TX handshake. */
        if (State->HostTx != UkeBtIbsHostWaking) {
            State->HostTx = UkeBtIbsHostAsleep;
        }
        break;
    case UKE_BT_IBS_WAKE_ACK:
        State->HostTx = UkeBtIbsHostAwake;
        break;
    }
}

int UkeBtIbsWakeRequired(const UKE_BT_IBS_STATE *State, int CtsBlocked)
{
    return State->HostTx != UkeBtIbsHostAwake || CtsBlocked;
}

int UkeBtIbsFinishWake(UKE_BT_IBS_STATE *State)
{
    if (State->HostTx == UkeBtIbsHostAwake) {
        return 1;
    }
    State->HostTx = UkeBtIbsHostAsleep;
    return 0;
}

static uke_bt_u16 BtLe16(const uke_bt_u8 *p)
{
    return (uke_bt_u16)((uke_bt_u16)p[0] | ((uke_bt_u16)p[1] << 8U));
}

static uke_bt_u32 BtLe32(const uke_bt_u8 *p)
{
    return ((uke_bt_u32)p[0]) |
           ((uke_bt_u32)p[1] << 8U) |
           ((uke_bt_u32)p[2] << 16U) |
           ((uke_bt_u32)p[3] << 24U);
}

void UkeBtH4ParserInit(UKE_BT_H4_PARSER *Parser)
{
    if (Parser == 0) {
        return;
    }
    UkeBtH4ParserResetFrame(Parser);
    Parser->IbsIgnored = 0U;
    Parser->SyncDrops = 0U;
}

void UkeBtH4ParserResetFrame(UKE_BT_H4_PARSER *Parser)
{
    Parser->State = UkeBtH4Type;
    Parser->PktType = 0U;
    Parser->HdrNeed = 0U;
    Parser->ExpectedLen = 0U;
    Parser->Pos = 0U;
}

void UkeBtH4ParserFeed(
    UKE_BT_H4_PARSER *Parser,
    const uke_bt_u8 *Bytes,
    uke_bt_u32 Len,
    UKE_BT_H4_PKT_CB Callback,
    void *Context
)
{
    uke_bt_u32 i;

    if (Parser == 0 || Bytes == 0 || Len == 0U) {
        return;
    }

    for (i = 0U; i < Len; ++i) {
        uke_bt_u8 b = Bytes[i];

        if (Parser->State == UkeBtH4Type) {
            if (b == UKE_BT_H4_EVT) {
                Parser->PktType = UKE_BT_H4_EVT;
                Parser->HdrNeed = 2U;
                Parser->ExpectedLen = 0U;
                Parser->Pos = 0U;
                Parser->State = UkeBtH4Hdr;
            } else if (b == UKE_BT_H4_ACL) {
                Parser->PktType = UKE_BT_H4_ACL;
                Parser->HdrNeed = 4U;
                Parser->ExpectedLen = 0U;
                Parser->Pos = 0U;
                Parser->State = UkeBtH4Hdr;
            } else if (b == UKE_BT_H4_SCO) {
                Parser->PktType = UKE_BT_H4_SCO;
                Parser->HdrNeed = 3U;
                Parser->ExpectedLen = 0U;
                Parser->Pos = 0U;
                Parser->State = UkeBtH4Hdr;
            } else if (b == UKE_BT_IBS_WAKE_IND || b == UKE_BT_IBS_SLEEP_IND || b == UKE_BT_IBS_WAKE_ACK) {
                Parser->IbsIgnored++;
                if (Callback != 0) {
                    Callback(Context, b, 0, 0U);
                }
            } else {
                Parser->SyncDrops++;
            }
            continue;
        }

        if (Parser->Pos < UKE_BT_MAX_HCI_PKT_LEN) {
            Parser->Buf[Parser->Pos++] = b;
        } else {
            Parser->SyncDrops++;
            Parser->State = UkeBtH4Type;
            Parser->Pos = 0U;
            continue;
        }

        if (Parser->State == UkeBtH4Hdr) {
            if (Parser->Pos == Parser->HdrNeed) {
                uke_bt_u32 bodyLen = 0U;
                if (Parser->PktType == UKE_BT_H4_EVT) {
                    bodyLen = (uke_bt_u32)Parser->Buf[1];
                } else if (Parser->PktType == UKE_BT_H4_ACL) {
                    bodyLen = (uke_bt_u32)BtLe16(Parser->Buf + 2U);
                } else {
                    bodyLen = (uke_bt_u32)Parser->Buf[2];
                }

                Parser->ExpectedLen = Parser->HdrNeed + bodyLen;
                if (Parser->ExpectedLen > UKE_BT_MAX_HCI_PKT_LEN) {
                    Parser->SyncDrops++;
                    Parser->State = UkeBtH4Type;
                    Parser->Pos = 0U;
                    continue;
                }

                if (bodyLen == 0U) {
                    if (Callback != 0) {
                        Callback(Context, Parser->PktType, Parser->Buf, Parser->ExpectedLen);
                    }
                    Parser->State = UkeBtH4Type;
                    Parser->Pos = 0U;
                } else {
                    Parser->State = UkeBtH4Body;
                }
            }
        } else if (Parser->State == UkeBtH4Body) {
            if (Parser->Pos == Parser->ExpectedLen) {
                if (Callback != 0) {
                    Callback(Context, Parser->PktType, Parser->Buf, Parser->ExpectedLen);
                }
                Parser->State = UkeBtH4Type;
                Parser->Pos = 0U;
            }
        }
    }
}

int UkeBtBaudToQcaCode(uke_bt_u32 BaudRate, uke_bt_u8 *OutCode)
{
    if (OutCode == 0) {
        return 0;
    }
    switch (BaudRate) {
    case 115200U:  *OutCode = UKE_BT_QCA_BAUD_115200;  return 1;
    case 230400U:  *OutCode = UKE_BT_QCA_BAUD_230400;  return 1;
    case 460800U:  *OutCode = UKE_BT_QCA_BAUD_460800;  return 1;
    case 921600U:  *OutCode = UKE_BT_QCA_BAUD_921600;  return 1;
    case 1000000U: *OutCode = UKE_BT_QCA_BAUD_1000000; return 1;
    case 2000000U: *OutCode = UKE_BT_QCA_BAUD_2000000; return 1;
    case 3000000U: *OutCode = UKE_BT_QCA_BAUD_3000000; return 1;
    case 3200000U: *OutCode = UKE_BT_QCA_BAUD_3200000; return 1;
    default: return 0;
    }
}

uke_bt_u32 UkeBtBuildHciCmd(
    uke_bt_u16 Opcode,
    const uke_bt_u8 *Params,
    uke_bt_u8 ParamLen,
    uke_bt_u8 *OutWire,
    uke_bt_u32 OutCap
)
{
    uke_bt_u32 total = 4U + (uke_bt_u32)ParamLen;
    uke_bt_u32 i;

    if (OutWire == 0 || OutCap < total) {
        return 0U;
    }
    if (ParamLen > 0U && Params == 0) {
        return 0U;
    }

    OutWire[0] = UKE_BT_H4_CMD;
    OutWire[1] = (uke_bt_u8)(Opcode & 0xFFU);
    OutWire[2] = (uke_bt_u8)((Opcode >> 8U) & 0xFFU);
    OutWire[3] = ParamLen;
    for (i = 0U; i < (uke_bt_u32)ParamLen; ++i) {
        OutWire[4U + i] = Params[i];
    }
    return total;
}

uke_bt_u32 UkeBtBuildEdlVerReq(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    uke_bt_u8 p = UKE_BT_EDL_PATCH_VER_REQ;
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_EDL, &p, 1U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildSetBaudCmd(uke_bt_u8 QcaBaudCode, uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_SET_BAUD, &QcaBaudCode, 1U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildPatchConfigCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    static const uke_bt_u8 p[5] = { UKE_BT_EDL_PATCH_CONFIG, 0x01U, 0x00U, 0x00U, 0x00U };
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_EDL, p, 5U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildTlvSegCmd(const uke_bt_u8 *Seg, uke_bt_u8 SegLen, uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    uke_bt_u32 total = 6U + (uke_bt_u32)SegLen;
    uke_bt_u32 i;

    if (Seg == 0 || SegLen == 0U || SegLen > UKE_BT_EDL_MAX_SEG_SIZE || OutWire == 0 || OutCap < total) {
        return 0U;
    }

    OutWire[0] = UKE_BT_H4_CMD;
    OutWire[1] = (uke_bt_u8)(UKE_BT_OP_QCA_EDL & 0xFFU);
    OutWire[2] = (uke_bt_u8)((UKE_BT_OP_QCA_EDL >> 8U) & 0xFFU);
    OutWire[3] = (uke_bt_u8)(SegLen + 2U);
    OutWire[4] = UKE_BT_EDL_PATCH_TLV_REQ;
    OutWire[5] = SegLen;
    for (i = 0U; i < (uke_bt_u32)SegLen; ++i) {
        OutWire[6U + i] = Seg[i];
    }
    return total;
}

uke_bt_u32 UkeBtBuildDisableLogCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    static const uke_bt_u8 p[2] = { 0x14U, 0x00U };
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_DISABLE_LOG, p, 2U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildHciResetCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    return UkeBtBuildHciCmd(UKE_BT_OP_HCI_RESET, 0, 0U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildGetBuildInfoCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    uke_bt_u8 p = UKE_BT_EDL_GET_BUILD_INFO;
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_EDL, &p, 1U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildWriteBdAddrCmd(const uke_bt_u8 BdAddr[6], uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    uke_bt_u8 swapped[6];
    uke_bt_u32 i;

    if (BdAddr == 0) {
        return 0U;
    }
    /* btqca.c qca_set_bdaddr swaps BD_ADDR byte order for EDL_WRITE_BD_ADDR_OPCODE (0xFC14) */
    for (i = 0U; i < 6U; ++i) {
        swapped[i] = BdAddr[5U - i];
    }
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_WRITE_BD_ADDR, swapped, 6U, OutWire, OutCap);
}

uke_bt_u32 UkeBtBuildPreShutdownCmd(uke_bt_u8 *OutWire, uke_bt_u32 OutCap)
{
    return UkeBtBuildHciCmd(UKE_BT_OP_QCA_PRE_SHUTDOWN, 0, 0U, OutWire, OutCap);
}

int UkeBtParseCmdComplete(
    const uke_bt_u8 *EvtPayload,
    uke_bt_u32 EvtLen,
    uke_bt_u16 ExpectedOpcode,
    const uke_bt_u8 **OutReturnParams,
    uke_bt_u32 *OutReturnLen
)
{
    uke_bt_u16 op;

    if (EvtPayload == 0 || EvtLen < 5U) {
        return 0;
    }
    if (EvtPayload[0] != UKE_BT_EVT_CMD_COMPLETE) {
        return 0;
    }
    if ((uke_bt_u32)EvtPayload[1] + 2U > EvtLen) {
        return 0;
    }
    op = BtLe16(EvtPayload + 3U);
    if (op != ExpectedOpcode) {
        return 0;
    }
    if (OutReturnParams != 0) {
        *OutReturnParams = EvtPayload + 5U;
    }
    if (OutReturnLen != 0) {
        *OutReturnLen = (uke_bt_u32)EvtPayload[1] - 3U;
    }
    return 1;
}

int UkeBtParseSocVersionResp(
    const uke_bt_u8 *EvtPayload,
    uke_bt_u32 EvtLen,
    UKE_BT_SOC_VER *OutVer
)
{
    const uke_bt_u8 *ret = 0;
    uke_bt_u32 retLen = 0U;
    const uke_bt_u8 *vptr = 0;

    if (OutVer == 0 || EvtPayload == 0) {
        return 0;
    }

    /*
     * WCN6750 (soc_type >= QCA_WCN3991) sends EDL_PATCH_VER_REQ_CMD response inside
     * HCI Command Complete (0x0E): return params = [status=0x00, rtype=0x19, pad, ver(12B)] (15B).
     * Also accept legacy VSE (0xFF) fallback [0x00, 0x02, ver(12B)] (14B).
     */
    if (UkeBtParseCmdComplete(EvtPayload, EvtLen, UKE_BT_OP_QCA_EDL, &ret, &retLen)) {
        if (retLen < 15U || ret[0] != 0x00U || ret[1] != UKE_BT_EDL_PATCH_VER_REQ) {
            return 0;
        }
        vptr = ret + 3U;
    } else if (EvtLen >= 16U && EvtPayload[0] == UKE_BT_EVT_VENDOR &&
               EvtPayload[2] == 0x00U && EvtPayload[3] == 0x02U) {
        vptr = EvtPayload + 4U;
    } else {
        return 0;
    }

    OutVer->ProductId = BtLe32(vptr + 0U);
    OutVer->PatchVer  = BtLe16(vptr + 4U);
    OutVer->RomVer    = BtLe16(vptr + 6U);
    OutVer->SocId     = BtLe32(vptr + 8U);
    OutVer->SocVerCombined = (OutVer->SocId << 16U) | (uke_bt_u32)OutVer->RomVer;
    OutVer->RomVerByte = (uke_bt_u8)(((OutVer->SocVerCombined & 0x00000F00U) >> 4U) |
                                     (OutVer->SocVerCombined & 0x0000000FU));
    return (OutVer->SocId != 0U && OutVer->RomVer != 0U) ? 1 : 0;
}

int UkeBtInspectRampatch(
    const uke_bt_u8 *FwData,
    uke_bt_u32 FwLen,
    uke_bt_u8 *OutIsElf,
    uke_bt_u8 *OutDlMode
)
{
    if (FwData == 0 || FwLen < 32U || OutIsElf == 0 || OutDlMode == 0) {
        return 0;
    }

    /* ELF .mbn format (WCN6750 msbtfw12.mbn): 0x7F 'E' 'L' 'F' -> skip VSE+CC except last segment */
    if (FwData[0] == 0x7FU && FwData[1] == 'E' && FwData[2] == 'L' && FwData[3] == 'F') {
        *OutIsElf = 1U;
        *OutDlMode = UKE_BT_DL_MODE_SKIP_VSE_CC;
        return 1;
    }

    /* TLV .tlv format (msbtfw12.tlv): type_len(4B) + tlv_type_patch(24B), download_mode at offset 14 */
    if ((FwData[0] & 0xFFU) == 1U) {
        *OutIsElf = 0U;
        *OutDlMode = FwData[14];
        return 1;
    }

    return 0;
}

int UkeBtPatchNvmBuffer(
    uke_bt_u8 *NvmData,
    uke_bt_u32 NvmLen,
    uke_bt_u8 QcaBaudCode,
    int DisableSleepAndIbs,
    uke_bt_u8 OutNvmBdAddr[6],
    uke_bt_u32 *OutTagsPatched
)
{
    uke_bt_u32 off = 0U;
    uke_bt_u32 typeLen;
    uke_bt_u8 type;
    uke_bt_u32 len;
    uke_bt_u32 end;
    uke_bt_u32 patched = 0U;

    if (OutTagsPatched != 0) {
        *OutTagsPatched = 0U;
    }
    if (NvmData == 0 || NvmLen < 4U) {
        return 0;
    }

    typeLen = BtLe32(NvmData);
    type = (uke_bt_u8)(typeLen & 0xFFU);
    len = typeLen >> 8U;
    off = 4U;

    if (type == 4U) {
        if (NvmLen < 8U) {
            return 0;
        }
        typeLen = BtLe32(NvmData + 4U);
        type = (uke_bt_u8)(typeLen & 0xFFU);
        len = typeLen >> 8U;
        off = 8U;
    }

    if (type != 2U) {
        return 1;
    }
    if (off + len > NvmLen) {
        return 0;
    }

    end = off + len;
    while (off + 12U <= end) {
        uke_bt_u16 tagId = BtLe16(NvmData + off);
        uke_bt_u16 tagLen = BtLe16(NvmData + off + 2U);
        uke_bt_u8 *tagData = NvmData + off + 12U;

        if (off + 12U + (uke_bt_u32)tagLen > end) {
            return 0;
        }

        if (tagId == UKE_BT_EDL_TAG_BD_ADDR && tagLen == 6U) {
            if (OutNvmBdAddr != 0) {
                uke_bt_u32 k;
                for (k = 0U; k < 6U; ++k) {
                    OutNvmBdAddr[k] = tagData[k];
                }
            }
        } else if (tagId == UKE_BT_EDL_TAG_HCI && tagLen >= 3U) {
            if (DisableSleepAndIbs) {
                tagData[0] &= 0x7FU;
            } else {
                tagData[0] |= 0x80U;
            }
            /* WCN6750 (soc_type >= QCA_WCN3991): baud rate is at tagData[1] */
            tagData[1] = QcaBaudCode;
            patched++;
        } else if (tagId == UKE_BT_EDL_TAG_DEEP_SLEEP && tagLen >= 1U) {
            if (DisableSleepAndIbs) {
                tagData[0] &= 0xFEU;
            } else {
                tagData[0] |= 0x01U;
            }
            patched++;
        }

        off += 12U + (uke_bt_u32)tagLen;
    }

    if (OutTagsPatched != 0) {
        *OutTagsPatched = patched;
    }
    return 1;
}

uke_bt_s32 UkeBtStartRadio(void *Context, UKE_BT_RADIO_INIT Init, UKE_BT_RADIO_RESET Reset)
{
    uke_bt_s32 status = Init(Context);
    if (status >= 0) {
        return status;
    }
    Reset(Context);
    status = Init(Context);
    if (status < 0) {
        Reset(Context);
    }
    return status;
}

uke_bt_u32 UkeBtRxWatchdogDelay(const UKE_BT_IBS_STATE *Ibs, int IrqHealthy, int Activity)
{
    return IrqHealthy && !Activity && Ibs->HostTx == UkeBtIbsHostAsleep && !Ibs->PeerTxAwake ?
           UKE_BT_RX_WATCHDOG_ASLEEP_MS : UKE_BT_RX_WATCHDOG_MS;
}
