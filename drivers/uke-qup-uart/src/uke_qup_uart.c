// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <ntddser.h>
#include <reshub.h>
#include <sercx.h>
#pragma warning(pop)

#include "uke_qup_uart_hw.h"
#include "../../common/tier3_km/uke_km_arb_client.h"

/* {554B4502-5541-5254-0000-000000000002} */
static const GUID GUID_UKE_ARB_CLIENT_UART = {
    0x554B4502U, 0x5541U, 0x5254U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x02U }
};

#define UKE_UART_POOL_TAG          'rUaU'
#define UKE_UART_RX_RING_SIZE      4096U
#define UKE_UART_RX_RING_HIGH_WM   3072U
#define UKE_UART_RX_RING_LOW_WM    1024U
#define UKE_UART_REG_MAX_CHARS     260U
#define UKE_UART_CMD_POLL_US       2000U

#pragma pack(push, 1)
typedef struct _UKE_ACPI_UART_SERIAL_BUS_DESC {
    PNP_SERIAL_BUS_DESCRIPTOR Header;
    ULONG  DefaultBaudRate;
    USHORT RxBufferSize;
    USHORT TxBufferSize;
    UCHAR  Parity;
} UKE_ACPI_UART_SERIAL_BUS_DESC, *PUKE_ACPI_UART_SERIAL_BUS_DESC;
#pragma pack(pop)

static WCHAR g_UkeUartSvcPathBuf[UKE_UART_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeUartSvcPath = { 0, 0, NULL };

typedef struct _UKE_UART_DEV_CTX {
    WDFDEVICE        Device;
    WDFINTERRUPT     Interrupt;
    WDFDPC           NotifyDpc;
    WDFWORKITEM      TelemetryWorkItem;

    SERCX2PIORECEIVE  PioReceive;
    SERCX2PIOTRANSMIT PioTransmit;

    PHYSICAL_ADDRESS SePhysBase;
    ULONG            SeSpan;
    volatile ULONG  *SeBase;
    PVOID            GccVotePageVa;
    PVOID            GccWrapPageVa;
    PVOID            GccRcgPageVa;
    PVOID            GccHaltPageVa;
    BOOLEAN          GccHaltDistinct;
    UKE_ARB_CLIENT_SESSION Arb;

    UKE_UART_HW_CONFIG HwCfg;
    UKE_UART_WRAP_CLOCK_SPEC WrapSpec;
    uke_bool         HasHwCfg;
    uke_bool         HasWrapSpec;
    uke_bool         ClocksReady;
    NTSTATUS         ClockStatus;
    NTSTATUS         SymLinkStatus;
    BOOLEAN          HasDosSymLink;
    WCHAR            DosSymLinkBuf[32];
    UNICODE_STRING   DosSymLink;
    WCHAR            PdoNameBuf[128];

    uke_u32          HwRev;
    uke_u32          HwProto;
    uke_u32          DmaIfEnRo;
    uke_u32          TxFifoWords;
    uke_u32          RxFifoWords;
    uke_u32          LastDfsCtrl;
    uke_u32          LastCfgRcgr;
    uke_u32          LastMReg;
    uke_u32          LastNReg;
    uke_u32          LastSerClkCfg;
    uke_u32          ActiveCoreHz;
    uke_u32          ActiveDfsSlot;

    UKE_UART_LINE_CONFIG LineCfg;
    SERIAL_HANDFLOW      HandFlow;
    SERIAL_CHARS         SerialChars;

    BOOLEAN          InD0;
    EX_RUNDOWN_REF   IoRundown;
    BOOLEAN          FileOpen;
    BOOLEAN          TxActive;
    ULONG            TxPendingInFifo;
    BOOLEAN          RtsAsserted;
    BOOLEAN          DtrAsserted;
    BOOLEAN          BreakActive;

    BOOLEAN          TxReadyNotification;
    BOOLEAN          TxReadyPending;
    BOOLEAN          TxDrainActive;
    BOOLEAN          TxDrainPending;
    BOOLEAN          RxReadyNotification;
    BOOLEAN          RxReadyPending;

    ULONG            WaitMask;
    ULONG            PendingWaitEvents;
    ULONG            Errors;
    ULONG            PrevCtsState;

    UCHAR            RxRing[UKE_UART_RX_RING_SIZE];
    ULONG            RxHead;
    ULONG            RxTail;
    ULONG            RxCount;

    volatile ULONG   OpenCount;
    volatile ULONG   TxBytesTotal;
    volatile ULONG   RxBytesTotal;
    volatile ULONG   IsrTotal;
    volatile ULONG   IsrSpurious;
    volatile ULONG   LastErrIrq;
} UKE_UART_DEV_CTX, *PUKE_UART_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_UART_DEV_CTX, UkeUartGetCtx);

typedef struct _UKE_UART_PIO_CTX {
    PUKE_UART_DEV_CTX Dev;
} UKE_UART_PIO_CTX, *PUKE_UART_PIO_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_UART_PIO_CTX, UkeUartGetPioCtx);

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD UkeUartEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE UkeUartEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE UkeUartEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY UkeUartEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT UkeUartEvtD0Exit;
EVT_WDF_INTERRUPT_ISR UkeUartEvtInterruptIsr;
EVT_WDF_INTERRUPT_DPC UkeUartEvtInterruptDpc;
EVT_WDF_INTERRUPT_DISABLE UkeUartEvtInterruptDisable;
EVT_WDF_DPC UkeUartEvtNotifyDpc;
EVT_WDF_WORKITEM UkeUartEvtTelemetryWorkItem;

EVT_SERCX2_FILEOPEN UkeUartEvtFileOpen;
EVT_SERCX2_FILECLOSE UkeUartEvtFileClose;
EVT_SERCX2_SET_WAIT_MASK UkeUartEvtSetWaitMask;
EVT_SERCX2_PURGE_FIFOS UkeUartEvtPurgeFifos;
EVT_SERCX2_CONTROL UkeUartEvtControl;
EVT_SERCX2_APPLY_CONFIG UkeUartEvtApplyConfig;

EVT_SERCX2_PIO_RECEIVE_READ_BUFFER UkeUartEvtPioReceiveReadBuffer;
EVT_SERCX2_PIO_RECEIVE_ENABLE_READY_NOTIFICATION UkeUartEvtPioReceiveEnableReady;
EVT_SERCX2_PIO_RECEIVE_CANCEL_READY_NOTIFICATION UkeUartEvtPioReceiveCancelReady;

EVT_SERCX2_PIO_TRANSMIT_WRITE_BUFFER UkeUartEvtPioTransmitWriteBuffer;
EVT_SERCX2_PIO_TRANSMIT_ENABLE_READY_NOTIFICATION UkeUartEvtPioTransmitEnableReady;
EVT_SERCX2_PIO_TRANSMIT_CANCEL_READY_NOTIFICATION UkeUartEvtPioTransmitCancelReady;
EVT_SERCX2_PIO_TRANSMIT_DRAIN_FIFO UkeUartEvtPioTransmitDrainFifo;
EVT_SERCX2_PIO_TRANSMIT_CANCEL_DRAIN_FIFO UkeUartEvtPioTransmitCancelDrainFifo;
EVT_SERCX2_PIO_TRANSMIT_PURGE_FIFO UkeUartEvtPioTransmitPurgeFifo;

static __inline ULONG UkeRead32(_In_ PUKE_UART_DEV_CTX Ctx, _In_ uke_u32 Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset));
}

static __inline VOID UkeWrite32(_In_ PUKE_UART_DEV_CTX Ctx, _In_ uke_u32 Offset, _In_ ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset), Val);
}

static VOID UkeUartInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    USHORT copyBytes;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    copyBytes = RegistryPath->Length;
    if ((ULONG)copyBytes > UKE_UART_REG_MAX_CHARS * sizeof(WCHAR)) {
        return;
    }
    RtlCopyMemory(g_UkeUartSvcPathBuf, RegistryPath->Buffer, copyBytes);
    g_UkeUartSvcPathBuf[copyBytes / sizeof(WCHAR)] = L'\0';
    g_UkeUartSvcPath.Length = copyBytes;
    g_UkeUartSvcPath.MaximumLength = (USHORT)sizeof(g_UkeUartSvcPathBuf);
    g_UkeUartSvcPath.Buffer = g_UkeUartSvcPathBuf;
}

static VOID UkeUartWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeUartSvcPath.Length == 0 ||
        g_UkeUartSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeUartSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&uValName, ValueName);
        (void)ZwSetValueKey(paramsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static NTSTATUS UkeMapModifyPage32(_In_ uke_u64 PhysAddr, _In_ uke_u32 ClearMask, _In_ uke_u32 SetMask)
{
    PHYSICAL_ADDRESS pagePhys;
    uke_u32 pageOff = (uke_u32)(PhysAddr & 0xFFFULL);
    PVOID mapVa;
    uke_u32 val;

    pagePhys.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    mapVa = MmMapIoSpaceEx(pagePhys, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (mapVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    val = READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    val = (val & ~ClearMask) | SetMask;
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff), val);
    (void)READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    MmUnmapIoSpace(mapVa, 0x1000U);
    return STATUS_SUCCESS;
}

static PVOID UkeUartMapPageVa(_In_ uke_u64 PhysAddr)
{
    PHYSICAL_ADDRESS pagePhys;

    pagePhys.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    return MmMapIoSpaceEx(pagePhys, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID UkeUartUnmapGccPages(_Inout_ PUKE_UART_DEV_CTX Ctx)
{
    if (Ctx->GccHaltDistinct && Ctx->GccHaltPageVa != NULL) {
        MmUnmapIoSpace(Ctx->GccHaltPageVa, 0x1000U);
    }
    Ctx->GccHaltPageVa = NULL;
    Ctx->GccHaltDistinct = FALSE;

    if (Ctx->GccRcgPageVa != NULL) {
        MmUnmapIoSpace(Ctx->GccRcgPageVa, 0x1000U);
        Ctx->GccRcgPageVa = NULL;
    }
    if (Ctx->GccWrapPageVa != NULL) {
        MmUnmapIoSpace(Ctx->GccWrapPageVa, 0x1000U);
        Ctx->GccWrapPageVa = NULL;
    }
    if (Ctx->GccVotePageVa != NULL) {
        MmUnmapIoSpace(Ctx->GccVotePageVa, 0x1000U);
        Ctx->GccVotePageVa = NULL;
    }
}

static VOID UkeUartUnmapAll(_Inout_ PUKE_UART_DEV_CTX Ctx)
{
    UkeUartUnmapGccPages(Ctx);
    if (Ctx->SeBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->SeBase, Ctx->SeSpan);
        Ctx->SeBase = NULL;
        Ctx->SeSpan = 0;
    }
}

static __inline uke_u32 UkePageRead32(_In_ PVOID PageVa, _In_ uke_u32 RegOffset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)PageVa + (RegOffset & 0xFFFU)));
}

static __inline VOID UkePageWrite32(_In_ PVOID PageVa, _In_ uke_u32 RegOffset, _In_ uke_u32 Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)PageVa + (RegOffset & 0xFFFU)), Val);
    (void)READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)PageVa + (RegOffset & 0xFFFU)));
}

static __inline VOID UkePageSetBits32(_In_ PVOID PageVa, _In_ uke_u32 RegOffset, _In_ uke_u32 SetMask)
{
    volatile ULONG *reg = (volatile ULONG *)((uke_u8 *)PageVa + (RegOffset & 0xFFFU));
    uke_u32 val = READ_REGISTER_ULONG(reg) | SetMask;
    WRITE_REGISTER_ULONG(reg, val);
    (void)READ_REGISTER_ULONG(reg);
}

static VOID UkeUartEnsureSourcePllVote(_In_ PUKE_UART_DEV_CTX Ctx, _In_ uke_u32 CfgRcgrVal)
{
    uke_u32 srcSel = (CfgRcgrVal >> 8) & 0x7U;

    if (srcSel == 1U || srcSel == 6U) {
        if (NT_SUCCESS(UkeArbClkVoteByGccOffset(&Ctx->Arb, UKE_GCC_APCS_PLL_ENA_VOTE, UKE_GCC_GPLL0_VOTE_BIT, TRUE))) {
            KeStallExecutionProcessor(50U);
        }
    }
}

static NTSTATUS UkeUartProgramRcgRate(_In_ PUKE_UART_DEV_CTX Ctx, _In_ const UKE_UART_CLOCK_PLAN *Plan)
{
    uke_u32 rcgrOff;
    uke_u32 dfsCtrl;
    uke_u32 cmdVal = 0U;
    uke_u32 curCfg;
    uke_u32 curM;
    uke_u32 curN;
    uke_u32 targetCfg;
    uke_u32 poll;

    if (!Ctx->HasHwCfg) {
        Ctx->ActiveDfsSlot = 0U;
        Ctx->ActiveCoreHz = Plan->RcgFreqHz;
        return STATUS_SUCCESS;
    }

    if (Ctx->GccRcgPageVa == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    rcgrOff = Ctx->HwCfg.SeCmdRcgrOffset;
    dfsCtrl = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_DFS_CTRL_OFFSET);
    Ctx->LastDfsCtrl = dfsCtrl;

    if ((dfsCtrl & UKE_RCG2_DFS_EN) == 0U) {
        UkeUartEnsureSourcePllVote(Ctx, Plan->CfgRcgr);

        curCfg = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_CFG_OFFSET);
        curM = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_M_OFFSET);
        curN = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_N_OFFSET);
        targetCfg = (curCfg & ~UKE_RCG2_CFG_UPDATE_MASK) |
                    (Plan->CfgRcgr & (UKE_RCG2_CFG_UPDATE_MASK & ~UKE_RCG2_CFG_HW_CLK_CTRL)) |
                    UKE_RCG2_CFG_HW_CLK_CTRL;

        if (curCfg != targetCfg || (curM & 0xFFFFU) != (Plan->MVal & 0xFFFFU) || (curN & 0xFFFFU) != (Plan->NVal & 0xFFFFU)) {
            UkePageWrite32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_CFG_OFFSET, targetCfg);
            UkePageWrite32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_M_OFFSET, Plan->MVal);
            UkePageWrite32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_N_OFFSET, Plan->NVal);
            UkePageWrite32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_D_OFFSET, Plan->DVal);
            UkePageSetBits32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_CMD_OFFSET, UKE_RCG2_CMD_UPDATE);

            for (poll = 0U; poll < 500U; ++poll) {
                cmdVal = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_CMD_OFFSET);
                if ((cmdVal & UKE_RCG2_CMD_UPDATE) == 0U) {
                    break;
                }
                KeStallExecutionProcessor(10U);
            }
            if ((cmdVal & UKE_RCG2_CMD_UPDATE) != 0U) {
                return STATUS_IO_TIMEOUT;
            }
        }

        Ctx->ActiveDfsSlot = 0U;
        Ctx->LastCfgRcgr = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_CFG_OFFSET);
        Ctx->LastMReg = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_M_OFFSET);
        Ctx->LastNReg = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_N_OFFSET);

        {
            uke_u32 measured = UkeUartEstimateFreqFromRcg(Ctx->LastCfgRcgr, Ctx->LastMReg, Ctx->LastNReg);
            Ctx->ActiveCoreHz = (measured != 0U) ? measured : Plan->RcgFreqHz;
        }
    } else {
        uke_u32 dfsCfg[UKE_RCG2_DFS_SLOTS];
        uke_u32 dfsM[UKE_RCG2_DFS_SLOTS];
        uke_u32 dfsN[UKE_RCG2_DFS_SLOTS];
        UKE_UART_DFS_SLOT_SELECT dfsSel;
        uke_u32 slot;

        for (slot = 0U; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
            dfsCfg[slot] = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_PERF_DFS_CFG_BASE + (slot * 4U));
            dfsM[slot] = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_PERF_DFS_M_BASE + (slot * 4U));
            dfsN[slot] = UkePageRead32(Ctx->GccRcgPageVa, rcgrOff + UKE_RCG2_PERF_DFS_N_BASE + (slot * 4U));
        }

        if (UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, Plan->BaudRate, &dfsSel)) {
            Ctx->ActiveDfsSlot = dfsSel.Slot;
            Ctx->LastCfgRcgr = dfsCfg[dfsSel.Slot];
            Ctx->LastMReg = dfsM[dfsSel.Slot];
            Ctx->LastNReg = dfsN[dfsSel.Slot];
            Ctx->ActiveCoreHz = dfsSel.CoreHz;
        } else {
            Ctx->ActiveDfsSlot = 0U;
            Ctx->LastCfgRcgr = dfsCfg[0];
            Ctx->LastMReg = dfsM[0];
            Ctx->LastNReg = dfsN[0];
            Ctx->ActiveCoreHz = Plan->RcgFreqHz;
        }

        UkeUartEnsureSourcePllVote(Ctx, Ctx->LastCfgRcgr);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS UkeUartEnableClocksAndPins(_In_ PUKE_UART_DEV_CTX Ctx)
{
    UKE_UART_CLOCK_PLAN plan;
    uke_u32 i;
    BOOLEAN clocksReady = FALSE;
    NTSTATUS status;

    Ctx->ClocksReady = FALSE;
    if (!Ctx->HasHwCfg) {
        Ctx->ClocksReady = TRUE;
        Ctx->ClockStatus = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }

    if (!Ctx->HasWrapSpec) {
        Ctx->ClockStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (!UkeUartPlanBaudClock(Ctx->LineCfg.BaudRate, &plan)) {
        Ctx->ClockStatus = STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }

    if (Ctx->GccVotePageVa == NULL) {
        Ctx->GccVotePageVa = UkeUartMapPageVa(UKE_GCC_PHYS_BASE + (uke_u64)Ctx->HwCfg.WrapVoteRegOffset);
        if (Ctx->GccVotePageVa == NULL) {
            Ctx->ClockStatus = STATUS_INSUFFICIENT_RESOURCES;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (Ctx->GccWrapPageVa == NULL) {
        Ctx->GccWrapPageVa = UkeUartMapPageVa(UKE_GCC_PHYS_BASE + (uke_u64)Ctx->WrapSpec.CoreCbcrOffset);
        if (Ctx->GccWrapPageVa == NULL) {
            Ctx->ClockStatus = STATUS_INSUFFICIENT_RESOURCES;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (Ctx->GccRcgPageVa == NULL) {
        Ctx->GccRcgPageVa = UkeUartMapPageVa(UKE_GCC_PHYS_BASE + (uke_u64)Ctx->HwCfg.SeCmdRcgrOffset);
        if (Ctx->GccRcgPageVa == NULL) {
            Ctx->ClockStatus = STATUS_INSUFFICIENT_RESOURCES;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (Ctx->GccHaltPageVa == NULL) {
        if ((Ctx->HwCfg.SeBranchHaltOffset & ~0xFFFU) == (Ctx->HwCfg.SeCmdRcgrOffset & ~0xFFFU)) {
            Ctx->GccHaltPageVa = Ctx->GccRcgPageVa;
            Ctx->GccHaltDistinct = FALSE;
        } else {
            Ctx->GccHaltPageVa = UkeUartMapPageVa(UKE_GCC_PHYS_BASE + (uke_u64)Ctx->HwCfg.SeBranchHaltOffset);
            if (Ctx->GccHaltPageVa == NULL) {
                Ctx->ClockStatus = STATUS_INSUFFICIENT_RESOURCES;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            Ctx->GccHaltDistinct = TRUE;
        }
    }

    /* Vote wrapper & SE branches first so HW_CLK_CTRL_MODE RCG updates never stall on gated roots */
    status = UkeArbClkVoteByGccOffset(&Ctx->Arb, Ctx->HwCfg.WrapVoteRegOffset, Ctx->HwCfg.WrapVoteMask, TRUE);
    if (!NT_SUCCESS(status)) {
        Ctx->ClockStatus = status;
        return status;
    }

    for (i = 0U; i < 200U; ++i) {
        uke_u32 seCbcr = UkePageRead32(Ctx->GccHaltPageVa, Ctx->HwCfg.SeBranchHaltOffset);
        uke_u32 coreCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.CoreCbcrOffset);
        uke_u32 core2xCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.Core2xCbcrOffset);
        uke_u32 mAhbCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.MAhbCbcrOffset);
        uke_u32 sAhbCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.SAhbCbcrOffset);

        if (UkeUartIsBranchClockReady(seCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(coreCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(core2xCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(mAhbCbcr, UKE_TRUE) &&
            UkeUartIsBranchClockReady(sAhbCbcr, UKE_TRUE)) {
            clocksReady = TRUE;
            break;
        }
        KeStallExecutionProcessor(50U);
    }

    if (!clocksReady) {
        Ctx->ClockStatus = STATUS_IO_TIMEOUT;
        return STATUS_IO_TIMEOUT;
    }

    status = UkeUartProgramRcgRate(Ctx, &plan);
    if (!NT_SUCCESS(status)) {
        Ctx->ClockStatus = status;
        return status;
    }

    clocksReady = FALSE;
    for (i = 0U; i < 100U; ++i) {
        uke_u32 seCbcr = UkePageRead32(Ctx->GccHaltPageVa, Ctx->HwCfg.SeBranchHaltOffset);
        uke_u32 coreCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.CoreCbcrOffset);
        uke_u32 core2xCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.Core2xCbcrOffset);
        uke_u32 mAhbCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.MAhbCbcrOffset);
        uke_u32 sAhbCbcr = UkePageRead32(Ctx->GccWrapPageVa, Ctx->WrapSpec.SAhbCbcrOffset);

        if (UkeUartIsBranchClockReady(seCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(coreCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(core2xCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(mAhbCbcr, UKE_TRUE) &&
            UkeUartIsBranchClockReady(sAhbCbcr, UKE_TRUE)) {
            clocksReady = TRUE;
            break;
        }
        KeStallExecutionProcessor(25U);
    }
    if (!clocksReady) {
        Ctx->ClockStatus = STATUS_IO_TIMEOUT;
        return STATUS_IO_TIMEOUT;
    }

    for (i = 0U; i < Ctx->HwCfg.PinCount && i < UKE_UART_MAX_PINS; ++i) {
        uke_u64 tlmmAddr = UKE_TLMM_PHYS_BASE +
                           ((uke_u64)Ctx->HwCfg.Pins[i].Pin * UKE_TLMM_PIN_STRIDE) +
                           UKE_TLMM_CFG_OFFSET;
        uke_u32 cfgVal = UkeUartBuildTlmmPinConfig(&Ctx->HwCfg.Pins[i]);
        status = UkeMapModifyPage32(tlmmAddr, UKE_TLMM_CFG_MASK, cfgVal & UKE_TLMM_CFG_MASK);
        if (!NT_SUCCESS(status)) {
            Ctx->ClockStatus = status;
            return status;
        }
    }

    Ctx->ClocksReady = TRUE;
    Ctx->ClockStatus = STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

static VOID UkeUartUpdateManualRfrLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    BOOLEAN assertRts;

    if ((Ctx->HandFlow.FlowReplace & SERIAL_RTS_MASK) == SERIAL_RTS_HANDSHAKE) {
        assertRts = (Ctx->FileOpen && Ctx->RxCount < UKE_UART_RX_RING_HIGH_WM) ? TRUE : FALSE;
    } else if ((Ctx->HandFlow.FlowReplace & SERIAL_RTS_MASK) == SERIAL_RTS_CONTROL) {
        assertRts = TRUE;
    } else {
        assertRts = Ctx->RtsAsserted;
    }

    Ctx->RtsAsserted = assertRts;
    if (Ctx->SeBase != NULL && Ctx->InD0 && Ctx->ClocksReady) {
        UkeWrite32(Ctx, UKE_UART_MANUAL_RFR, assertRts ? UKE_UART_RFR_ASSERT : UKE_UART_RFR_DEASSERT);
    }
}

static VOID UkeUartPollWaitInactive(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ ULONG StatusMask,
    _In_ ULONG MaxUs
    )
{
    ULONG waited = 0;
    while (waited < MaxUs) {
        if ((UkeRead32(Ctx, UKE_GENI_STATUS) & StatusMask) == 0U) {
            break;
        }
        KeStallExecutionProcessor(10U);
        waited += 10U;
    }
}

static VOID UkeUartStopCommand(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ uke_u32 CtrlOffset,
    _In_ uke_u32 StatusActiveBit,
    _In_ uke_u32 IrqClearOffset,
    _In_ uke_u32 DoneMask
    )
{
    if ((UkeRead32(Ctx, UKE_GENI_STATUS) & StatusActiveBit) == 0U) {
        return;
    }

    UkeWrite32(Ctx, CtrlOffset, UKE_CMD_CTRL_CANCEL);
    KeMemoryBarrier();
    UkeUartPollWaitInactive(Ctx, StatusActiveBit, UKE_UART_CMD_POLL_US);

    if ((UkeRead32(Ctx, UKE_GENI_STATUS) & StatusActiveBit) != 0U) {
        UkeWrite32(Ctx, CtrlOffset, UKE_CMD_CTRL_ABORT);
        KeMemoryBarrier();
        UkeUartPollWaitInactive(Ctx, StatusActiveBit, UKE_UART_CMD_POLL_US);
    }

    UkeWrite32(Ctx, IrqClearOffset, DoneMask);
}

static VOID UkeUartStartRxLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    if (!Ctx->InD0 || !Ctx->FileOpen || !Ctx->ClocksReady || Ctx->SeBase == NULL) {
        return;
    }
    if ((UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) {
        return;
    }
    KeMemoryBarrier();
    UkeWrite32(Ctx, UKE_GENI_S_CMD0, UKE_UART_S_CMD_START_RX);
    KeMemoryBarrier();
}

static VOID UkeUartApplyHardwareRegsLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    UKE_UART_REG_FRAME regs;
    uke_u32 rxWm;
    uke_u32 rfrWm;
    uke_u32 serClkCfg = 0U;

    if (!UkeUartBuildLineRegs(&Ctx->LineCfg, &regs)) {
        return;
    }

    rxWm = UkeUartComputeRxWatermark(Ctx->RxFifoWords, Ctx->HwCfg.IsConsoleUart);
    rfrWm = UkeUartComputeRfrWatermark(Ctx->RxFifoWords);

    UkeUartComputeDivForSourceClock(
        (Ctx->ActiveCoreHz != 0U) ? Ctx->ActiveCoreHz : 7372800U,
        Ctx->LineCfg.BaudRate,
        &serClkCfg
        );
    Ctx->LastSerClkCfg = serClkCfg;

    UkeWrite32(Ctx, UKE_SE_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_CLK_SEL, Ctx->ActiveDfsSlot & UKE_GENI_CLK_SEL_MASK);
    UkeWrite32(Ctx, UKE_GENI_BYTE_GRANULARITY, 0U);
    UkeWrite32(Ctx, UKE_UART_IO_MACRO_CTRL, UKE_UART_IO_MACRO_DEFAULT);
    UkeWrite32(Ctx, UKE_UART_RX_STALE_CNT, UKE_UART_RX_STALE_DEFAULT);

    UkeWrite32(Ctx, UKE_GENI_TX_WATERMARK, UKE_UART_TX_WM_WORDS);
    UkeWrite32(Ctx, UKE_GENI_RX_WATERMARK, rxWm);
    UkeWrite32(Ctx, UKE_GENI_RX_RFR_WATERMARK, rfrWm);

    UkeWrite32(Ctx, UKE_GENI_SER_M_CLK_CFG, serClkCfg);
    UkeWrite32(Ctx, UKE_GENI_SER_S_CLK_CFG, serClkCfg);

    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG0, regs.TxPackingCfg0);
    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG1, regs.TxPackingCfg1);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG0, regs.RxPackingCfg0);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG1, regs.RxPackingCfg1);

    UkeWrite32(Ctx, UKE_UART_TX_WORD_LEN, regs.TxWordLen);
    UkeWrite32(Ctx, UKE_UART_RX_WORD_LEN, regs.RxWordLen);
    UkeWrite32(Ctx, UKE_UART_TX_STOP_BIT_LEN, regs.TxStopBitLen);
    UkeWrite32(Ctx, UKE_UART_TX_PARITY_CFG, regs.TxParityCfg);
    UkeWrite32(Ctx, UKE_UART_RX_PARITY_CFG, regs.RxParityCfg);
    UkeWrite32(Ctx, UKE_UART_TX_TRANS_CFG, regs.TxTransCfg);
    UkeWrite32(Ctx, UKE_UART_RX_TRANS_CFG, regs.RxTransCfg);
    UkeWrite32(Ctx, UKE_UART_LOOPBACK_CFG, regs.LoopbackCfg);

    UkeUartUpdateManualRfrLocked(Ctx);
    KeMemoryBarrier();
}

static NTSTATUS UkeUartReconfigureLinePassive(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ const UKE_UART_LINE_CONFIG *NewCfg
    )
{
    UKE_UART_REG_FRAME regs;
    UKE_UART_CLOCK_PLAN plan;
    NTSTATUS status;
    BOOLEAN inD0 = FALSE;

    if (!UkeUartBuildLineRegs(NewCfg, &regs)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!UkeUartPlanBaudClock(NewCfg->BaudRate, &plan)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!ExAcquireRundownProtection(&Ctx->IoRundown)) {
        WdfInterruptAcquireLock(Ctx->Interrupt);
        Ctx->LineCfg = *NewCfg;
        WdfInterruptReleaseLock(Ctx->Interrupt);
        return STATUS_SUCCESS;
    }

    WdfInterruptAcquireLock(Ctx->Interrupt);
    Ctx->LineCfg = *NewCfg;
    inD0 = (Ctx->SeBase != NULL && Ctx->InD0 && Ctx->ClocksReady) ? TRUE : FALSE;
    WdfInterruptReleaseLock(Ctx->Interrupt);

    if (inD0) {
        UkeUartStopCommand(Ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
        UkeUartStopCommand(Ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);

        status = UkeUartProgramRcgRate(Ctx, &plan);
        if (!NT_SUCCESS(status)) {
            ExReleaseRundownProtection(&Ctx->IoRundown);
            return status;
        }

        WdfInterruptAcquireLock(Ctx->Interrupt);
        if (Ctx->SeBase != NULL && Ctx->InD0 && Ctx->ClocksReady) {
            UkeUartApplyHardwareRegsLocked(Ctx);
            if (Ctx->FileOpen) {
                UkeUartStartRxLocked(Ctx);
            }
        }
        WdfInterruptReleaseLock(Ctx->Interrupt);
    }

    ExReleaseRundownProtection(&Ctx->IoRundown);

    if (Ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemEnqueue(Ctx->TelemetryWorkItem);
    }
    return STATUS_SUCCESS;
}

static VOID UkeUartRingPushLocked(_In_ PUKE_UART_DEV_CTX Ctx, _In_ UCHAR Byte)
{
    if (Ctx->RxCount >= UKE_UART_RX_RING_SIZE) {
        Ctx->Errors |= SERIAL_ERROR_QUEUEOVERRUN | SERIAL_ERROR_OVERRUN;
        if (Ctx->WaitMask & SERIAL_EV_ERR) {
            Ctx->PendingWaitEvents |= SERIAL_EV_ERR;
        }
        return;
    }

    Ctx->RxRing[Ctx->RxHead] = Byte;
    Ctx->RxHead = (Ctx->RxHead + 1U) % UKE_UART_RX_RING_SIZE;
    Ctx->RxCount++;
    Ctx->RxBytesTotal += 1U;

    if (Ctx->WaitMask & SERIAL_EV_RXCHAR) {
        Ctx->PendingWaitEvents |= SERIAL_EV_RXCHAR;
    }
    if ((Ctx->WaitMask & SERIAL_EV_RXFLAG) && Byte == Ctx->SerialChars.EventChar) {
        Ctx->PendingWaitEvents |= SERIAL_EV_RXFLAG;
    }
    if ((Ctx->WaitMask & SERIAL_EV_RX80FULL) && Ctx->RxCount >= ((UKE_UART_RX_RING_SIZE * 4U) / 5U)) {
        Ctx->PendingWaitEvents |= SERIAL_EV_RX80FULL;
    }
}

static VOID UkeUartDrainRxFifoLocked(_In_ PUKE_UART_DEV_CTX Ctx, _In_ BOOLEAN PushToRing)
{
    uke_u32 fifoStat = UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
    uke_u32 totalBytes = UkeUartDecodeRxFifoBytes(fifoStat);
    uke_u32 wc = fifoStat & UKE_FIFO_WC_MASK;
    uke_u32 maxWords = (Ctx->RxFifoWords > 0U && Ctx->RxFifoWords <= 64U) ? Ctx->RxFifoWords : 16U;
    uke_u32 wIdx;

    if (wc == 0U || totalBytes == 0U) {
        return;
    }
    if (wc > maxWords) {
        wc = maxWords;
    }

    for (wIdx = 0; wIdx < wc; ++wIdx) {
        uke_u32 wordVal = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
        uke_u32 byteOff = wIdx * 4U;
        uke_u32 rem = (totalBytes > byteOff) ? (totalBytes - byteOff) : 0U;
        uke_u32 valid = (rem > 4U) ? 4U : rem;
        uke_u8 bytes[4];
        uke_u32 b;

        if (!PushToRing || valid == 0U) {
            continue;
        }
        UkeUartExtractFifoWord(wordVal, valid, bytes);
        for (b = 0; b < valid; ++b) {
            UkeUartRingPushLocked(Ctx, bytes[b]);
        }
    }

    if (PushToRing) {
        if (Ctx->RxReadyNotification && Ctx->RxCount > 0U) {
            Ctx->RxReadyNotification = FALSE;
            Ctx->RxReadyPending = TRUE;
        }

        UkeUartUpdateManualRfrLocked(Ctx);
    }
}

static VOID UkeUartEnableIrqsLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    UkeWrite32(Ctx, UKE_SE_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_EN_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_EN_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, UKE_M_IRQ_DEFAULT_EN);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, UKE_S_IRQ_DEFAULT_EN);
    UkeWrite32(Ctx, UKE_SE_IRQ_EN, UKE_SE_IRQ_EN_MS_ONLY);
    KeMemoryBarrier();
}

static VOID UkeUartDisableIrqsLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    UkeWrite32(Ctx, UKE_SE_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_SE_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_EN_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_EN_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    KeMemoryBarrier();
}

static VOID UkeUartPollCtsLocked(_In_ PUKE_UART_DEV_CTX Ctx)
{
    ULONG ios = UkeRead32(Ctx, UKE_GENI_IOS);
    ULONG cts = ((ios & UKE_GENI_IOS_CTS_N) == 0U) ? 1U : 0U;

    if (cts != Ctx->PrevCtsState) {
        Ctx->PrevCtsState = cts;
        if (Ctx->WaitMask & SERIAL_EV_CTS) {
            Ctx->PendingWaitEvents |= SERIAL_EV_CTS;
        }
    }
}

NTSTATUS UkeUartEvtInterruptDisable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE AssociatedDevice)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(AssociatedDevice);

    UNREFERENCED_PARAMETER(Interrupt);

    ctx->InD0 = FALSE;
    ctx->TxActive = FALSE;
    ctx->TxPendingInFifo = 0U;
    ctx->TxDrainActive = FALSE;
    if (ctx->SeBase != NULL && ctx->ClocksReady) {
        UkeUartDisableIrqsLocked(ctx);
    }

    return STATUS_SUCCESS;
}

BOOLEAN UkeUartEvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(WdfInterruptGetDevice(Interrupt));
    uke_u32 mIrq;
    uke_u32 sIrq;
    uke_u32 mEn;
    uke_u32 sEn;
    uke_u32 dmaTxIrq;
    uke_u32 dmaTxEn;
    uke_u32 dmaRxIrq;
    uke_u32 dmaRxEn;
    BOOLEAN queueDpc = FALSE;

    UNREFERENCED_PARAMETER(MessageID);

    if (ctx->SeBase == NULL || !ctx->InD0 || !ctx->ClocksReady) {
        return FALSE;
    }

    mIrq = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
    sIrq = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
    mEn = UkeRead32(ctx, UKE_GENI_M_IRQ_EN);
    sEn = UkeRead32(ctx, UKE_GENI_S_IRQ_EN);
    dmaTxIrq = UkeRead32(ctx, UKE_SE_DMA_TX_IRQ_STAT);
    dmaTxEn = UkeRead32(ctx, UKE_SE_DMA_TX_IRQ_EN);
    dmaRxIrq = UkeRead32(ctx, UKE_SE_DMA_RX_IRQ_STAT);
    dmaRxEn = UkeRead32(ctx, UKE_SE_DMA_RX_IRQ_EN);

    if ((mIrq & mEn) == 0U &&
        (sIrq & sEn) == 0U &&
        (dmaTxIrq & dmaTxEn) == 0U &&
        (dmaRxIrq & dmaRxEn) == 0U) {
        ctx->IsrSpurious++;
        return FALSE;
    }

    ctx->IsrTotal++;

    if (dmaTxIrq != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, dmaTxIrq);
    }
    if (dmaRxIrq != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, dmaRxIrq);
    }

    if (sIrq & UKE_S_IRQ_ERR_MASK) {
        ctx->LastErrIrq = sIrq;
        if (sIrq & UKE_S_IRQ_GP0_PARITY) {
            ctx->Errors |= SERIAL_ERROR_PARITY;
        }
        if (sIrq & UKE_S_IRQ_GP1_FRAME) {
            ctx->Errors |= SERIAL_ERROR_FRAMING;
        }
        if (sIrq & UKE_S_IRQ_GP2_BREAK) {
            ctx->Errors |= SERIAL_ERROR_BREAK;
            if (ctx->WaitMask & SERIAL_EV_BREAK) {
                ctx->PendingWaitEvents |= SERIAL_EV_BREAK;
            }
        }
        if (sIrq & UKE_S_IRQ_GP3_OVERRUN) {
            ctx->Errors |= SERIAL_ERROR_OVERRUN;
        }
        if (ctx->WaitMask & SERIAL_EV_ERR) {
            ctx->PendingWaitEvents |= SERIAL_EV_ERR;
        }
    }

    /* Drain RX FIFO before clearing S_IRQ_CLEAR so level-triggered RX_FIFO_WM does not re-latch */
    if (sIrq & UKE_S_IRQ_RX_DATA_MASK) {
        UkeUartDrainRxFifoLocked(ctx, TRUE);
        if (ctx->RxReadyPending) {
            queueDpc = TRUE;
        }
    }

    if (sIrq != 0U) {
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, sIrq);
    }

    if (mIrq & UKE_M_IRQ_ERR_MASK) {
        ctx->LastErrIrq = mIrq;
    }

    if (mIrq & (UKE_M_IRQ_CMD_DONE | UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT)) {
        if (ctx->TxActive) {
            ctx->TxActive = FALSE;
            ctx->TxPendingInFifo = 0U;
            if (ctx->WaitMask & SERIAL_EV_TXEMPTY) {
                ctx->PendingWaitEvents |= SERIAL_EV_TXEMPTY;
            }
        }
        if (ctx->TxReadyNotification) {
            ctx->TxReadyNotification = FALSE;
            ctx->TxReadyPending = TRUE;
            queueDpc = TRUE;
        }
        if (ctx->TxDrainActive) {
            ctx->TxDrainActive = FALSE;
            ctx->TxDrainPending = TRUE;
            queueDpc = TRUE;
        }
    }

    if (mIrq != 0U) {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, mIrq);
    }

    UkeUartPollCtsLocked(ctx);
    if (ctx->PendingWaitEvents != 0U) {
        queueDpc = TRUE;
    }

    KeMemoryBarrier();

    if (queueDpc) {
        WdfInterruptQueueDpcForIsr(Interrupt);
    }

    return TRUE;
}

static VOID UkeUartDispatchNotifications(_In_ WDFDEVICE Device)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    BOOLEAN doRxReady = FALSE;
    BOOLEAN doTxReady = FALSE;
    BOOLEAN doTxDrain = FALSE;
    ULONG waitEvents = 0;

    WdfInterruptAcquireLock(ctx->Interrupt);
    doRxReady = ctx->RxReadyPending;
    ctx->RxReadyPending = FALSE;
    doTxReady = ctx->TxReadyPending;
    ctx->TxReadyPending = FALSE;
    doTxDrain = ctx->TxDrainPending;
    ctx->TxDrainPending = FALSE;
    waitEvents = ctx->PendingWaitEvents & ctx->WaitMask;
    ctx->PendingWaitEvents &= ~waitEvents;
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (doRxReady && ctx->PioReceive != NULL) {
        SerCx2PioReceiveReady(ctx->PioReceive);
    }
    if (doTxReady && ctx->PioTransmit != NULL) {
        SerCx2PioTransmitReady(ctx->PioTransmit);
    }
    if (doTxDrain && ctx->PioTransmit != NULL) {
        SerCx2PioTransmitDrainFifoComplete(ctx->PioTransmit);
    }
    if (waitEvents != 0U) {
        SerCx2CompleteWait(Device, waitEvents);
    }
}

VOID UkeUartEvtInterruptDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    UNREFERENCED_PARAMETER(Interrupt);
    UkeUartDispatchNotifications((WDFDEVICE)AssociatedObject);
}

VOID UkeUartEvtNotifyDpc(_In_ WDFDPC Dpc)
{
    UkeUartDispatchNotifications((WDFDEVICE)WdfDpcGetParentObject(Dpc));
}

VOID UkeUartEvtTelemetryWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(WdfWorkItemGetParentObject(WorkItem));

    UkeUartWriteParamDword(L"UartSePhysLo", ctx->SePhysBase.LowPart);
    UkeUartWriteParamDword(L"UartHwRev", ctx->HwRev);
    UkeUartWriteParamDword(L"UartHwProto", ctx->HwProto);
    UkeUartWriteParamDword(L"UartTxFifoWords", ctx->TxFifoWords);
    UkeUartWriteParamDword(L"UartRxFifoWords", ctx->RxFifoWords);
    UkeUartWriteParamDword(L"UartClocksReady", ctx->ClocksReady ? 1U : 0U);
    UkeUartWriteParamDword(L"UartClockStatus", (ULONG)ctx->ClockStatus);
    UkeUartWriteParamDword(L"UartSymLinkStatus", (ULONG)ctx->SymLinkStatus);
    UkeUartWriteParamDword(L"UartDfsCtrl", ctx->LastDfsCtrl);
    UkeUartWriteParamDword(L"UartCfgRcgr", ctx->LastCfgRcgr);
    UkeUartWriteParamDword(L"UartMReg", ctx->LastMReg);
    UkeUartWriteParamDword(L"UartNReg", ctx->LastNReg);
    UkeUartWriteParamDword(L"UartSerClkCfg", ctx->LastSerClkCfg);
    UkeUartWriteParamDword(L"UartCoreHz", ctx->ActiveCoreHz);
    UkeUartWriteParamDword(L"UartActiveDfsSlot", ctx->ActiveDfsSlot);
    UkeUartWriteParamDword(L"UartBaud", ctx->LineCfg.BaudRate);
    UkeUartWriteParamDword(L"UartOpenCount", ctx->OpenCount);
    UkeUartWriteParamDword(L"UartTxBytes", ctx->TxBytesTotal);
    UkeUartWriteParamDword(L"UartRxBytes", ctx->RxBytesTotal);
    UkeUartWriteParamDword(L"UartIsrTotal", ctx->IsrTotal);
    UkeUartWriteParamDword(L"UartIsrSpurious", ctx->IsrSpurious);
    UkeUartWriteParamDword(L"UartLastErrIrq", ctx->LastErrIrq);

    {
        BOOLEAN snapOk = FALSE;
        ULONG geniIos = 0U;
        ULONG geniStatus = 0U;
        ULONG seIrqEn = 0U;
        ULONG mIrqEn = 0U;
        ULONG sIrqEn = 0U;

        WdfInterruptAcquireLock(ctx->Interrupt);
        if (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) {
            snapOk = TRUE;
            geniIos = UkeRead32(ctx, UKE_GENI_IOS);
            geniStatus = UkeRead32(ctx, UKE_GENI_STATUS);
            seIrqEn = UkeRead32(ctx, UKE_SE_IRQ_EN);
            mIrqEn = UkeRead32(ctx, UKE_GENI_M_IRQ_EN);
            sIrqEn = UkeRead32(ctx, UKE_GENI_S_IRQ_EN);
        }
        WdfInterruptReleaseLock(ctx->Interrupt);

        UkeUartWriteParamDword(L"UartDmaIfEnRo", ctx->DmaIfEnRo);
        if (snapOk) {
            UkeUartWriteParamDword(L"UartGeniIos", geniIos);
            UkeUartWriteParamDword(L"UartGeniStatus", geniStatus);
            UkeUartWriteParamDword(L"UartSeIrqEn", seIrqEn);
            UkeUartWriteParamDword(L"UartMIrqEn", mIrqEn);
            UkeUartWriteParamDword(L"UartSIrqEn", sIrqEn);
        }
    }
}

static VOID UkeUartSetupOptionalComSymLink(_In_ PUKE_UART_DEV_CTX Ctx)
{
    WDFKEY devKey = NULL;
    DECLARE_CONST_UNICODE_STRING(valName, L"PortName");
    DECLARE_UNICODE_STRING_SIZE(portName, 16);
    UNICODE_STRING pdoName;
    WDFMEMORY pdoNameMem = NULL;
    WDF_OBJECT_ATTRIBUTES memAttrs;
    NTSTATUS status;

    Ctx->SymLinkStatus = STATUS_NOT_FOUND;
    Ctx->HasDosSymLink = FALSE;

    status = WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &devKey);
    if (!NT_SUCCESS(status)) {
        Ctx->SymLinkStatus = status;
        return;
    }

    status = WdfRegistryQueryUnicodeString(devKey, &valName, NULL, &portName);
    WdfRegistryClose(devKey);
    if (!NT_SUCCESS(status) || portName.Length == 0) {
        Ctx->SymLinkStatus = status;
        return;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&memAttrs);
    memAttrs.ParentObject = Ctx->Device;
    status = WdfDeviceAllocAndQueryProperty(
        Ctx->Device,
        DevicePropertyPhysicalDeviceObjectName,
        NonPagedPoolNx,
        &memAttrs,
        &pdoNameMem
        );
    if (!NT_SUCCESS(status)) {
        Ctx->SymLinkStatus = status;
        return;
    }

    {
        size_t nameBytes = 0;
        PWSTR pdoBuf = (PWSTR)WdfMemoryGetBuffer(pdoNameMem, &nameBytes);
        if (pdoBuf == NULL || nameBytes < sizeof(WCHAR)) {
            Ctx->SymLinkStatus = STATUS_UNSUCCESSFUL;
            return;
        }
        RtlInitUnicodeString(&pdoName, pdoBuf);
    }

    {
        DECLARE_CONST_UNICODE_STRING(dosPrefix, L"\\DosDevices\\");
        Ctx->DosSymLink.Buffer = Ctx->DosSymLinkBuf;
        Ctx->DosSymLink.Length = 0;
        Ctx->DosSymLink.MaximumLength = sizeof(Ctx->DosSymLinkBuf);
        RtlCopyUnicodeString(&Ctx->DosSymLink, &dosPrefix);
        status = RtlAppendUnicodeStringToString(&Ctx->DosSymLink, &portName);
        if (!NT_SUCCESS(status)) {
            Ctx->SymLinkStatus = status;
            return;
        }
    }

    status = IoCreateSymbolicLink(&Ctx->DosSymLink, &pdoName);
    if (NT_SUCCESS(status)) {
        Ctx->HasDosSymLink = TRUE;
        if (pdoName.Length < sizeof(Ctx->PdoNameBuf)) {
            RtlCopyMemory(Ctx->PdoNameBuf, pdoName.Buffer, pdoName.Length);
            Ctx->PdoNameBuf[pdoName.Length / sizeof(WCHAR)] = L'\0';
            (void)RtlWriteRegistryValue(
                RTL_REGISTRY_DEVICEMAP,
                L"SERIALCOMM",
                Ctx->PdoNameBuf,
                REG_SZ,
                portName.Buffer,
                portName.Length + sizeof(WCHAR)
                );
        }
    }
    Ctx->SymLinkStatus = status;
}

static VOID UkeUartResetDmaFsm(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ uke_u32 FsmRstOffset,
    _In_ uke_u32 IrqStatOffset,
    _In_ uke_u32 IrqClrOffset
    )
{
    ULONG waited = 0U;

    UkeWrite32(Ctx, FsmRstOffset, 1U);
    KeMemoryBarrier();
    while (waited < UKE_UART_CMD_POLL_US) {
        if ((UkeRead32(Ctx, IrqStatOffset) & UKE_SE_DMA_RESET_DONE) != 0U) {
            break;
        }
        KeStallExecutionProcessor(10U);
        waited += 10U;
    }
    UkeWrite32(Ctx, IrqClrOffset, 0xFFFFFFFFU);
}

static VOID UkeUartInitAndQuiesceSe(_In_ PUKE_UART_DEV_CTX Ctx)
{
    /* Quiesce any active UEFI/bootloader console UART state BEFORE KMDF connects the GSI */
    UkeWrite32(Ctx, UKE_SE_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_SE_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_EN_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_EN_CLR, 0xFFFFFFFFU);
    KeMemoryBarrier();

    UkeUartStopCommand(Ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
    UkeUartStopCommand(Ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);

    if ((UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) & 1U) != 0U) {
        UkeUartResetDmaFsm(Ctx, UKE_SE_DMA_TX_FSM_RST, UKE_SE_DMA_TX_IRQ_STAT, UKE_SE_DMA_TX_IRQ_CLR);
        UkeUartResetDmaFsm(Ctx, UKE_SE_DMA_RX_FSM_RST, UKE_SE_DMA_RX_IRQ_STAT, UKE_SE_DMA_RX_IRQ_CLR);
    }

    UkeWrite32(Ctx, UKE_GENI_CGC_CTRL, UkeRead32(Ctx, UKE_GENI_CGC_CTRL) | UKE_GENI_CGC_CTRL_DEFAULT);
    UkeWrite32(Ctx, UKE_SE_DMA_GENERAL_CFG, UkeRead32(Ctx, UKE_SE_DMA_GENERAL_CFG) | UKE_SE_DMA_GENERAL_CFG_DEFAULT);
    UkeWrite32(Ctx, UKE_GENI_OUTPUT_CTRL, UKE_GENI_OUTPUT_CTRL_DEFAULT);
    UkeWrite32(Ctx, UKE_GENI_FORCE_DEFAULT_REG, 1U);
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
    KeMemoryBarrier();

    UkeUartDrainRxFifoLocked(Ctx, FALSE);

    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    KeMemoryBarrier();
}

NTSTATUS UkeUartEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    ULONG count;
    ULONG i;
    BOOLEAN foundMem = FALSE;
    uke_u32 hwParam0;
    uke_u32 hwParam1;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory && !foundMem) {
            if (desc->u.Memory.Length < 0x1000U) {
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            ctx->SePhysBase = desc->u.Memory.Start;
            ctx->SeSpan = desc->u.Memory.Length;
            ctx->SeBase = (volatile ULONG *)MmMapIoSpaceEx(
                ctx->SePhysBase,
                ctx->SeSpan,
                PAGE_READWRITE | PAGE_NOCACHE
                );
            if (ctx->SeBase == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            foundMem = TRUE;
            break;
        }
    }

    if (!foundMem) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    status = UkeArbClientConnectWithRetry(&ctx->Arb, &GUID_UKE_ARB_CLIENT_UART, "uke-qup-uart", 5000U);
    if (!NT_SUCCESS(status)) {
        UkeUartUnmapAll(ctx);
        return status;
    }

    ctx->HasHwCfg = UkeUartLookupConfig((uke_u64)ctx->SePhysBase.QuadPart, &ctx->HwCfg);
    ctx->HasWrapSpec = UkeUartGetWrapClockSpec((uke_u64)ctx->SePhysBase.QuadPart, &ctx->WrapSpec);
    status = UkeUartEnableClocksAndPins(ctx);
    if (!NT_SUCCESS(status)) {
        UkeUartUnmapAll(ctx);
        return status;
    }

    ctx->HwRev = UkeRead32(ctx, UKE_GENI_FW_REVISION_RO);
    ctx->HwProto = (ctx->HwRev >> 8) & 0xFFU;
    ctx->DmaIfEnRo = UkeRead32(ctx, UKE_GENI_DMA_IF_EN_RO);
    if (ctx->HwProto != UKE_GENI_HW_PROTO_UART) {
        UkeUartUnmapAll(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    hwParam0 = UkeRead32(ctx, UKE_SE_HW_PARAM_0);
    hwParam1 = UkeRead32(ctx, UKE_SE_HW_PARAM_1);
    ctx->TxFifoWords = (hwParam0 >> 16) & UKE_SE_HW_PARAM_FIFO_DEPTH_MASK;
    ctx->RxFifoWords = (hwParam1 >> 16) & UKE_SE_HW_PARAM_FIFO_DEPTH_MASK;
    if (ctx->TxFifoWords == 0U || ctx->TxFifoWords > 256U) {
        ctx->TxFifoWords = 16U;
    }
    if (ctx->RxFifoWords == 0U || ctx->RxFifoWords > 256U) {
        ctx->RxFifoWords = 16U;
    }

    UkeUartInitAndQuiesceSe(ctx);
    UkeUartSetupOptionalComSymLink(ctx);

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->TelemetryWorkItem);
    }

    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ctx->InD0 = FALSE;
    if (ctx->SeBase != NULL && ctx->ClocksReady) {
        UkeUartDisableIrqsLocked(ctx);
    }
    ctx->ClocksReady = FALSE;

    if (ctx->NotifyDpc != NULL) {
        (void)WdfDpcCancel(ctx->NotifyDpc, TRUE);
    }

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }

    if (ctx->HasDosSymLink) {
        if (ctx->PdoNameBuf[0] != L'\0') {
            (void)RtlDeleteRegistryValue(RTL_REGISTRY_DEVICEMAP, L"SERIALCOMM", ctx->PdoNameBuf);
        }
        (void)IoDeleteSymbolicLink(&ctx->DosSymLink);
        ctx->HasDosSymLink = FALSE;
    }

    UkeUartUnmapAll(ctx);
    UkeArbClientDisconnect(&ctx->Arb, TRUE);

    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);

    UNREFERENCED_PARAMETER(PreviousState);

    if (ctx->SeBase == NULL || !ctx->ClocksReady) {
        return STATUS_DEVICE_NOT_READY;
    }

    UkeUartStopCommand(ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
    UkeUartStopCommand(ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);

    WdfInterruptAcquireLock(ctx->Interrupt);
    ctx->InD0 = TRUE;
    UkeUartApplyHardwareRegsLocked(ctx);
    UkeUartEnableIrqsLocked(ctx);
    if (ctx->FileOpen) {
        UkeUartStartRxLocked(ctx);
    }
    WdfInterruptReleaseLock(ctx->Interrupt);
    ExReInitializeRundownProtection(&ctx->IoRundown);

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->TelemetryWorkItem);
    }

    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    BOOLEAN canStopHw = FALSE;

    UNREFERENCED_PARAMETER(TargetState);

    /* EvtDeviceD0Exit runs after EvtInterruptDisable; never call WdfInterruptAcquireLock here. */
    ctx->InD0 = FALSE;
    ExWaitForRundownProtectionRelease(&ctx->IoRundown);
    canStopHw = (ctx->SeBase != NULL && ctx->ClocksReady) ? TRUE : FALSE;
    ctx->TxActive = FALSE;
    ctx->TxPendingInFifo = 0U;
    ctx->TxDrainActive = FALSE;
    if (canStopHw) {
        UkeUartDisableIrqsLocked(ctx);
    }

    if (canStopHw) {
        UkeUartStopCommand(ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
        UkeUartStopCommand(ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);
        UkeUartDisableIrqsLocked(ctx);
    }

    if (ctx->NotifyDpc != NULL) {
        (void)WdfDpcCancel(ctx->NotifyDpc, TRUE);
    }

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }

    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtFileOpen(_In_ WDFDEVICE Device)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);

    WdfInterruptAcquireLock(ctx->Interrupt);
    ctx->FileOpen = TRUE;
    ctx->RxHead = 0U;
    ctx->RxTail = 0U;
    ctx->RxCount = 0U;
    ctx->Errors = 0U;
    ctx->PendingWaitEvents = 0U;
    ctx->TxActive = FALSE;
    ctx->TxPendingInFifo = 0U;
    ctx->TxDrainActive = FALSE;
    ctx->DtrAsserted = TRUE;
    ctx->RtsAsserted = TRUE;
    if (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) {
        UkeUartUpdateManualRfrLocked(ctx);
        UkeUartDrainRxFifoLocked(ctx, FALSE);
        UkeUartStartRxLocked(ctx);
        ctx->PrevCtsState = ((UkeRead32(ctx, UKE_GENI_IOS) & UKE_GENI_IOS_CTS_N) == 0U) ? 1U : 0U;
    } else {
        ctx->PrevCtsState = 0U;
    }
    ctx->OpenCount++;
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->TelemetryWorkItem);
    }

    return STATUS_SUCCESS;
}

VOID UkeUartEvtFileClose(_In_ WDFDEVICE Device)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    BOOLEAN inD0 = FALSE;

    WdfInterruptAcquireLock(ctx->Interrupt);
    ctx->FileOpen = FALSE;
    ctx->DtrAsserted = FALSE;
    ctx->RtsAsserted = FALSE;
    ctx->TxReadyNotification = FALSE;
    ctx->RxReadyNotification = FALSE;
    ctx->TxDrainActive = FALSE;
    ctx->WaitMask = 0U;
    ctx->PendingWaitEvents = 0U;
    inD0 = (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) ? TRUE : FALSE;
    if (inD0) {
        if (ctx->BreakActive) {
            ctx->BreakActive = FALSE;
            UkeWrite32(ctx, UKE_GENI_M_CMD0, UKE_UART_M_CMD_STOP_BREAK);
        }
        UkeUartUpdateManualRfrLocked(ctx);
    } else {
        ctx->BreakActive = FALSE;
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (inD0) {
        UkeUartStopCommand(ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
        UkeUartStopCommand(ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);
    }

    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->TelemetryWorkItem);
    }
}

VOID UkeUartEvtSetWaitMask(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request, _In_ ULONG WaitMask)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);

    WdfInterruptAcquireLock(ctx->Interrupt);
    ctx->WaitMask = WaitMask;
    ctx->PendingWaitEvents = 0U;
    WdfInterruptReleaseLock(ctx->Interrupt);

    WdfRequestComplete(Request, STATUS_SUCCESS);
}

VOID UkeUartEvtPurgeFifos(_In_ WDFDEVICE Device, _In_ BOOLEAN PurgeRxFifo, _In_ BOOLEAN PurgeTxFifo)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    BOOLEAN inD0 = FALSE;

    WdfInterruptAcquireLock(ctx->Interrupt);
    inD0 = (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) ? TRUE : FALSE;
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (PurgeRxFifo) {
        if (inD0) {
            UkeUartStopCommand(ctx, UKE_GENI_S_CMD_CTRL, UKE_GENI_S_ACTIVE, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT);
        }
        WdfInterruptAcquireLock(ctx->Interrupt);
        inD0 = (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) ? TRUE : FALSE;
        if (inD0) {
            UkeUartDrainRxFifoLocked(ctx, FALSE);
        }
        ctx->RxHead = 0U;
        ctx->RxTail = 0U;
        ctx->RxCount = 0U;
        ctx->Errors = 0U;
        if (inD0) {
            UkeUartUpdateManualRfrLocked(ctx);
            if (ctx->FileOpen) {
                UkeUartStartRxLocked(ctx);
            }
        }
        WdfInterruptReleaseLock(ctx->Interrupt);
    }

    if (PurgeTxFifo) {
        if (inD0) {
            UkeUartStopCommand(ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);
        }
        WdfInterruptAcquireLock(ctx->Interrupt);
        ctx->TxActive = FALSE;
        ctx->TxPendingInFifo = 0U;
        ctx->TxDrainActive = FALSE;
        WdfInterruptReleaseLock(ctx->Interrupt);
    }
}

NTSTATUS UkeUartEvtApplyConfig(_In_ WDFDEVICE Device, _In_ PVOID ConnectionParameters)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    const PNP_SERIAL_BUS_DESCRIPTOR *busHdr;
    const UKE_ACPI_UART_SERIAL_BUS_DESC *uartDesc;
    UKE_UART_LINE_CONFIG newCfg;
    USHORT flags;
    UCHAR dbCode;
    UCHAR sbCode;

    WdfInterruptAcquireLock(ctx->Interrupt);
    newCfg = ctx->LineCfg;
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (ConnectionParameters == NULL) {
        return UkeUartReconfigureLinePassive(ctx, &newCfg);
    }

    busHdr = (const PNP_SERIAL_BUS_DESCRIPTOR *)ConnectionParameters;
    if (busHdr->Tag != SERIAL_BUS_DESCRIPTOR ||
        busHdr->SerialBusType != SERIAL_BUS_UART_DESCRIPTOR_TYPE ||
        busHdr->TypeDataLength < 9U) {
        return STATUS_INVALID_PARAMETER;
    }

    uartDesc = (const UKE_ACPI_UART_SERIAL_BUS_DESC *)ConnectionParameters;
    flags = busHdr->TypeSpecificFlags;
    if (uartDesc->DefaultBaudRate != 0U) {
        newCfg.BaudRate = uartDesc->DefaultBaudRate;
    }

    dbCode = (UCHAR)((flags >> 2) & 0x7U);
    if (dbCode > 3U) {
        return STATUS_INVALID_PARAMETER;
    }
    newCfg.DataBits = (uke_u8)(5U + dbCode);

    sbCode = (UCHAR)((flags >> 5) & 0x3U);
    if (sbCode == 1U) {
        newCfg.StopBits = UKE_UART_STOP_1;
    } else if (sbCode == 2U) {
        newCfg.StopBits = UKE_UART_STOP_1_5;
    } else if (sbCode == 3U) {
        newCfg.StopBits = UKE_UART_STOP_2;
    } else {
        return STATUS_INVALID_PARAMETER;
    }

    /* ACPI 6.4 Table 6-197 Parity: 0=None, 1=Even, 2=Odd, 3=Mark, 4=Space */
    switch (uartDesc->Parity) {
    case 0:  newCfg.Parity = UKE_UART_PARITY_NONE; break;
    case 1:  newCfg.Parity = UKE_UART_PARITY_EVEN; break;
    case 2:  newCfg.Parity = UKE_UART_PARITY_ODD; break;
    case 3:  newCfg.Parity = UKE_UART_PARITY_MARK; break;
    case 4:  newCfg.Parity = UKE_UART_PARITY_SPACE; break;
    default: return STATUS_INVALID_PARAMETER;
    }

    newCfg.CtsFlowControl = ((flags & 0x3U) == 1U && ctx->HwCfg.HasFlowPins) ? UKE_TRUE : UKE_FALSE;

    return UkeUartReconfigureLinePassive(ctx, &newCfg);
}

static NTSTATUS UkeUartHandleBaudIoctl(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ WDFREQUEST Request,
    _In_ BOOLEAN IsSet,
    _Out_ size_t *OutInfo
    )
{
    NTSTATUS status;
    PSERIAL_BAUD_RATE baudBuf = NULL;

    *OutInfo = 0;
    if (IsSet) {
        UKE_UART_LINE_CONFIG newCfg;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_BAUD_RATE), (PVOID *)&baudBuf, NULL);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        WdfInterruptAcquireLock(Ctx->Interrupt);
        newCfg = Ctx->LineCfg;
        WdfInterruptReleaseLock(Ctx->Interrupt);
        newCfg.BaudRate = baudBuf->BaudRate;
        return UkeUartReconfigureLinePassive(Ctx, &newCfg);
    }

    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_BAUD_RATE), (PVOID *)&baudBuf, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WdfInterruptAcquireLock(Ctx->Interrupt);
    baudBuf->BaudRate = Ctx->LineCfg.BaudRate;
    WdfInterruptReleaseLock(Ctx->Interrupt);
    *OutInfo = sizeof(SERIAL_BAUD_RATE);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeUartHandleLineControlIoctl(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ WDFREQUEST Request,
    _In_ BOOLEAN IsSet,
    _Out_ size_t *OutInfo
    )
{
    NTSTATUS status;
    PSERIAL_LINE_CONTROL lcBuf = NULL;

    *OutInfo = 0;
    if (IsSet) {
        UKE_UART_LINE_CONFIG newCfg;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_LINE_CONTROL), (PVOID *)&lcBuf, NULL);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        WdfInterruptAcquireLock(Ctx->Interrupt);
        newCfg = Ctx->LineCfg;
        WdfInterruptReleaseLock(Ctx->Interrupt);
        newCfg.DataBits = lcBuf->WordLength;
        newCfg.StopBits = lcBuf->StopBits;
        newCfg.Parity = lcBuf->Parity;
        return UkeUartReconfigureLinePassive(Ctx, &newCfg);
    }

    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_LINE_CONTROL), (PVOID *)&lcBuf, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WdfInterruptAcquireLock(Ctx->Interrupt);
    lcBuf->WordLength = Ctx->LineCfg.DataBits;
    lcBuf->StopBits = Ctx->LineCfg.StopBits;
    lcBuf->Parity = Ctx->LineCfg.Parity;
    WdfInterruptReleaseLock(Ctx->Interrupt);
    *OutInfo = sizeof(SERIAL_LINE_CONTROL);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeUartHandleHandflowIoctl(
    _In_ PUKE_UART_DEV_CTX Ctx,
    _In_ WDFREQUEST Request,
    _In_ BOOLEAN IsSet,
    _Out_ size_t *OutInfo
    )
{
    NTSTATUS status;
    PSERIAL_HANDFLOW hfBuf = NULL;

    *OutInfo = 0;
    if (IsSet) {
        UKE_UART_LINE_CONFIG newCfg;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_HANDFLOW), (PVOID *)&hfBuf, NULL);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if ((hfBuf->ControlHandShake & SERIAL_CONTROL_INVALID) != 0U ||
            (hfBuf->ControlHandShake & SERIAL_DTR_MASK) == SERIAL_DTR_MASK ||
            hfBuf->XonLimit < 0 || hfBuf->XoffLimit < 0) {
            return STATUS_INVALID_PARAMETER;
        }
        WdfInterruptAcquireLock(Ctx->Interrupt);
        Ctx->HandFlow = *hfBuf;
        newCfg = Ctx->LineCfg;
        newCfg.CtsFlowControl = ((hfBuf->ControlHandShake & SERIAL_CTS_HANDSHAKE) != 0U && Ctx->HwCfg.HasFlowPins) ? UKE_TRUE : UKE_FALSE;
        UkeUartUpdateManualRfrLocked(Ctx);
        WdfInterruptReleaseLock(Ctx->Interrupt);
        return UkeUartReconfigureLinePassive(Ctx, &newCfg);
    }

    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_HANDFLOW), (PVOID *)&hfBuf, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WdfInterruptAcquireLock(Ctx->Interrupt);
    *hfBuf = Ctx->HandFlow;
    WdfInterruptReleaseLock(Ctx->Interrupt);
    *OutInfo = sizeof(SERIAL_HANDFLOW);
    return STATUS_SUCCESS;
}

NTSTATUS UkeUartEvtControl(
    _In_ WDFDEVICE Device,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetCtx(Device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_SERIAL_SET_BAUD_RATE:
        status = UkeUartHandleBaudIoctl(ctx, Request, TRUE, &info);
        break;
    case IOCTL_SERIAL_GET_BAUD_RATE:
        status = UkeUartHandleBaudIoctl(ctx, Request, FALSE, &info);
        break;
    case IOCTL_SERIAL_SET_LINE_CONTROL:
        status = UkeUartHandleLineControlIoctl(ctx, Request, TRUE, &info);
        break;
    case IOCTL_SERIAL_GET_LINE_CONTROL:
        status = UkeUartHandleLineControlIoctl(ctx, Request, FALSE, &info);
        break;
    case IOCTL_SERIAL_SET_HANDFLOW:
        status = UkeUartHandleHandflowIoctl(ctx, Request, TRUE, &info);
        break;
    case IOCTL_SERIAL_GET_HANDFLOW:
        status = UkeUartHandleHandflowIoctl(ctx, Request, FALSE, &info);
        break;

    case IOCTL_SERIAL_SET_RTS:
    case IOCTL_SERIAL_CLR_RTS:
        WdfInterruptAcquireLock(ctx->Interrupt);
        if ((ctx->HandFlow.FlowReplace & SERIAL_RTS_MASK) == SERIAL_RTS_HANDSHAKE) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            ctx->RtsAsserted = (IoControlCode == IOCTL_SERIAL_SET_RTS);
            if (ctx->SeBase != NULL && ctx->InD0) {
                UkeWrite32(ctx, UKE_UART_MANUAL_RFR, ctx->RtsAsserted ? UKE_UART_RFR_ASSERT : UKE_UART_RFR_DEASSERT);
            }
            status = STATUS_SUCCESS;
        }
        WdfInterruptReleaseLock(ctx->Interrupt);
        break;

    case IOCTL_SERIAL_SET_DTR:
    case IOCTL_SERIAL_CLR_DTR:
        WdfInterruptAcquireLock(ctx->Interrupt);
        ctx->DtrAsserted = (IoControlCode == IOCTL_SERIAL_SET_DTR);
        WdfInterruptReleaseLock(ctx->Interrupt);
        status = STATUS_SUCCESS;
        break;

    case IOCTL_SERIAL_GET_DTRRTS: {
        PULONG outMask = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outMask, NULL);
        if (NT_SUCCESS(status)) {
            ULONG val = 0;
            WdfInterruptAcquireLock(ctx->Interrupt);
            if (ctx->DtrAsserted) {
                val |= SERIAL_DTR_STATE;
            }
            if (ctx->RtsAsserted) {
                val |= SERIAL_RTS_STATE;
            }
            WdfInterruptReleaseLock(ctx->Interrupt);
            *outMask = val;
            info = sizeof(ULONG);
        }
        break;
    }

    case IOCTL_SERIAL_GET_MODEMSTATUS: {
        PULONG outMs = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outMs, NULL);
        if (NT_SUCCESS(status)) {
            ULONG val = 0;
            WdfInterruptAcquireLock(ctx->Interrupt);
            if (ctx->SeBase != NULL && ctx->InD0) {
                ULONG ios = UkeRead32(ctx, UKE_GENI_IOS);
                if ((ios & UKE_GENI_IOS_CTS_N) == 0U) {
                    val |= SERIAL_CTS_STATE;
                }
            }
            WdfInterruptReleaseLock(ctx->Interrupt);
            *outMs = val;
            info = sizeof(ULONG);
        }
        break;
    }

    case IOCTL_SERIAL_GET_COMMSTATUS: {
        PSERIAL_STATUS outStat = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_STATUS), (PVOID *)&outStat, NULL);
        if (NT_SUCCESS(status)) {
            RtlZeroMemory(outStat, sizeof(SERIAL_STATUS));
            WdfInterruptAcquireLock(ctx->Interrupt);
            outStat->Errors = ctx->Errors;
            ctx->Errors = 0U;
            outStat->AmountInInQueue = ctx->RxCount;
            outStat->AmountInOutQueue = ctx->TxActive ? ctx->TxPendingInFifo : 0U;
            if (ctx->LineCfg.CtsFlowControl && ctx->SeBase != NULL && ctx->InD0 &&
                (UkeRead32(ctx, UKE_GENI_IOS) & UKE_GENI_IOS_CTS_N) != 0U) {
                outStat->HoldReasons |= SERIAL_TX_WAITING_FOR_CTS;
            }
            WdfInterruptReleaseLock(ctx->Interrupt);
            info = sizeof(SERIAL_STATUS);
        }
        break;
    }

    case IOCTL_SERIAL_GET_PROPERTIES: {
        PSERIAL_COMMPROP outProp = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_COMMPROP), (PVOID *)&outProp, NULL);
        if (NT_SUCCESS(status)) {
            RtlZeroMemory(outProp, sizeof(SERIAL_COMMPROP));
            outProp->PacketLength = sizeof(SERIAL_COMMPROP);
            outProp->PacketVersion = 2;
            outProp->ServiceMask = SERIAL_SP_SERIALCOMM;
            outProp->MaxBaud = SERIAL_BAUD_USER;
            outProp->ProvSubType = SERIAL_SP_RS232;
            outProp->ProvCapabilities = SERIAL_PCF_SETXCHAR | SERIAL_PCF_PARITY_CHECK |
                                        SERIAL_PCF_TOTALTIMEOUTS | SERIAL_PCF_INTTIMEOUTS |
                                        (ctx->HwCfg.HasFlowPins ? SERIAL_PCF_RTSCTS : 0U);
            outProp->SettableParams = SERIAL_SP_PARITY | SERIAL_SP_BAUD | SERIAL_SP_DATABITS |
                                      SERIAL_SP_STOPBITS | SERIAL_SP_HANDSHAKING | SERIAL_SP_PARITY_CHECK;
            outProp->SettableBaud = SERIAL_BAUD_300 | SERIAL_BAUD_1200 | SERIAL_BAUD_2400 |
                                    SERIAL_BAUD_4800 | SERIAL_BAUD_9600 | SERIAL_BAUD_19200 |
                                    SERIAL_BAUD_38400 | SERIAL_BAUD_57600 | SERIAL_BAUD_115200 |
                                    SERIAL_BAUD_USER;
            outProp->SettableData = SERIAL_DATABITS_5 | SERIAL_DATABITS_6 | SERIAL_DATABITS_7 | SERIAL_DATABITS_8;
            outProp->SettableStopParity = SERIAL_STOPBITS_10 | SERIAL_STOPBITS_15 | SERIAL_STOPBITS_20 |
                                          SERIAL_PARITY_NONE | SERIAL_PARITY_ODD | SERIAL_PARITY_EVEN |
                                          SERIAL_PARITY_MARK | SERIAL_PARITY_SPACE;
            outProp->CurrentTxQueue = ctx->TxFifoWords * 4U;
            outProp->CurrentRxQueue = UKE_UART_RX_RING_SIZE;
            info = sizeof(SERIAL_COMMPROP);
            status = STATUS_SUCCESS;
        }
        break;
    }

    case IOCTL_SERIAL_SET_BREAK_ON:
    case IOCTL_SERIAL_SET_BREAK_OFF:
        WdfInterruptAcquireLock(ctx->Interrupt);
        if (ctx->SeBase != NULL && ctx->InD0) {
            KeMemoryBarrier();
            UkeWrite32(
                ctx,
                UKE_GENI_M_CMD0,
                (IoControlCode == IOCTL_SERIAL_SET_BREAK_ON) ? UKE_UART_M_CMD_START_BREAK : UKE_UART_M_CMD_STOP_BREAK
                );
            KeMemoryBarrier();
        }
        ctx->BreakActive = (IoControlCode == IOCTL_SERIAL_SET_BREAK_ON);
        WdfInterruptReleaseLock(ctx->Interrupt);
        status = STATUS_SUCCESS;
        break;

    case IOCTL_SERIAL_SET_FIFO_CONTROL:
    case IOCTL_SERIAL_SET_MODEM_CONTROL:
        status = STATUS_SUCCESS;
        break;

    case IOCTL_SERIAL_GET_MODEM_CONTROL: {
        PULONG outMcr = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outMcr, NULL);
        if (NT_SUCCESS(status)) {
            ULONG val = 0;
            WdfInterruptAcquireLock(ctx->Interrupt);
            if (ctx->DtrAsserted) {
                val |= 0x01U;
            }
            if (ctx->RtsAsserted) {
                val |= 0x02U;
            }
            if (ctx->LineCfg.Loopback) {
                val |= 0x10U;
            }
            WdfInterruptReleaseLock(ctx->Interrupt);
            *outMcr = val;
            info = sizeof(ULONG);
        }
        break;
    }

    case IOCTL_SERIAL_GET_COMMCONFIG:
        status = STATUS_NOT_SUPPORTED;
        break;

    default:
        status = STATUS_NOT_SUPPORTED;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
    return status;
}

ULONG UkeUartEvtPioReceiveReadBuffer(
    _In_ SERCX2PIORECEIVE PioReceive,
    _Out_writes_(Length) PUCHAR Buffer,
    _In_ ULONG Length
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioReceive)->Dev;
    ULONG copied = 0;

    WdfInterruptAcquireLock(ctx->Interrupt);
    while (copied < Length && ctx->RxCount > 0U) {
        Buffer[copied++] = ctx->RxRing[ctx->RxTail];
        ctx->RxTail = (ctx->RxTail + 1U) % UKE_UART_RX_RING_SIZE;
        ctx->RxCount--;
    }
    if (ctx->RxCount <= UKE_UART_RX_RING_LOW_WM && ctx->SeBase != NULL && ctx->InD0) {
        UkeUartUpdateManualRfrLocked(ctx);
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    return copied;
}

VOID UkeUartEvtPioReceiveEnableReady(_In_ SERCX2PIORECEIVE PioReceive)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioReceive)->Dev;
    BOOLEAN queueDpc = FALSE;

    WdfInterruptAcquireLock(ctx->Interrupt);
    if (ctx->RxCount > 0U) {
        ctx->RxReadyNotification = FALSE;
        ctx->RxReadyPending = TRUE;
        queueDpc = TRUE;
    } else {
        ctx->RxReadyNotification = TRUE;
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (queueDpc && ctx->NotifyDpc != NULL) {
        (void)WdfDpcEnqueue(ctx->NotifyDpc);
    }
}

BOOLEAN UkeUartEvtPioReceiveCancelReady(_In_ SERCX2PIORECEIVE PioReceive)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioReceive)->Dev;
    BOOLEAN cancelled;

    WdfInterruptAcquireLock(ctx->Interrupt);
    cancelled = (ctx->RxReadyNotification || ctx->RxReadyPending) ? TRUE : FALSE;
    ctx->RxReadyNotification = FALSE;
    ctx->RxReadyPending = FALSE;
    WdfInterruptReleaseLock(ctx->Interrupt);

    return cancelled;
}

ULONG UkeUartEvtPioTransmitWriteBuffer(
    _In_ SERCX2PIOTRANSMIT PioTransmit,
    _In_reads_(Length) PUCHAR Buffer,
    _In_ ULONG Length
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    ULONG chunk = 0;
    ULONG fifoWc;
    ULONG freeWords;
    ULONG freeBytes;
    ULONG offset;

    if (Length == 0U || Buffer == NULL) {
        return 0U;
    }

    WdfInterruptAcquireLock(ctx->Interrupt);
    if (ctx->SeBase != NULL && ctx->InD0 &&
        !ctx->TxActive &&
        (UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) == 0U) {
        fifoWc = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS) & UKE_FIFO_WC_MASK;
        freeWords = (ctx->TxFifoWords > fifoWc) ? (ctx->TxFifoWords - fifoWc) : 0U;
        freeBytes = freeWords * 4U;
        chunk = (Length < freeBytes) ? Length : freeBytes;

        if (chunk > 0U) {
            UkeWrite32(ctx, UKE_UART_TX_TRANS_LEN, chunk);
            UkeWrite32(ctx, UKE_GENI_M_CMD0, UKE_UART_M_CMD_START_TX);
            KeMemoryBarrier();

            for (offset = 0; offset < chunk; offset += 4U) {
                ULONG rem = chunk - offset;
                ULONG n = (rem > 4U) ? 4U : rem;
                UkeWrite32(ctx, UKE_GENI_TX_FIFO0, UkeUartPackTxWord(Buffer + offset, n));
            }
            KeMemoryBarrier();

            ctx->TxActive = TRUE;
            ctx->TxPendingInFifo = chunk;
            ctx->TxBytesTotal += chunk;
        }
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    return chunk;
}

VOID UkeUartEvtPioTransmitEnableReady(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    BOOLEAN queueDpc = FALSE;

    WdfInterruptAcquireLock(ctx->Interrupt);
    if (!ctx->TxActive &&
        (ctx->SeBase == NULL || !ctx->InD0 || (UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) == 0U)) {
        ctx->TxReadyNotification = FALSE;
        ctx->TxReadyPending = TRUE;
        queueDpc = TRUE;
    } else {
        ctx->TxReadyNotification = TRUE;
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (queueDpc && ctx->NotifyDpc != NULL) {
        (void)WdfDpcEnqueue(ctx->NotifyDpc);
    }
}

BOOLEAN UkeUartEvtPioTransmitCancelReady(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    BOOLEAN cancelled;

    WdfInterruptAcquireLock(ctx->Interrupt);
    cancelled = (ctx->TxReadyNotification || ctx->TxReadyPending) ? TRUE : FALSE;
    ctx->TxReadyNotification = FALSE;
    ctx->TxReadyPending = FALSE;
    WdfInterruptReleaseLock(ctx->Interrupt);

    return cancelled;
}

VOID UkeUartEvtPioTransmitDrainFifo(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    BOOLEAN queueDpc = FALSE;

    WdfInterruptAcquireLock(ctx->Interrupt);
    if (!ctx->TxActive &&
        (ctx->SeBase == NULL || !ctx->InD0 || (UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) == 0U)) {
        ctx->TxDrainActive = FALSE;
        ctx->TxDrainPending = TRUE;
        queueDpc = TRUE;
    } else {
        ctx->TxDrainActive = TRUE;
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (queueDpc && ctx->NotifyDpc != NULL) {
        (void)WdfDpcEnqueue(ctx->NotifyDpc);
    }
}

BOOLEAN UkeUartEvtPioTransmitCancelDrainFifo(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    BOOLEAN cancelled;

    WdfInterruptAcquireLock(ctx->Interrupt);
    cancelled = (ctx->TxDrainActive || ctx->TxDrainPending) ? TRUE : FALSE;
    ctx->TxDrainActive = FALSE;
    ctx->TxDrainPending = FALSE;
    WdfInterruptReleaseLock(ctx->Interrupt);

    return cancelled;
}

VOID UkeUartEvtPioTransmitPurgeFifo(
    _In_ SERCX2PIOTRANSMIT PioTransmit,
    _In_ ULONG BytesAlreadyTransmittedToHardware
    )
{
    PUKE_UART_DEV_CTX ctx = UkeUartGetPioCtx(PioTransmit)->Dev;
    ULONG residualFifoWords = 0U;
    ULONG purged = 0U;
    BOOLEAN inD0 = FALSE;

    UNREFERENCED_PARAMETER(BytesAlreadyTransmittedToHardware);

    WdfInterruptAcquireLock(ctx->Interrupt);
    inD0 = (ctx->SeBase != NULL && ctx->InD0 && ctx->ClocksReady) ? TRUE : FALSE;
    if (inD0) {
        residualFifoWords = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS) & UKE_FIFO_WC_MASK;
    }
    WdfInterruptReleaseLock(ctx->Interrupt);

    if (inD0) {
        UkeUartStopCommand(ctx, UKE_GENI_M_CMD_CTRL, UKE_GENI_M_ACTIVE, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);
    }

    WdfInterruptAcquireLock(ctx->Interrupt);
    purged = residualFifoWords * 4U;
    if (purged > ctx->TxPendingInFifo) {
        purged = ctx->TxPendingInFifo;
    }
    ctx->TxActive = FALSE;
    ctx->TxPendingInFifo = 0U;
    ctx->TxDrainActive = FALSE;
    WdfInterruptReleaseLock(ctx->Interrupt);

    SerCx2PioTransmitPurgeFifoComplete(PioTransmit, purged);
}

NTSTATUS UkeUartEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDFDEVICE device;
    PUKE_UART_DEV_CTX ctx;
    SERCX2_CONFIG serCx2Cfg;
    SERCX2_PIO_RECEIVE_CONFIG rxCfg;
    SERCX2_PIO_TRANSMIT_CONFIG txCfg;
    WDF_OBJECT_ATTRIBUTES pioAttrs;
    WDF_INTERRUPT_CONFIG irqCfg;
    WDF_DPC_CONFIG dpcCfg;
    WDF_OBJECT_ATTRIBUTES dpcAttrs;
    WDF_WORKITEM_CONFIG wiCfg;
    WDF_OBJECT_ATTRIBUTES wiAttrs;

    UNREFERENCED_PARAMETER(Driver);

    status = SerCx2InitializeDeviceInit(DeviceInit);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = UkeUartEvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = UkeUartEvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry = UkeUartEvtD0Entry;
    pnpCallbacks.EvtDeviceD0Exit = UkeUartEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_UART_DEV_CTX);
    devAttrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeUartGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ExInitializeRundownProtection(&ctx->IoRundown);
    ExRundownCompleted(&ctx->IoRundown);
    ctx->LineCfg.BaudRate = UKE_UART_DEFAULT_BAUD;
    ctx->LineCfg.DataBits = 8U;
    ctx->LineCfg.StopBits = UKE_UART_STOP_1;
    ctx->LineCfg.Parity = UKE_UART_PARITY_NONE;
    ctx->LineCfg.CtsFlowControl = UKE_FALSE;
    ctx->LineCfg.Loopback = UKE_FALSE;
    ctx->HandFlow.ControlHandShake = SERIAL_DTR_CONTROL;
    ctx->HandFlow.FlowReplace = SERIAL_RTS_CONTROL;
    ctx->HandFlow.XonLimit = 1024;
    ctx->HandFlow.XoffLimit = 1024;
    ctx->SerialChars.XonChar = 0x11;
    ctx->SerialChars.XoffChar = 0x13;
    ctx->TxFifoWords = 16U;
    ctx->RxFifoWords = 16U;

    SERCX2_CONFIG_INIT(&serCx2Cfg, UkeUartEvtApplyConfig, UkeUartEvtControl, UkeUartEvtPurgeFifos);
    serCx2Cfg.EvtSerCx2FileOpen = UkeUartEvtFileOpen;
    serCx2Cfg.EvtSerCx2FileClose = UkeUartEvtFileClose;
    serCx2Cfg.EvtSerCx2SetWaitMask = UkeUartEvtSetWaitMask;
    status = SerCx2InitializeDevice(device, &serCx2Cfg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    SERCX2_PIO_RECEIVE_CONFIG_INIT(
        &rxCfg,
        UkeUartEvtPioReceiveReadBuffer,
        UkeUartEvtPioReceiveEnableReady,
        UkeUartEvtPioReceiveCancelReady
        );
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&pioAttrs, UKE_UART_PIO_CTX);
    status = SerCx2PioReceiveCreate(device, &rxCfg, &pioAttrs, &ctx->PioReceive);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    UkeUartGetPioCtx(ctx->PioReceive)->Dev = ctx;

    SERCX2_PIO_TRANSMIT_CONFIG_INIT(
        &txCfg,
        UkeUartEvtPioTransmitWriteBuffer,
        UkeUartEvtPioTransmitEnableReady,
        UkeUartEvtPioTransmitCancelReady
        );
    txCfg.EvtSerCx2PioTransmitDrainFifo = UkeUartEvtPioTransmitDrainFifo;
    txCfg.EvtSerCx2PioTransmitCancelDrainFifo = UkeUartEvtPioTransmitCancelDrainFifo;
    txCfg.EvtSerCx2PioTransmitPurgeFifo = UkeUartEvtPioTransmitPurgeFifo;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&pioAttrs, UKE_UART_PIO_CTX);
    status = SerCx2PioTransmitCreate(device, &txCfg, &pioAttrs, &ctx->PioTransmit);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    UkeUartGetPioCtx(ctx->PioTransmit)->Dev = ctx;

    WDF_INTERRUPT_CONFIG_INIT(&irqCfg, UkeUartEvtInterruptIsr, UkeUartEvtInterruptDpc);
    irqCfg.EvtInterruptDisable = UkeUartEvtInterruptDisable;
    status = WdfInterruptCreate(device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_DPC_CONFIG_INIT(&dpcCfg, UkeUartEvtNotifyDpc);
    WDF_OBJECT_ATTRIBUTES_INIT(&dpcAttrs);
    dpcAttrs.ParentObject = device;
    status = WdfDpcCreate(&dpcCfg, &dpcAttrs, &ctx->NotifyDpc);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, UkeUartEvtTelemetryWorkItem);
    WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
    wiAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->TelemetryWorkItem);
    if (!NT_SUCCESS(status)) {
        ctx->TelemetryWorkItem = NULL;
    }

    (void)WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_COMPORT, NULL);

    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;

    UkeUartInitTelemetryPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&cfg, UkeUartEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
