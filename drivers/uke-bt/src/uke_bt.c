// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <wdmguid.h>
#include <ntstrsafe.h>
#include <bthxddi.h>
#pragma warning(pop)

#include "uke_bt_proto.h"
#include "uke_qup_uart_hw.h"
#include "../../common/tier3_km/uke_km_arb_client.h"

/* {554B4502-4254-0000-0000-000000000004} */
static const GUID GUID_UKE_ARB_CLIENT_BT = {
    0x554B4502U, 0x4254U, 0x0000U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x04U }
};

#define UKE_BT_POOL_TAG          'tBkU'
#define UKE_BT_REG_MAX_CHARS     200U
#define UKE_BT_MAX_ACL_SIZE      1028U
#define UKE_BT_MAX_QUEUED_PKTS   256L

#define UKE_BT_GPIO_SW_CTRL      80U
#define UKE_BT_GPIO_BT_EN        156U

DEFINE_GUID(
    GUID_UKE_BT_CONTAINER_INTERNAL,
    0x00000000U, 0x0000U, 0x0000U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
);

typedef struct _UKE_BT_PKT_ENTRY {
    LIST_ENTRY ListEntry;
    UCHAR      PktType;
    ULONG      PayloadLen;
    UCHAR      Payload[1];
} UKE_BT_PKT_ENTRY, *PUKE_BT_PKT_ENTRY;

typedef struct _UKE_BT_PDO_CTX {
    WDFDEVICE ParentFdo;
} UKE_BT_PDO_CTX, *PUKE_BT_PDO_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_BT_PDO_CTX, UkeBtGetPdoCtx);

typedef struct _UKE_BT_CTX {
    WDFDEVICE         Device;
    WDFDEVICE         ChildPdo;
    WDFQUEUE          WriteQueue;
    WDFQUEUE          ReadEventQueue;
    WDFQUEUE          ReadDataQueue;
    WDFSPINLOCK       RxLock;
    WDFWAITLOCK       TxLock;
    WDFWORKITEM       RxWorkItem;
    WDFWORKITEM       TxWorkItem;
    WDFWORKITEM       DiagWorkItem;
    WDFTIMER          RxWatchdog;
    WDFTIMER          DiagTimer;
    PEX_TIMER         HrRxTimer;
    WDFINTERRUPT      RxInterrupt;
    WDFSPINLOCK       DiagLock;
    volatile LONG     RxIrqLive;
    volatile LONG     RxIrqMasked;
    volatile LONG     RxRearmAfterDpc;
    volatile LONG     RxPollFallback;
    volatile LONG     RxRecoveryPending;
    volatile LONG     RxWatchdogDue;
    volatile LONG     RxWrite;
    volatile LONG     RxRead;
    PVOID volatile    PendingWrite;
    UCHAR             RxRing[UKE_BT_RX_RING_SIZE];
    UKE_BT_RX_SNAPSHOT RxFaultSnapshot; /* Interrupt lock */
    UKE_BT_RX_SNAPSHOT LastRxSnapshot;  /* TxLock */
    UKE_BT_RX_WATCHDOG_STATE RxWatchdogState;
    BOOLEAN           RxFaultRecorded;
    ULONGLONG         RxRecoveryRetryAt;

    LIST_ENTRY        EventList;
    LIST_ENTRY        AclList;
    volatile LONG     EventListCount;
    volatile LONG     AclListCount;

    volatile LONG     DeviceReady;
    volatile LONG     RadioReady;
    volatile LONG     DiagDirty;
    volatile LONG     DiagPublishing;

    /* MMIO windows */
    volatile ULONG   *SeBase;
    PVOID             GccWrapPage;
    PVOID             GccRcgPage;
    PVOID             GccHaltPage;
    BOOLEAN           GccHaltDistinct;
    UKE_ARB_CLIENT_SESSION Arb;

    UKE_UART_HW_CONFIG        HwCfg;
    UKE_UART_WRAP_CLOCK_SPEC  WrapSpec;
    uke_u32                   TxFifoWords;
    uke_u32                   RxFifoWords;
    uke_u32                   ActiveCoreHz;
    uke_u32                   ActiveBaud;

    /* H4 RX reassembler + synchronous init capture */
    UKE_BT_H4_PARSER  H4Parser;
    BOOLEAN           SyncWaitActive;
    BOOLEAN           SyncGotEvt;
    UCHAR             SyncEvtBuf[UKE_BT_MAX_HCI_PKT_LEN];
    ULONG             SyncEvtLen;

    /* Telemetry */
    ULONG             InitStep;
    ULONG             LastError;
    ULONG             HwRev;
    ULONG             HwProto;
    ULONG             DfsCtrl;
    ULONG             SwCtrlBefore;
    ULONG             SwCtrlAfter;
    ULONG             SocProductId;
    ULONG             SocId;
    ULONG             SocRomVer;
    ULONG             SocPatchVer;
    ULONG             FwChunks;
    ULONG             NvmChunks;
    ULONG             VrmVoteMask;
    volatile LONG     TxBytesTotal;
    volatile LONG     RxBytesTotal;
    volatile LONG     CmdWriteCount;
    volatile LONG     AclWriteCount;
    volatile LONG     EvtCompleteCount;
    volatile LONG     AclCompleteCount;
    volatile LONG     RxDrops;
    volatile LONG     IoctlGetVerCount;
    volatile LONG     IoctlSetVerCount;
    volatile LONG     IoctlCapsCount;
    volatile LONG     IoctlReadCount;
    volatile LONG     IoctlWriteCount;
    volatile LONG     IoctlOtherCount;
    volatile LONG     IbsWakeAckSent;
    volatile LONG     IbsSleepIndRx;
    volatile LONG     IbsHostWakeSent;
    volatile LONG     IbsWakeTimeouts;
    volatile LONG     RxIrqCount;
    volatile LONG     RxIsrEntries;
    volatile LONG     RxIsrFalseCount;
    volatile LONG     RxWatchdogKicks;
    volatile LONG     RxFifoWrErrs;
    volatile LONG     RxSeqRecoveries;
    UKE_BT_IBS_STATE  Ibs;
    ULONG             LastIoctlCode;
    ULONG             LastIoctlStatus;
} UKE_BT_CTX, *PUKE_BT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_BT_CTX, UkeBtGetCtx);

static WCHAR g_UkeBtSvcPathBuf[UKE_BT_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeBtSvcPath = { 0, 0, NULL };

static VOID UkeBtInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    USHORT copyBytes;
    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    copyBytes = RegistryPath->Length;
    if ((ULONG)copyBytes > UKE_BT_REG_MAX_CHARS * sizeof(WCHAR)) {
        return;
    }
    RtlCopyMemory(g_UkeBtSvcPathBuf, RegistryPath->Buffer, copyBytes);
    g_UkeBtSvcPathBuf[copyBytes / sizeof(WCHAR)] = L'\0';
    g_UkeBtSvcPath.Buffer = g_UkeBtSvcPathBuf;
    g_UkeBtSvcPath.Length = copyBytes;
    g_UkeBtSvcPath.MaximumLength = (USHORT)sizeof(g_UkeBtSvcPathBuf);
}

static VOID UkeBtWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeBtSvcPath.Length == 0 || g_UkeBtSvcPath.Buffer == NULL) {
        return;
    }
    InitializeObjectAttributes(&oaSvc, &g_UkeBtSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(st)) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    st = ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(st)) {
        RtlInitUnicodeString(&uValName, ValueName);
        (void)ZwSetValueKey(paramsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeBtSleepMs(_In_ ULONG Millis)
{
    LARGE_INTEGER d;
    if (Millis == 0U) {
        return;
    }
    d.QuadPart = -((LONGLONG)Millis * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &d);
}

static __inline ULONG UkeSeRead32(_In_ PUKE_BT_CTX Ctx, _In_ uke_u32 Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((UCHAR *)Ctx->SeBase + Offset));
}

static __inline VOID UkeSeWrite32(_In_ PUKE_BT_CTX Ctx, _In_ uke_u32 Offset, _In_ ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((UCHAR *)Ctx->SeBase + Offset), Val);
}

static uke_bt_u32 UkeBtRxReadRegister(void *Context, uke_bt_u32 Register)
{
    return UkeSeRead32((PUKE_BT_CTX)Context, Register);
}

static void UkeBtRxWriteRegister(void *Context, uke_bt_u32 Register, uke_bt_u32 Value)
{
    UkeSeWrite32((PUKE_BT_CTX)Context, Register, Value);
}

static void UkeBtRxStall(void *Context)
{
    UNREFERENCED_PARAMETER(Context);
    KeStallExecutionProcessor(10U);
}

static const UKE_BT_RX_IO g_UkeBtRxIo = {
    UkeBtRxReadRegister, UkeBtRxWriteRegister, UkeBtRxStall
};

static BOOLEAN UkeBtReady(_In_ PUKE_BT_CTX Ctx)
{
    return Ctx->DeviceReady != 0 && Ctx->RadioReady != 0;
}

static __inline uke_u32 UkePageRd32(_In_ PVOID PageVa, _In_ uke_u32 Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((UCHAR *)PageVa + (Off & 0xFFFU)));
}

static __inline VOID UkePageWr32(_In_ PVOID PageVa, _In_ uke_u32 Off, _In_ uke_u32 Val)
{
    volatile ULONG *r = (volatile ULONG *)((UCHAR *)PageVa + (Off & 0xFFFU));
    WRITE_REGISTER_ULONG(r, Val);
    (void)READ_REGISTER_ULONG(r);
}

static __inline VOID UkePageSet32(_In_ PVOID PageVa, _In_ uke_u32 Off, _In_ uke_u32 Bits)
{
    volatile ULONG *r = (volatile ULONG *)((UCHAR *)PageVa + (Off & 0xFFFU));
    WRITE_REGISTER_ULONG(r, READ_REGISTER_ULONG(r) | Bits);
    (void)READ_REGISTER_ULONG(r);
}

static PVOID UkeMapPage(_In_ uke_u64 PhysAddr)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    return MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID UkeBtTlmmWritePin(_In_ ULONG Pin, _In_ ULONG CfgVal, _In_ BOOLEAN SetOutputVal, _In_ ULONG OutBit)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *va;

    pa.QuadPart = (LONGLONG)(UKE_TLMM_PHYS_BASE + ((uke_u64)Pin * UKE_TLMM_PIN_STRIDE));
    va = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) {
        return;
    }
    if (SetOutputVal) {
        ULONG io = READ_REGISTER_ULONG(&va[1]);
        if (OutBit != 0U) {
            io |= 0x2U;
        } else {
            io &= ~0x2U;
        }
        WRITE_REGISTER_ULONG(&va[1], io);
    }
    {
        ULONG oldCfg = READ_REGISTER_ULONG(&va[0]);
        ULONG newCfg = (oldCfg & ~UKE_TLMM_CFG_MASK) | (CfgVal & UKE_TLMM_CFG_MASK);
        /* Claim APPS TLMM ownership on EGPIO-capable pins (SM7675: present=BIT11, enable=BIT12) */
        if ((oldCfg & (1U << 11)) != 0U) {
            newCfg |= (1U << 12);
        }
        WRITE_REGISTER_ULONG(&va[0], newCfg);
        (void)READ_REGISTER_ULONG(&va[0]);
    }
    MmUnmapIoSpace((PVOID)va, 0x1000U);
}

static ULONG UkeBtTlmmReadPinReg(_In_ ULONG Pin, _In_ ULONG WordIdx)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *va;
    ULONG v = 0U;

    pa.QuadPart = (LONGLONG)(UKE_TLMM_PHYS_BASE + ((uke_u64)Pin * UKE_TLMM_PIN_STRIDE));
    va = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    if (va == NULL) {
        return 0U;
    }
    v = READ_REGISTER_ULONG(&va[WordIdx]);
    MmUnmapIoSpace((PVOID)va, 0x1000U);
    return v;
}

static ULONG UkeBtTlmmReadPinIn(_In_ ULONG Pin)
{
    return UkeBtTlmmReadPinReg(Pin, 1U) & 1U;
}

static VOID UkeBtVotePowerRails(_In_ PUKE_BT_CTX Ctx)
{
    static const struct {
        const char *Name;
        UINT32      Mv;
        UINT8       HasMode;
        UINT8       Mode;
        ULONG       Bit;
    } kRails[] = {
        { "ldob7", 1800U, 1U, 7U, (1U << 0) },
        { "smpb3",  984U, 0U, 0U, (1U << 1) },
        { "smpb1", 1856U, 0U, 0U, (1U << 2) },
        { "smpb2", 1256U, 1U, 7U, (1U << 3) },
        { "smpe3", 2200U, 0U, 0U, (1U << 4) }
    };
    ULONG i;

    Ctx->VrmVoteMask = 0U;
    if (!Ctx->Arb.Connected) {
        return;
    }

    for (i = 0U; i < ARRAYSIZE(kRails); ++i) {
        UKE_ARB_VRM_VOTE vote;
        RtlZeroMemory(&vote, sizeof(vote));
        vote.RailName  = kRails[i].Name;
        vote.VoltageMv = kRails[i].Mv;
        vote.HasMode   = kRails[i].HasMode;
        vote.Mode      = kRails[i].Mode;
        vote.Enable    = 1U;
        if (NT_SUCCESS(UkeArbVoteVrm(&Ctx->Arb, &vote))) {
            Ctx->VrmVoteMask |= kRails[i].Bit;
        }
    }
    UkeBtWriteParamDword(L"BtVrmVoteMask", Ctx->VrmVoteMask);
    UkeBtSleepMs(10U);
}

static VOID UkeBtEnsureGpll0(_In_ PUKE_BT_CTX Ctx, _In_ uke_u32 CfgRcgr)
{
    uke_u32 srcSel = (CfgRcgr >> 8U) & 0x7U;
    if (srcSel == 1U || srcSel == 6U) {
        if (NT_SUCCESS(UkeArbClkVoteByGccOffset(&Ctx->Arb, UKE_GCC_APCS_PLL_ENA_VOTE, UKE_GCC_GPLL0_VOTE_BIT, TRUE))) {
            KeStallExecutionProcessor(50U);
        }
    }
}

static NTSTATUS UkeBtSetUartBaud(_In_ PUKE_BT_CTX Ctx, _In_ uke_u32 BaudRate, _In_ BOOLEAN FlowCtrl)
{
    UKE_UART_CLOCK_PLAN plan;
    UKE_UART_LINE_CONFIG lineCfg;
    UKE_UART_REG_FRAME regs;
    uke_u32 rcgrOff = Ctx->HwCfg.SeCmdRcgrOffset;
    uke_u32 dfsCtrl;
    uke_u32 serClkCfg = 0U;
    uke_u32 coreHz = 0U;
    uke_u32 dfsSlot = 0U;
    uke_u32 poll;

    if (!UkeUartPlanBaudClock(BaudRate, &plan)) {
        return STATUS_INVALID_PARAMETER;
    }

    dfsCtrl = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_DFS_CTRL_OFFSET);
    Ctx->DfsCtrl = dfsCtrl;

    if ((dfsCtrl & UKE_RCG2_DFS_EN) == 0U) {
        uke_u32 curCfg, targetCfg, cmdVal = 0U;
        UkeBtEnsureGpll0(Ctx, plan.CfgRcgr);
        curCfg = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_CFG_OFFSET);
        targetCfg = (curCfg & ~UKE_RCG2_CFG_UPDATE_MASK) |
                    (plan.CfgRcgr & (UKE_RCG2_CFG_UPDATE_MASK & ~UKE_RCG2_CFG_HW_CLK_CTRL)) |
                    UKE_RCG2_CFG_HW_CLK_CTRL;
        UkePageWr32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_CFG_OFFSET, targetCfg);
        UkePageWr32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_M_OFFSET, plan.MVal);
        UkePageWr32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_N_OFFSET, plan.NVal);
        UkePageWr32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_D_OFFSET, plan.DVal);
        UkePageSet32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_CMD_OFFSET, UKE_RCG2_CMD_UPDATE);
        for (poll = 0U; poll < 500U; ++poll) {
            cmdVal = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_CMD_OFFSET);
            if ((cmdVal & UKE_RCG2_CMD_UPDATE) == 0U) {
                break;
            }
            KeStallExecutionProcessor(10U);
        }
        coreHz = UkeUartEstimateFreqFromRcg(
            UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_CFG_OFFSET),
            UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_M_OFFSET),
            UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_N_OFFSET));
        if (coreHz == 0U) {
            coreHz = plan.RcgFreqHz;
        }
        (void)UkeUartComputeDivForSourceClock(coreHz, BaudRate, &serClkCfg);
    } else {
        uke_u32 cfg[UKE_RCG2_DFS_SLOTS], m[UKE_RCG2_DFS_SLOTS], n[UKE_RCG2_DFS_SLOTS];
        UKE_UART_DFS_SLOT_SELECT sel;
        uke_u32 s;
        for (s = 0U; s < UKE_RCG2_DFS_SLOTS; ++s) {
            cfg[s] = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_CFG_BASE + s * 4U);
            m[s]   = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_M_BASE + s * 4U);
            n[s]   = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_N_BASE + s * 4U);
        }
        if (!UkeUartSelectDfsSlot(cfg, m, n, BaudRate, &sel)) {
            return STATUS_NOT_SUPPORTED;
        }
        dfsSlot = sel.Slot;
        coreHz = sel.CoreHz;
        serClkCfg = sel.SerClkCfg;
        UkeBtEnsureGpll0(Ctx, cfg[dfsSlot]);
    }

    lineCfg.BaudRate       = BaudRate;
    lineCfg.DataBits       = 8U;
    lineCfg.StopBits       = UKE_UART_STOP_1;
    lineCfg.Parity         = UKE_UART_PARITY_NONE;
    lineCfg.CtsFlowControl = FlowCtrl ? UKE_TRUE : UKE_FALSE;
    lineCfg.Loopback       = UKE_FALSE;
    if (!UkeUartBuildLineRegs(&lineCfg, &regs)) {
        return STATUS_INVALID_PARAMETER;
    }

    UkeSeWrite32(Ctx, UKE_GENI_CLK_SEL, dfsSlot & UKE_GENI_CLK_SEL_MASK);
    UkeSeWrite32(Ctx, UKE_GENI_SER_M_CLK_CFG, serClkCfg);
    UkeSeWrite32(Ctx, UKE_GENI_SER_S_CLK_CFG, serClkCfg);
    UkeSeWrite32(Ctx, UKE_UART_TX_TRANS_CFG, regs.TxTransCfg);
    UkeSeWrite32(Ctx, UKE_UART_RX_TRANS_CFG, regs.RxTransCfg);
    UkeSeWrite32(Ctx, UKE_UART_TX_PARITY_CFG, regs.TxParityCfg);
    UkeSeWrite32(Ctx, UKE_UART_RX_PARITY_CFG, regs.RxParityCfg);
    UkeSeWrite32(Ctx, UKE_UART_TX_WORD_LEN, regs.TxWordLen);
    UkeSeWrite32(Ctx, UKE_UART_RX_WORD_LEN, regs.RxWordLen);
    UkeSeWrite32(Ctx, UKE_UART_TX_STOP_BIT_LEN, regs.TxStopBitLen);
    UkeSeWrite32(Ctx, UKE_UART_LOOPBACK_CFG, regs.LoopbackCfg);
    UkeSeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG0, regs.TxPackingCfg0);
    UkeSeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG1, regs.TxPackingCfg1);
    UkeSeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG0, regs.RxPackingCfg0);
    UkeSeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG1, regs.RxPackingCfg1);

    Ctx->ActiveCoreHz = coreHz;
    Ctx->ActiveBaud   = BaudRate;
    return STATUS_SUCCESS;
}

static uke_u32 UkeBtChooseBestOperBaud(_In_ PUKE_BT_CTX Ctx)
{
    static const uke_u32 kCandidates[] = { 3000000U, 3200000U, 2000000U, 1000000U, 921600U, 115200U };
    uke_u32 rcgrOff = Ctx->HwCfg.SeCmdRcgrOffset;
    uke_u32 dfsCtrl = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_DFS_CTRL_OFFSET);
    uke_u32 i;

    if ((dfsCtrl & UKE_RCG2_DFS_EN) == 0U) {
        return 3000000U;
    }

    {
        uke_u32 cfg[UKE_RCG2_DFS_SLOTS], m[UKE_RCG2_DFS_SLOTS], n[UKE_RCG2_DFS_SLOTS];
        uke_u32 s;
        for (s = 0U; s < UKE_RCG2_DFS_SLOTS; ++s) {
            cfg[s] = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_CFG_BASE + s * 4U);
            m[s]   = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_M_BASE + s * 4U);
            n[s]   = UkePageRd32(Ctx->GccRcgPage, rcgrOff + UKE_RCG2_PERF_DFS_N_BASE + s * 4U);
        }
        for (i = 0U; i < ARRAYSIZE(kCandidates); ++i) {
            UKE_UART_DFS_SLOT_SELECT sel;
            if (UkeUartSelectDfsSlot(cfg, m, n, kCandidates[i], &sel)) {
                uke_u32 diff = (sel.ActualBaud >= kCandidates[i])
                    ? (sel.ActualBaud - kCandidates[i])
                    : (kCandidates[i] - sel.ActualBaud);
                /* Require < 1.5% baud error */
                if ((uke_u64)diff * 1000ULL < (uke_u64)kCandidates[i] * 15ULL) {
                    return kCandidates[i];
                }
            }
        }
    }
    return 115200U;
}

static VOID UkeBtUartStopCmds(_In_ PUKE_BT_CTX Ctx)
{
    ULONG i;
    UkeSeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeSeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeSeWrite32(Ctx, UKE_SE_IRQ_EN, 0U);
    UkeSeWrite32(Ctx, UKE_SE_GSI_EVENT_EN, 0U);

    if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
        UkeSeWrite32(Ctx, UKE_GENI_M_CMD_CTRL, UKE_CMD_CTRL_CANCEL);
        for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U; ++i) {
            KeStallExecutionProcessor(10U);
        }
        if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
            UkeSeWrite32(Ctx, UKE_GENI_M_CMD_CTRL, UKE_CMD_CTRL_ABORT);
            for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U; ++i) {
                KeStallExecutionProcessor(10U);
            }
        }
    }

    if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) {
        UkeSeWrite32(Ctx, UKE_GENI_S_CMD_CTRL, UKE_CMD_CTRL_CANCEL);
        for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U; ++i) {
            KeStallExecutionProcessor(10U);
        }
        if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U) {
            UkeSeWrite32(Ctx, UKE_GENI_S_CMD_CTRL, UKE_CMD_CTRL_ABORT);
            for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_S_ACTIVE) != 0U; ++i) {
                KeStallExecutionProcessor(10U);
            }
        }
    }

    UkeSeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeSeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
}

static NTSTATUS UkeBtUartInitHw(_In_ PUKE_BT_CTX Ctx)
{
    ULONG i;
    BOOLEAN ready = FALSE;
    NTSTATUS st;

    /* 1. Vote WRAP1 + SE2 GCC clocks via uke-soc-arb */
    st = UkeArbClkVoteByGccOffset(&Ctx->Arb, Ctx->HwCfg.WrapVoteRegOffset, Ctx->HwCfg.WrapVoteMask, TRUE);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    for (i = 0U; i < 200U; ++i) {
        uke_u32 seCbcr   = UkePageRd32(Ctx->GccHaltPage, Ctx->HwCfg.SeBranchHaltOffset);
        uke_u32 coreCbcr = UkePageRd32(Ctx->GccWrapPage, Ctx->WrapSpec.CoreCbcrOffset);
        uke_u32 c2xCbcr  = UkePageRd32(Ctx->GccWrapPage, Ctx->WrapSpec.Core2xCbcrOffset);
        uke_u32 mahb     = UkePageRd32(Ctx->GccWrapPage, Ctx->WrapSpec.MAhbCbcrOffset);
        uke_u32 sahb     = UkePageRd32(Ctx->GccWrapPage, Ctx->WrapSpec.SAhbCbcrOffset);
        if (UkeUartIsBranchClockReady(seCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(coreCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(c2xCbcr, UKE_FALSE) &&
            UkeUartIsBranchClockReady(mahb, UKE_TRUE) &&
            UkeUartIsBranchClockReady(sahb, UKE_TRUE)) {
            ready = TRUE;
            break;
        }
        KeStallExecutionProcessor(50U);
    }
    if (!ready) {
        return STATUS_IO_TIMEOUT;
    }

    /* 2. Configure TLMM GPIO 40..43 for QUP1 SE2 4-wire UART (CTS/RTS/TX/RX) per DTS qupv3_se10_* */
    UkeBtTlmmWritePin(40U, (0U << 6) | (1U << 2) | 0U, FALSE, 0U); /* CTS: func 1, bias-disable */
    UkeBtTlmmWritePin(41U, (0U << 6) | (1U << 2) | 1U, FALSE, 0U); /* RTS: func 1, pull-down */
    UkeBtTlmmWritePin(42U, (0U << 6) | (1U << 2) | 3U, FALSE, 0U); /* TX:  func 1, pull-up */
    UkeBtTlmmWritePin(43U, (0U << 6) | (1U << 2) | 0U, FALSE, 0U); /* RX:  func 1, bias-disable */

    /* 3. Inspect GENI SE hardware & reset into FIFO UART mode */
    Ctx->HwRev = UkeSeRead32(Ctx, UKE_GENI_FW_REVISION_RO);
    Ctx->HwProto = (Ctx->HwRev >> 8U) & 0xFFU;
    UkeBtWriteParamDword(L"BtUartHwRev", Ctx->HwRev);
    UkeBtWriteParamDword(L"BtUartHwProto", Ctx->HwProto);

    {
        ULONG p0 = UkeSeRead32(Ctx, UKE_SE_HW_PARAM_0);
        ULONG p1 = UkeSeRead32(Ctx, UKE_SE_HW_PARAM_1);
        Ctx->TxFifoWords = (p0 >> 16U) & UKE_SE_HW_PARAM_FIFO_DEPTH_MASK;
        Ctx->RxFifoWords = (p1 >> 16U) & UKE_SE_HW_PARAM_FIFO_DEPTH_MASK;
        if (Ctx->TxFifoWords == 0U) Ctx->TxFifoWords = 16U;
        if (Ctx->RxFifoWords == 0U) Ctx->RxFifoWords = 16U;
    }

    UkeBtUartStopCmds(Ctx);
    UkeSeWrite32(Ctx, UKE_GENI_FORCE_DEFAULT_REG, 1U);
    UkeBtWriteParamDword(L"BtIoMacroOrig", UkeSeRead32(Ctx, UKE_UART_IO_MACRO_CTRL));
    UkeSeWrite32(Ctx, UKE_GENI_CGC_CTRL, UKE_GENI_CGC_CTRL_DEFAULT);
    UkeSeWrite32(Ctx, UKE_GENI_OUTPUT_CTRL, UKE_GENI_OUTPUT_CTRL_DEFAULT);
    UkeSeWrite32(Ctx, UKE_SE_DMA_GENERAL_CFG, UKE_SE_DMA_GENERAL_CFG_DEFAULT);
    UkeSeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, 0U);
    UkeSeWrite32(Ctx, UKE_GENI_BYTE_GRANULARITY, 0U);
    /* Do NOT overwrite UKE_UART_IO_MACRO_CTRL unless DTS specifies rx-tx-swap or cts-rts-swap! */
    UkeSeWrite32(Ctx, UKE_UART_RX_STALE_CNT, UKE_UART_RX_STALE_DEFAULT);
    UkeSeWrite32(Ctx, UKE_GENI_TX_WATERMARK, UKE_UART_TX_WM_WORDS);
    UkeSeWrite32(Ctx, UKE_GENI_RX_WATERMARK, UkeUartComputeRxWatermark(Ctx->RxFifoWords, UKE_FALSE));
    UkeSeWrite32(Ctx, UKE_GENI_RX_RFR_WATERMARK, UkeUartComputeRfrWatermark(Ctx->RxFifoWords));

    st = UkeBtSetUartBaud(Ctx, 115200U, TRUE);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    UkeBtWriteParamDword(L"BtDfsCtrl", Ctx->DfsCtrl);
    UkeBtWriteParamDword(L"BtActiveCoreHz", Ctx->ActiveCoreHz);
    UkeBtWriteParamDword(L"BtSerClkCfg", UkeSeRead32(Ctx, UKE_GENI_SER_M_CLK_CFG));

    /* Assert RFR (auto flow control ready) & start continuous RX (UART_START_READ = 1 << 27) */
    UkeSeWrite32(Ctx, UKE_UART_MANUAL_RFR, UKE_UART_RFR_ASSERT);
    UkeSeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeSeWrite32(Ctx, UKE_GENI_S_CMD0, UKE_BT_S_CMD_START_READ);
    return STATUS_SUCCESS;
}

static VOID UkeBtAbortTxCmd(_In_ PUKE_BT_CTX Ctx)
{
    ULONG i;
    if (Ctx->SeBase == NULL) {
        return;
    }
    if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
        UkeSeWrite32(Ctx, UKE_GENI_M_CMD_CTRL, UKE_CMD_CTRL_CANCEL);
        for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U; ++i) {
            KeStallExecutionProcessor(10U);
        }
        if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
            UkeSeWrite32(Ctx, UKE_GENI_M_CMD_CTRL, UKE_CMD_CTRL_ABORT);
            for (i = 0U; i < 200U && (UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U; ++i) {
                KeStallExecutionProcessor(10U);
            }
        }
    }
    UkeSeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
}

static NTSTATUS UkeBtUartWriteSync(_In_ PUKE_BT_CTX Ctx, _In_reads_(Len) const uke_bt_u8 *Buf, _In_ ULONG Len)
{
    ULONG sent = 0U;
    ULONGLONG deadline;
    ULONG spins = 0U;

    if (Ctx->SeBase == NULL || Buf == NULL || Len == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Wait for any prior TX command to finish; abort if wedged */
    deadline = KeQueryInterruptTime() + 2000000ULL; /* 200 ms */
    while ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
        if (KeQueryInterruptTime() >= deadline) {
            UkeBtAbortTxCmd(Ctx);
            if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) != 0U) {
                return STATUS_IO_TIMEOUT;
            }
            break;
        }
        if (spins < 200U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
            KeStallExecutionProcessor(10U);
            spins++;
        } else {
            UkeBtSleepMs(1U);
        }
    }

    UkeSeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeSeWrite32(Ctx, UKE_UART_TX_TRANS_LEN, Len);
    UkeSeWrite32(Ctx, UKE_GENI_M_CMD0, UKE_UART_M_CMD_START_TX);

    deadline = KeQueryInterruptTime() + 5000000ULL; /* 500 ms */
    spins = 0U;
    while (sent < Len) {
        ULONG fifoWords = UkeSeRead32(Ctx, UKE_GENI_TX_FIFO_STATUS) & UKE_FIFO_WC_MASK;
        if (fifoWords < Ctx->TxFifoWords) {
            ULONG avail = Ctx->TxFifoWords - fifoWords;
            while (avail > 0U && sent < Len) {
                ULONG chunk = (Len - sent > 4U) ? 4U : (Len - sent);
                ULONG word = UkeUartPackTxWord(Buf + sent, chunk);
                UkeSeWrite32(Ctx, UKE_GENI_TX_FIFO0, word);
                sent += chunk;
                avail--;
            }
            spins = 0U;
        } else {
            if (KeQueryInterruptTime() >= deadline) {
                UkeBtAbortTxCmd(Ctx);
                return STATUS_IO_TIMEOUT;
            }
            if (spins < 200U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
                KeStallExecutionProcessor(10U);
                spins++;
            } else {
                UkeBtSleepMs(1U);
            }
        }
    }

    spins = 0U;
    while ((UkeSeRead32(Ctx, UKE_GENI_M_IRQ_STATUS) & UKE_M_IRQ_CMD_DONE) == 0U) {
        if ((UkeSeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_M_ACTIVE) == 0U) {
            break;
        }
        if (KeQueryInterruptTime() >= deadline) {
            UkeBtAbortTxCmd(Ctx);
            return STATUS_IO_TIMEOUT;
        }
        if (spins < 200U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
            KeStallExecutionProcessor(10U);
            spins++;
        } else {
            UkeBtSleepMs(1U);
        }
    }
    UkeSeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    InterlockedAdd(&Ctx->TxBytesTotal, (LONG)Len);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtSendIbsByteIgnoreCts(_In_ PUKE_BT_CTX Ctx, _In_ uke_bt_u8 ByteVal)
{
    ULONG origTxCfg;
    NTSTATUS st;

    if (Ctx->SeBase == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    origTxCfg = UkeSeRead32(Ctx, UKE_UART_TX_TRANS_CFG);
    UkeSeWrite32(Ctx, UKE_UART_TX_TRANS_CFG, origTxCfg | UKE_UART_TX_CTS_MASK);
    st = UkeBtUartWriteSync(Ctx, &ByteVal, 1U);
    UkeSeWrite32(Ctx, UKE_UART_TX_TRANS_CFG, origTxCfg);
    return st;
}

static VOID UkeBtEnqueueRxPacket(
    _In_ PUKE_BT_CTX Ctx,
    _In_ UCHAR PktType,
    _In_reads_bytes_(PayloadLen) const UCHAR *Payload,
    _In_ ULONG PayloadLen
);

static VOID UkeBtDispatchPendingReads(_In_ PUKE_BT_CTX Ctx);

static VOID UkeBtMarkDiagDirty(_In_ PUKE_BT_CTX Ctx)
{
    WdfSpinLockAcquire(Ctx->DiagLock);
    if (Ctx->DeviceReady != 0 && InterlockedExchange(&Ctx->DiagDirty, 1) == 0) {
        (void)WdfTimerStart(Ctx->DiagTimer, WDF_REL_TIMEOUT_IN_MS(1000U));
    }
    WdfSpinLockRelease(Ctx->DiagLock);
}

static VOID UkeBtReadRxSnapshot(_In_ PUKE_BT_CTX Ctx, _Out_ UKE_BT_RX_SNAPSHOT *Snapshot)
{
    Snapshot->GeniStatus = UkeSeRead32(Ctx, UKE_GENI_STATUS);
    Snapshot->SIrqStatus = UkeSeRead32(Ctx, UKE_GENI_S_IRQ_STATUS);
    Snapshot->SIrqEn = UkeSeRead32(Ctx, UKE_GENI_S_IRQ_EN);
    Snapshot->FifoStatus = UkeSeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
    Snapshot->GeniIos = UkeSeRead32(Ctx, UKE_GENI_IOS);
    Snapshot->SeIrqEn = UkeSeRead32(Ctx, UKE_SE_IRQ_EN);
    Snapshot->MIrqStatus = UkeSeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
    Snapshot->MIrqEn = UkeSeRead32(Ctx, UKE_GENI_M_IRQ_EN);
}

static BOOLEAN UkeBtParkRxOnFault(_In_ PUKE_BT_CTX Ctx, ULONG Sources)
{
    if (!UkeBtRxNeedsRecovery(UkeSeRead32(Ctx, UKE_GENI_STATUS), Sources)) {
        return FALSE;
    }
    UkeBtReadRxSnapshot(Ctx, &Ctx->RxFaultSnapshot);
    Ctx->RxFaultSnapshot.SIrqStatus |= Sources;
    UkeBtRxMaskIrq(&g_UkeBtRxIo, Ctx);
    UkeSeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, Ctx->RxFaultSnapshot.SIrqStatus & UKE_BT_RX_FAULT_MASK);
    if ((Ctx->RxFaultSnapshot.SIrqStatus & UKE_BT_S_IRQ_FIFO_WR_ERR) != 0U) {
        InterlockedIncrement(&Ctx->RxFifoWrErrs);
    }
    InterlockedIncrement(&Ctx->RxDrops);
    InterlockedExchange(&Ctx->RxIrqMasked, 1);
    InterlockedExchange(&Ctx->RxRecoveryPending, 1);
    return TRUE;
}

/* All runtime staging and transitions of S_IRQ_EN use the interrupt lock. */
static VOID UkeBtStageRx(_In_ PUKE_BT_CTX Ctx, ULONG Sources)
{
    if (UkeBtParkRxOnFault(Ctx, Sources)) {
        return;
    }

    uke_bt_u32 read = (uke_bt_u32)InterlockedCompareExchange(&Ctx->RxRead, 0, 0);
    uke_bt_u32 write = (uke_bt_u32)Ctx->RxWrite;
    int masked = UkeBtRxStageFifo(&g_UkeBtRxIo, Ctx, Sources, Ctx->RxRing, read, &write,
                                  Ctx->RxPollFallback == 0 && Ctx->RxRearmAfterDpc == 0);
    /* Quarantine this batch if an error latched, or leave a new data IRQ for the worker. */
    ULONG status = UkeSeRead32(Ctx, UKE_GENI_S_IRQ_STATUS);
    if (!UkeBtParkRxOnFault(Ctx, status)) {
        if (!masked && (status & UKE_BT_RX_IRQ_MASK) != 0U) {
            UkeBtRxMaskIrq(&g_UkeBtRxIo, Ctx);
            masked = 1;
        }
        InterlockedExchange(&Ctx->RxWrite, (LONG)write);
        InterlockedExchange(&Ctx->RxIrqMasked, masked);
    }
}

static BOOLEAN UkeBtEvtRxIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageId)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfInterruptGetDevice(Interrupt));
    ULONG source;
    UNREFERENCED_PARAMETER(MessageId);

    InterlockedIncrement(&ctx->RxIsrEntries);
    if (ctx->RxIrqLive == 0 || ctx->RxRecoveryPending != 0 || ctx->RxPollFallback != 0) {
        InterlockedIncrement(&ctx->RxIsrFalseCount);
        return FALSE;
    }
    source = UkeSeRead32(ctx, UKE_GENI_S_IRQ_STATUS) & UkeSeRead32(ctx, UKE_GENI_S_IRQ_EN);
    if ((source & UKE_BT_RX_IRQ_MASK) == 0U) {
        InterlockedIncrement(&ctx->RxIsrFalseCount);
        return FALSE;
    }
    InterlockedIncrement(&ctx->RxIrqCount);
    UkeBtStageRx(ctx, source);
    if (ctx->RxIrqMasked != 0) {
        /* TX and watchdog continuations must leave the line masked until the DPC. */
        InterlockedExchange(&ctx->RxRearmAfterDpc, 1);
    }
    (void)WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static VOID UkeBtEvtRxDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT Device)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(Device);
    InterlockedExchange(&ctx->RxRearmAfterDpc, 0);
    if (ctx->DeviceReady != 0) {
        WdfWorkItemEnqueue(ctx->RxWorkItem);
    }
}

static NTSTATUS UkeBtEvtRxEnable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE Device)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(Interrupt);
    if (ctx->RadioReady != 0) {
        ULONG source = UkeSeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
        InterlockedExchange(&ctx->RxIrqLive, 1);
        UkeBtStageRx(ctx, source);
        /* TX is polled and the DMA routes are unused. */
        UkeSeWrite32(ctx, UKE_SE_IRQ_EN, ctx->RxPollFallback == 0 ? UKE_SE_IRQ_EN_S_ONLY : 0U);
        (void)UkeSeRead32(ctx, UKE_SE_IRQ_EN);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtEvtRxDisable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE Device)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(Interrupt);
    InterlockedExchange(&ctx->RxIrqLive, 0);
    if (ctx->SeBase != NULL) {
        UkeBtRxMaskIrq(&g_UkeBtRxIo, ctx);
        UkeSeWrite32(ctx, UKE_SE_IRQ_EN, 0U);
    }
    return STATUS_SUCCESS;
}

typedef struct _UKE_BT_RX_CONTINUATION {
    PUKE_BT_CTX Ctx;
    BOOLEAN Watchdog;
    BOOLEAN DiagChanged;
    BOOLEAN StartPoll;
} UKE_BT_RX_CONTINUATION;

/* Called by the PASSIVE workers with TxLock held, while the interrupt is live. */
static BOOLEAN UkeBtContinueRx(_In_ WDFINTERRUPT Interrupt, _In_ WDFCONTEXT Context)
{
    UKE_BT_RX_CONTINUATION *continuation = (UKE_BT_RX_CONTINUATION *)Context;
    PUKE_BT_CTX ctx = continuation->Ctx;
    UKE_BT_RX_SNAPSHOT snapshot;
    UNREFERENCED_PARAMETER(Interrupt);

    if (ctx->RxIrqLive == 0) {
        return FALSE;
    }
    BOOLEAN armIrq = ctx->RxPollFallback == 0 && ctx->RxRearmAfterDpc == 0;
    UkeBtReadRxSnapshot(ctx, &snapshot);
    if (continuation->Watchdog) {
        uke_bt_u32 isrEntries = (uke_bt_u32)ctx->RxIsrEntries;
        if (isrEntries != ctx->RxWatchdogState.LastIsrEntries) {
            continuation->DiagChanged = TRUE;
        }
        if (ctx->RxPollFallback == 0 && !ctx->RxFaultRecorded &&
            RtlCompareMemory(&ctx->LastRxSnapshot, &snapshot, sizeof(snapshot)) != sizeof(snapshot)) {
            ctx->LastRxSnapshot = snapshot;
            continuation->DiagChanged = TRUE;
        }
        if (ctx->RxPollFallback == 0 && UkeBtRxNeedsService(&snapshot, ctx->RxIrqMasked != 0, armIrq)) {
            InterlockedIncrement(&ctx->RxWatchdogKicks);
            continuation->DiagChanged = TRUE;
        }
        if (!armIrq) {
            ctx->RxWatchdogState.LastIsrEntries = isrEntries;
            ctx->RxWatchdogState.SawPending = FALSE;
        } else if (UkeBtRxWatchdogMissedIrq(&ctx->RxWatchdogState, &snapshot, isrEntries)) {
            ctx->LastRxSnapshot = snapshot;
            ctx->RxFaultRecorded = TRUE;
            InterlockedExchange(&ctx->RxPollFallback, 1);
            UkeBtRxMaskIrq(&g_UkeBtRxIo, ctx);
            armIrq = FALSE;
            continuation->StartPoll = TRUE;
            continuation->DiagChanged = TRUE;
        }
    }
    if (ctx->RxRecoveryPending == 0 && UkeBtRxNeedsService(&snapshot, ctx->RxIrqMasked != 0, armIrq)) {
        UkeBtStageRx(ctx, snapshot.SIrqStatus);
    }
    if (ctx->RxPollFallback == 0 && (snapshot.SeIrqEn & UKE_SE_IRQ_EN_S_ONLY) == 0U) {
        ctx->LastRxSnapshot = snapshot;
        ctx->RxFaultRecorded = TRUE;
        continuation->DiagChanged = TRUE;
        UkeSeWrite32(ctx, UKE_SE_IRQ_EN, UKE_SE_IRQ_EN_S_ONLY);
        (void)UkeSeRead32(ctx, UKE_SE_IRQ_EN);
    }
    if (ctx->RxRecoveryPending != 0 && ctx->RxPollFallback == 0) {
        if (!ctx->RxFaultRecorded ||
            RtlCompareMemory(&ctx->LastRxSnapshot, &ctx->RxFaultSnapshot, sizeof(snapshot)) != sizeof(snapshot)) {
            continuation->DiagChanged = TRUE;
        }
        ctx->LastRxSnapshot = ctx->RxFaultSnapshot;
        ctx->RxFaultRecorded = TRUE;
    }
    continuation->Watchdog = FALSE;
    return TRUE;
}

static BOOLEAN UkeBtFinishRxRecovery(_In_ WDFINTERRUPT Interrupt, _In_ WDFCONTEXT Context)
{
    PUKE_BT_CTX ctx = (PUKE_BT_CTX)Context;
    UNREFERENCED_PARAMETER(Interrupt);
    InterlockedExchange(&ctx->RxRecoveryPending, 0);
    UkeBtStageRx(ctx, UkeSeRead32(ctx, UKE_GENI_S_IRQ_STATUS));
    return TRUE;
}

static void UkeBtOnH4Packet(void *Context, uke_bt_u8 PktType, const uke_bt_u8 *Payload, uke_bt_u32 PayloadLen)
{
    PUKE_BT_CTX ctx = (PUKE_BT_CTX)Context;

    /* Allow synchronous boot exchanges. During D0 teardown, stop posting replies and packets. */
    if (!ctx->SyncWaitActive && !UkeBtReady(ctx)) {
        return;
    }

    /* Qualcomm HCI_IBS single-byte sleep/wake control handshake */
    UkeBtIbsReceive(&ctx->Ibs, PktType);
    if (PktType == UKE_BT_IBS_WAKE_IND) {
        (void)UkeBtSendIbsByteIgnoreCts(ctx, UKE_BT_IBS_WAKE_ACK);
        InterlockedIncrement(&ctx->IbsWakeAckSent);
        UkeBtMarkDiagDirty(ctx);
        return;
    }
    if (PktType == UKE_BT_IBS_SLEEP_IND) {
        InterlockedIncrement(&ctx->IbsSleepIndRx);
        UkeBtMarkDiagDirty(ctx);
        return;
    }
    if (PktType == UKE_BT_IBS_WAKE_ACK) {
        UkeBtMarkDiagDirty(ctx);
        return;
    }

    if (ctx->SyncWaitActive) {
        if (PktType == UKE_BT_H4_EVT && !ctx->SyncGotEvt && PayloadLen <= sizeof(ctx->SyncEvtBuf)) {
            RtlCopyMemory(ctx->SyncEvtBuf, Payload, PayloadLen);
            ctx->SyncEvtLen = PayloadLen;
            ctx->SyncGotEvt = TRUE;
        }
        return;
    }

    /* Enqueue ONLY here -- NEVER complete WDFREQUEST while TxLock is held! */
    if (PktType == UKE_BT_H4_EVT || PktType == UKE_BT_H4_ACL) {
        UkeBtEnqueueRxPacket(ctx, PktType, Payload, PayloadLen);
    }
}

static int UkeBtIrqRxPending(_In_ PUKE_BT_CTX Ctx)
{
    return UkeBtRxWorkPending((ULONG)Ctx->RxRead, (ULONG)Ctx->RxWrite,
                              Ctx->RxIrqMasked != 0, Ctx->RxIrqLive != 0);
}

static VOID UkeBtRecoverRx(_In_ PUKE_BT_CTX Ctx)
{
    uke_bt_u32 sources;
    /* RxRecoveryPending keeps the ISR parked while the worker owns S_CMD. */
    if (!UkeBtRxStopAndFlush(&g_UkeBtRxIo, Ctx, &sources)) {
        return;
    }
    if ((sources & UKE_BT_S_IRQ_FIFO_WR_ERR) != 0U) {
        InterlockedIncrement(&Ctx->RxFifoWrErrs);
    }
    InterlockedExchange(&Ctx->RxRead, Ctx->RxWrite);
    UkeBtH4ParserResetFrame(&Ctx->H4Parser);
    if (Ctx->H4Parser.IbsIgnored != 0U && Ctx->Ibs.HostTx == UkeBtIbsHostAwake) {
        /* RX data loss can hide a SLEEP_IND on a link that uses IBS. */
        Ctx->Ibs.HostTx = UkeBtIbsHostAsleep;
    }
    if (UkeBtReady(Ctx) && UkeBtRxStartSequencer(&g_UkeBtRxIo, Ctx) && UkeBtReady(Ctx)) {
        (void)WdfInterruptSynchronize(Ctx->RxInterrupt, UkeBtFinishRxRecovery, Ctx);
        if (Ctx->RxRecoveryPending == 0) {
            InterlockedIncrement(&Ctx->RxSeqRecoveries);
        }
    }
}

static VOID UkeBtStartFallbackTimer(_In_ PUKE_BT_CTX Ctx)
{
    EXT_SET_PARAMETERS params;
    ExInitializeSetTimerParameters(&params);
    params.NoWakeTolerance = 0;
    (void)ExSetTimer(Ctx->HrRxTimer, -10000LL, 10000LL, &params); /* 1 ms high-res RX poll */
}

static uke_bt_u32 UkeBtDrainIrqRxBatch(void *Context, int *Pending)
{
    UKE_BT_RX_CONTINUATION *continuation = (UKE_BT_RX_CONTINUATION *)Context;
    PUKE_BT_CTX ctx = continuation->Ctx;
    *Pending = 0;
    if (!UkeBtReady(ctx) || ctx->RxIrqLive == 0) {
        return 0U;
    }

    if (!WdfInterruptSynchronize(ctx->RxInterrupt, UkeBtContinueRx, continuation)) {
        return 0U;
    }
    if (continuation->StartPoll) {
        continuation->StartPoll = FALSE;
        if (UkeBtReady(ctx)) {
            UkeBtStartFallbackTimer(ctx);
        }
    }
    if (ctx->RxRecoveryPending != 0) {
        ULONGLONG now = KeQueryInterruptTime();
        if (now >= ctx->RxRecoveryRetryAt) {
            ctx->RxRecoveryRetryAt = now + UKE_BT_RX_WATCHDOG_MS * 10000ULL;
            UkeBtRecoverRx(ctx);
            UkeBtMarkDiagDirty(ctx);
        }
        if (ctx->RxRecoveryPending != 0) {
            return 0U;
        }
    }

    ULONG read = (ULONG)ctx->RxRead;
    ULONG write = (ULONG)InterlockedCompareExchange(&ctx->RxWrite, 0, 0);
    ULONG bytes = UkeBtRxRingUsed(write, read);
    ULONG remaining = bytes;

    /* TxLock is the single consumer, including while waiting for an IBS ACK. */
    while (remaining != 0U) {
        ULONG count = UKE_BT_RX_RING_SIZE - read;
        if (count > remaining) {
            count = remaining;
        }
        UkeBtH4ParserFeed(&ctx->H4Parser, &ctx->RxRing[read], count, UkeBtOnH4Packet, ctx);
        read = (read + count) & (UKE_BT_RX_RING_SIZE - 1U);
        remaining -= count;
        InterlockedExchange(&ctx->RxRead, (LONG)read);
    }
    *Pending = ctx->RxRearmAfterDpc == 0 && UkeBtIrqRxPending(ctx);
    return bytes;
}

static ULONG UkeBtDrainRuntimeIrq(_In_ PUKE_BT_CTX Ctx, BOOLEAN Watchdog)
{
    UKE_BT_RX_CONTINUATION continuation = { Ctx, Watchdog, FALSE, FALSE };
    ULONG totalBytes = UkeBtRxDrainBatches(UkeBtDrainIrqRxBatch, &continuation);
    if (Ctx->RxRecoveryPending == 0 && Ctx->RxRearmAfterDpc == 0 &&
        UkeBtIrqRxPending(Ctx) && UkeBtReady(Ctx)) {
        WdfWorkItemEnqueue(Ctx->RxWorkItem);
    }
    if (totalBytes != 0U) {
        InterlockedAdd(&Ctx->RxBytesTotal, (LONG)totalBytes);
    }
    if (totalBytes != 0U || continuation.DiagChanged) {
        UkeBtMarkDiagDirty(Ctx);
    }
    return totalBytes;
}

static ULONG UkeBtUartDrainRx(_In_ PUKE_BT_CTX Ctx)
{
    ULONG totalBytes = 0U;
    ULONG iter;

    if (Ctx->SeBase == NULL) {
        return 0U;
    }

    if (Ctx->RxInterrupt != NULL && (Ctx->RxIrqLive != 0 || Ctx->DeviceReady != 0)) {
        return UkeBtDrainRuntimeIrq(Ctx, FALSE);
    }

    for (iter = 0U; iter < 256U; ++iter) {
        ULONG fifoSt = UkeSeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
        ULONG nBytes = UkeUartDecodeRxFifoBytes(fifoSt);
        UCHAR chunkBuf[64];
        ULONG got = 0U;

        if (nBytes == 0U) {
            break;
        }
        if (nBytes > sizeof(chunkBuf)) {
            nBytes = sizeof(chunkBuf);
        }
        while (got < nBytes) {
            ULONG w = UkeSeRead32(Ctx, UKE_GENI_RX_FIFO0);
            ULONG take = (nBytes - got > 4U) ? 4U : (nBytes - got);
            UkeUartExtractFifoWord(w, take, chunkBuf + got);
            got += take;
        }
        UkeSeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_RX_DATA_MASK | UKE_S_IRQ_ERR_MASK);
        totalBytes += got;
        InterlockedAdd(&Ctx->RxBytesTotal, (LONG)got);
        UkeBtH4ParserFeed(&Ctx->H4Parser, chunkBuf, got, UkeBtOnH4Packet, Ctx);
    }
    return totalBytes;
}

static NTSTATUS UkeBtSendCmdWaitEvt(
    _In_ PUKE_BT_CTX Ctx,
    _In_reads_(CmdLen) const uke_bt_u8 *CmdWire,
    _In_ ULONG CmdLen,
    _In_ ULONG TimeoutMs,
    _Out_writes_bytes_to_opt_(OutEvtCap, *OutEvtLen) uke_bt_u8 *OutEvt,
    _In_ ULONG OutEvtCap,
    _Out_opt_ ULONG *OutEvtLen
)
{
    NTSTATUS st;
    ULONGLONG deadline;

    if (OutEvtLen != NULL) {
        *OutEvtLen = 0U;
    }

    /* Drain any stray RX before sending */
    Ctx->SyncWaitActive = TRUE;
    Ctx->SyncGotEvt = FALSE;
    Ctx->SyncEvtLen = 0U;
    (void)UkeBtUartDrainRx(Ctx);
    Ctx->SyncGotEvt = FALSE;
    Ctx->SyncEvtLen = 0U;

    st = UkeBtUartWriteSync(Ctx, CmdWire, CmdLen);
    if (!NT_SUCCESS(st)) {
        Ctx->SyncWaitActive = FALSE;
        return st;
    }

    deadline = KeQueryInterruptTime() + ((ULONGLONG)TimeoutMs * 10000ULL);
    {
        ULONG spins = 0U;
        while (!Ctx->SyncGotEvt) {
            (void)UkeBtUartDrainRx(Ctx);
            if (Ctx->SyncGotEvt) {
                break;
            }
            if (KeQueryInterruptTime() >= deadline) {
                Ctx->SyncWaitActive = FALSE;
                return STATUS_IO_TIMEOUT;
            }
            if (spins < 200U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
                KeStallExecutionProcessor(10U);
                spins++;
            } else {
                UkeBtSleepMs(1U);
            }
        }
    }

    if (OutEvt != NULL && OutEvtCap >= Ctx->SyncEvtLen) {
        RtlCopyMemory(OutEvt, Ctx->SyncEvtBuf, Ctx->SyncEvtLen);
    }
    if (OutEvtLen != NULL) {
        *OutEvtLen = Ctx->SyncEvtLen;
    }
    Ctx->SyncWaitActive = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtLoadFile(_In_ PCWSTR Path, _Outptr_result_bytebuffer_(*OutLen) uke_bt_u8 **OutBuf, _Out_ ULONG *OutLen)
{
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    FILE_STANDARD_INFORMATION fsi;
    uke_bt_u8 *buf;
    ULONG len;
    NTSTATUS st;

    *OutBuf = NULL;
    *OutLen = 0U;

    RtlInitUnicodeString(&uPath, Path);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
                      FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    RtlZeroMemory(&fsi, sizeof(fsi));
    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (512LL * 1024LL)) {
        ZwClose(hFile);
        return NT_SUCCESS(st) ? STATUS_INVALID_IMAGE_FORMAT : st;
    }
    len = (ULONG)fsi.EndOfFile.QuadPart;
    buf = (uke_bt_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, len, UKE_BT_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, len, NULL, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st) || iosb.Information < len) {
        ExFreePoolWithTag(buf, UKE_BT_POOL_TAG);
        return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
    }
    *OutBuf = buf;
    *OutLen = len;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtDownloadBlob(
    _In_ PUKE_BT_CTX Ctx,
    _In_reads_(BlobLen) const uke_bt_u8 *Blob,
    _In_ ULONG BlobLen,
    _In_ uke_bt_u8 DlMode,
    _Out_ ULONG *OutChunks
)
{
    ULONG remain = BlobLen;
    const uke_bt_u8 *p = Blob;
    ULONG chunks = 0U;
    uke_bt_u8 wire[260];
    uke_bt_u8 evt[64];
    ULONG evtLen = 0U;

    *OutChunks = 0U;
    while (remain > 0U) {
        uke_bt_u8 seg = (remain > UKE_BT_EDL_MAX_SEG_SIZE) ? UKE_BT_EDL_MAX_SEG_SIZE : (uke_bt_u8)remain;
        uke_bt_u32 wlen = UkeBtBuildTlvSegCmd(p, seg, wire, sizeof(wire));
        BOOLEAN isLast = (remain <= (ULONG)seg);
        BOOLEAN skipAck = (!isLast && (DlMode == UKE_BT_DL_MODE_SKIP_VSE_CC || DlMode == UKE_BT_DL_MODE_SKIP_VSE));
        NTSTATUS st;

        if (wlen == 0U) {
            return STATUS_INVALID_PARAMETER;
        }
        if (skipAck) {
            st = UkeBtUartWriteSync(Ctx, wire, wlen);
            if (!NT_SUCCESS(st)) {
                return st;
            }
        } else {
            st = UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 2000U, evt, sizeof(evt), &evtLen);
            if (!NT_SUCCESS(st)) {
                return st;
            }
            {
                const uke_bt_u8 *ret = NULL;
                uke_bt_u32 retLen = 0U;
                if (!UkeBtParseCmdComplete(evt, evtLen, UKE_BT_OP_QCA_EDL, &ret, &retLen) ||
                    retLen < 2U || ret[0] != 0x00U) {
                    return STATUS_DEVICE_PROTOCOL_ERROR;
                }
            }
        }
        p += seg;
        remain -= seg;
        chunks++;
    }
    *OutChunks = chunks;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtInitializeRadio(_In_ PUKE_BT_CTX Ctx)
{
    uke_bt_u8 wire[32];
    uke_bt_u8 evt[260];
    ULONG evtLen = 0U;
    uke_bt_u32 wlen;
    UKE_BT_SOC_VER ver;
    uke_u32 operBaud;
    uke_bt_u8 qcaBaudCode = UKE_BT_QCA_BAUD_115200;
    uke_bt_u8 *fwBuf = NULL;
    ULONG fwLen = 0U;
    uke_bt_u8 *nvmBuf = NULL;
    ULONG nvmLen = 0U;
    uke_bt_u8 isElf = 0U;
    uke_bt_u8 dlMode = UKE_BT_DL_MODE_NONE;
    NTSTATUS st;

    Ctx->Ibs.HostTx = UkeBtIbsHostAwake;
    Ctx->Ibs.PeerTxAwake = FALSE;
    Ctx->InitStep = 1U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 1. Vote WCN6750 BT VRM power rails */
    UkeBtVotePowerRails(Ctx);
    Ctx->InitStep = 2U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 2. Init QUP1 SE2 UART @ 115200 8N1 HW flow control */
    st = UkeBtUartInitHw(Ctx);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    Ctx->InitStep = 3U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 3. Configure SW_CTRL (GPIO 80) input & pulse BT_EN (GPIO 156): LOW 50ms -> HIGH 150ms */
    UkeBtWriteParamDword(L"BtGpio156CfgBefore", UkeBtTlmmReadPinReg(UKE_BT_GPIO_BT_EN, 0U));
    UkeBtTlmmWritePin(UKE_BT_GPIO_SW_CTRL, 0U, FALSE, 0U);
    Ctx->SwCtrlBefore = UkeBtTlmmReadPinIn(UKE_BT_GPIO_SW_CTRL);
    UkeBtTlmmWritePin(UKE_BT_GPIO_BT_EN, (1U << 9), TRUE, 0U);
    UkeBtSleepMs(50U);
    UkeBtWriteParamDword(L"BtSwCtrlLow", UkeBtTlmmReadPinIn(UKE_BT_GPIO_SW_CTRL));
    UkeBtTlmmWritePin(UKE_BT_GPIO_BT_EN, (1U << 9), TRUE, 1U);
    UkeBtSleepMs(150U);
    Ctx->SwCtrlAfter = UkeBtTlmmReadPinIn(UKE_BT_GPIO_SW_CTRL);
    UkeBtWriteParamDword(L"BtGpio156CfgAfter", UkeBtTlmmReadPinReg(UKE_BT_GPIO_BT_EN, 0U));
    UkeBtWriteParamDword(L"BtGpio156IoAfter", UkeBtTlmmReadPinReg(UKE_BT_GPIO_BT_EN, 1U));
    UkeBtWriteParamDword(L"BtSwCtrlBefore", Ctx->SwCtrlBefore);
    UkeBtWriteParamDword(L"BtSwCtrlAfter", Ctx->SwCtrlAfter);
    UkeBtWriteParamDword(L"BtGeniIosPostEn", UkeSeRead32(Ctx, UKE_GENI_IOS));
    UkeBtWriteParamDword(L"BtRcgCmd", UkePageRd32(Ctx->GccRcgPage, Ctx->HwCfg.SeCmdRcgrOffset));
    UkeBtWriteParamDword(L"BtSeCbcr", UkePageRd32(Ctx->GccHaltPage, Ctx->HwCfg.SeBranchHaltOffset));
    Ctx->InitStep = 4U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 4. Read WCN6750 SoC version via EDL_PATCH_VER_REQ (retry up to 3x) */
    UkeBtH4ParserInit(&Ctx->H4Parser);
    wlen = UkeBtBuildEdlVerReq(wire, sizeof(wire));
    {
        ULONG attempt;
        st = STATUS_IO_TIMEOUT;
        for (attempt = 0U; attempt < 3U; ++attempt) {
            st = UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1000U, evt, sizeof(evt), &evtLen);
            if (NT_SUCCESS(st)) {
                break;
            }
            UkeBtSleepMs(100U);
        }
    }
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        UkeBtWriteParamDword(L"BtTxBytes", (ULONG)Ctx->TxBytesTotal);
        UkeBtWriteParamDword(L"BtRxBytes", (ULONG)Ctx->RxBytesTotal);
        UkeBtWriteParamDword(L"BtGeniIos", UkeSeRead32(Ctx, UKE_GENI_IOS));
        UkeBtWriteParamDword(L"BtGeniStatus", UkeSeRead32(Ctx, UKE_GENI_STATUS));
        UkeBtWriteParamDword(L"BtRxFifoSt", UkeSeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS));
        return st;
    }
    RtlZeroMemory(&ver, sizeof(ver));
    if (!UkeBtParseSocVersionResp(evt, evtLen, &ver)) {
        Ctx->LastError = (ULONG)STATUS_DEVICE_PROTOCOL_ERROR;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    Ctx->SocProductId = ver.ProductId;
    Ctx->SocId        = ver.SocId;
    Ctx->SocRomVer    = ver.RomVer;
    Ctx->SocPatchVer  = ver.PatchVer;
    UkeBtWriteParamDword(L"BtSocProductId", Ctx->SocProductId);
    UkeBtWriteParamDword(L"BtSocId", Ctx->SocId);
    UkeBtWriteParamDword(L"BtSocRomVer", Ctx->SocRomVer);
    UkeBtWriteParamDword(L"BtSocPatchVer", Ctx->SocPatchVer);
    Ctx->InitStep = 5U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 5. Switch to high-speed operating baudrate (3.2 Mbps or best DFS match) */
    operBaud = UkeBtChooseBestOperBaud(Ctx);
    if (!UkeBtBaudToQcaCode(operBaud, &qcaBaudCode)) {
        operBaud = 115200U;
        qcaBaudCode = UKE_BT_QCA_BAUD_115200;
    }
    if (operBaud != 115200U) {
        /* Deassert RFR & disable CTS during baud change per hci_qca.c */
        UkeSeWrite32(Ctx, UKE_UART_MANUAL_RFR, UKE_UART_RFR_DEASSERT);
        UkeSeWrite32(Ctx, UKE_UART_TX_TRANS_CFG, UKE_UART_TX_CTS_MASK);
        wlen = UkeBtBuildSetBaudCmd(qcaBaudCode, wire, sizeof(wire));
        st = UkeBtUartWriteSync(Ctx, wire, wlen);
        if (!NT_SUCCESS(st)) {
            Ctx->LastError = (ULONG)st;
            UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
            return st;
        }
        UkeBtSleepMs(10U);
        st = UkeBtSetUartBaud(Ctx, operBaud, TRUE);
        if (!NT_SUCCESS(st)) {
            Ctx->LastError = (ULONG)st;
            UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
            return st;
        }
        UkeSeWrite32(Ctx, UKE_UART_MANUAL_RFR, UKE_UART_RFR_ASSERT);
        UkeBtSleepMs(5U);
    }
    UkeBtWriteParamDword(L"BtOperBaud", Ctx->ActiveBaud);
    Ctx->InitStep = 6U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 6. Send WCN6750 EDL_PATCH_CONFIG_CMD */
    wlen = UkeBtBuildPatchConfigCmd(wire, sizeof(wire));
    st = UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1500U, evt, sizeof(evt), &evtLen);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    Ctx->InitStep = 7U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 7. Load & stream msbtfw12.mbn (fallback msbtfw12.tlv) */
    st = UkeBtLoadFile(L"\\SystemRoot\\System32\\drivers\\msbtfw12.mbn", &fwBuf, &fwLen);
    if (!NT_SUCCESS(st)) {
        st = UkeBtLoadFile(L"\\SystemRoot\\System32\\drivers\\msbtfw12.tlv", &fwBuf, &fwLen);
    }
    if (!NT_SUCCESS(st) || fwBuf == NULL) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    if (!UkeBtInspectRampatch(fwBuf, fwLen, &isElf, &dlMode)) {
        ExFreePoolWithTag(fwBuf, UKE_BT_POOL_TAG);
        Ctx->LastError = (ULONG)STATUS_INVALID_IMAGE_FORMAT;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    st = UkeBtDownloadBlob(Ctx, fwBuf, fwLen, dlMode, &Ctx->FwChunks);
    ExFreePoolWithTag(fwBuf, UKE_BT_POOL_TAG);
    UkeBtWriteParamDword(L"BtFwChunks", Ctx->FwChunks);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    UkeBtSleepMs(15U);
    Ctx->InitStep = 8U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 8. Load, patch (baudrate + pure H4 no IBS/deep-sleep), & stream msnv12.bin */
    st = UkeBtLoadFile(L"\\SystemRoot\\System32\\drivers\\msnv12.bin", &nvmBuf, &nvmLen);
    if (!NT_SUCCESS(st) || nvmBuf == NULL) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    {
        uke_bt_u8 nvmBd[6] = { 0 };
        uke_bt_u32 patched = 0U;
        if (!UkeBtPatchNvmBuffer(nvmBuf, nvmLen, qcaBaudCode, 1, nvmBd, &patched)) {
            ExFreePoolWithTag(nvmBuf, UKE_BT_POOL_TAG);
            Ctx->LastError = (ULONG)STATUS_INVALID_IMAGE_FORMAT;
            UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
            return STATUS_INVALID_IMAGE_FORMAT;
        }
    }
    st = UkeBtDownloadBlob(Ctx, nvmBuf, nvmLen, UKE_BT_DL_MODE_NONE, &Ctx->NvmChunks);
    ExFreePoolWithTag(nvmBuf, UKE_BT_POOL_TAG);
    UkeBtWriteParamDword(L"BtNvmChunks", Ctx->NvmChunks);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    Ctx->InitStep = 9U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);

    /* 9. Disable SoC logging, run HCI_RESET, read build info, set locally-administered BD_ADDR */
    wlen = UkeBtBuildDisableLogCmd(wire, sizeof(wire));
    (void)UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1000U, evt, sizeof(evt), &evtLen);

    wlen = UkeBtBuildHciResetCmd(wire, sizeof(wire));
    st = UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1500U, evt, sizeof(evt), &evtLen);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (ULONG)st;
        UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
        return st;
    }
    {
        const uke_bt_u8 *ret = NULL;
        uke_bt_u32 retLen = 0U;
        if (!UkeBtParseCmdComplete(evt, evtLen, UKE_BT_OP_HCI_RESET, &ret, &retLen) ||
            retLen < 1U || ret[0] != 0x00U) {
            Ctx->LastError = (ULONG)STATUS_DEVICE_PROTOCOL_ERROR;
            UkeBtWriteParamDword(L"BtLastError", Ctx->LastError);
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
    }

    wlen = UkeBtBuildGetBuildInfoCmd(wire, sizeof(wire));
    (void)UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1000U, evt, sizeof(evt), &evtLen);

    {
        /* Keep a stable locally-administered unicast BD_ADDR across boots so Windows
         * BTHPORT pairing keys remain valid and the MSB stays unicast after byte swap. */
        static const uke_bt_u8 kBdAddr[6] = { 0x02U, 0x67U, 0x50U, 0x76U, 0x75U, 0x01U };
        wlen = UkeBtBuildWriteBdAddrCmd(kBdAddr, wire, sizeof(wire));
        (void)UkeBtSendCmdWaitEvt(Ctx, wire, wlen, 1000U, evt, sizeof(evt), &evtLen);
    }

    Ctx->InitStep = 10U;
    Ctx->LastError = 0U;
    UkeBtWriteParamDword(L"BtInitStep", Ctx->InitStep);
    UkeBtWriteParamDword(L"BtLastError", 0U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBtGetIoctlBuffers(
    _In_ WDFREQUEST Request,
    _In_ size_t InLen,
    _In_ size_t OutLen,
    _Outptr_opt_result_maybenull_ PVOID *OutInBuf,
    _Outptr_opt_result_maybenull_ PVOID *OutOutBuf
)
{
    PIRP irp = WdfRequestWdmGetIrp(Request);
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(irp);

    if (OutInBuf != NULL) *OutInBuf = NULL;
    if (OutOutBuf != NULL) *OutOutBuf = NULL;

    if (InLen > 0 && OutInBuf != NULL) {
        PVOID buf = NULL;
        NTSTATUS st = WdfRequestRetrieveInputBuffer(Request, InLen, &buf, NULL);
        if (NT_SUCCESS(st) && buf != NULL) {
            *OutInBuf = buf;
        } else if (irp->RequestorMode == KernelMode && irpSp->Parameters.DeviceIoControl.Type3InputBuffer != NULL) {
            *OutInBuf = irpSp->Parameters.DeviceIoControl.Type3InputBuffer;
        } else if (irp->RequestorMode == KernelMode && irp->AssociatedIrp.SystemBuffer != NULL) {
            *OutInBuf = irp->AssociatedIrp.SystemBuffer;
        } else {
            return STATUS_INVALID_PARAMETER;
        }
    }

    if (OutLen > 0 && OutOutBuf != NULL) {
        PVOID buf = NULL;
        NTSTATUS st = WdfRequestRetrieveOutputBuffer(Request, OutLen, &buf, NULL);
        if (NT_SUCCESS(st) && buf != NULL) {
            *OutOutBuf = buf;
        } else if (irp->RequestorMode == KernelMode && irp->UserBuffer != NULL) {
            *OutOutBuf = irp->UserBuffer;
        } else if (irp->RequestorMode == KernelMode && irp->AssociatedIrp.SystemBuffer != NULL) {
            *OutOutBuf = irp->AssociatedIrp.SystemBuffer;
        } else {
            return STATUS_INVALID_PARAMETER;
        }
    }
    return STATUS_SUCCESS;
}

static VOID UkeBtEnqueueRxPacket(
    _In_ PUKE_BT_CTX Ctx,
    _In_ UCHAR PktType,
    _In_reads_bytes_(PayloadLen) const UCHAR *Payload,
    _In_ ULONG PayloadLen
)
{
    PLIST_ENTRY listHead = (PktType == UKE_BT_H4_EVT) ? &Ctx->EventList : &Ctx->AclList;
    volatile LONG *listCnt = (PktType == UKE_BT_H4_EVT) ? &Ctx->EventListCount : &Ctx->AclListCount;
    PUKE_BT_PKT_ENTRY entry;

    SIZE_T entryBytes = FIELD_OFFSET(UKE_BT_PKT_ENTRY, Payload) + (SIZE_T)PayloadLen;

    if (Payload == NULL || PayloadLen == 0U) {
        return;
    }

    entry = (PUKE_BT_PKT_ENTRY)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        entryBytes,
        UKE_BT_POOL_TAG);
    if (entry == NULL) {
        InterlockedIncrement(&Ctx->RxDrops);
        return;
    }
    RtlZeroMemory(entry, entryBytes);
    entry->PktType = PktType;
    entry->PayloadLen = PayloadLen;
    RtlCopyMemory(entry->Payload, Payload, PayloadLen);

    WdfSpinLockAcquire(Ctx->RxLock);
    if (*listCnt < UKE_BT_MAX_QUEUED_PKTS) {
        InsertTailList(listHead, &entry->ListEntry);
        InterlockedIncrement(listCnt);
        entry = NULL;
    } else {
        InterlockedIncrement(&Ctx->RxDrops);
    }
    WdfSpinLockRelease(Ctx->RxLock);

    if (entry != NULL) {
        ExFreePoolWithTag(entry, UKE_BT_POOL_TAG);
    }
}

static VOID UkeBtDispatchPendingReadsForType(_In_ PUKE_BT_CTX Ctx, _In_ UCHAR PktType)
{
    WDFQUEUE q = (PktType == UKE_BT_H4_EVT) ? Ctx->ReadEventQueue : Ctx->ReadDataQueue;
    PLIST_ENTRY listHead = (PktType == UKE_BT_H4_EVT) ? &Ctx->EventList : &Ctx->AclList;
    volatile LONG *listCnt = (PktType == UKE_BT_H4_EVT) ? &Ctx->EventListCount : &Ctx->AclListCount;

    for (;;) {
        WDFREQUEST req = NULL;
        PUKE_BT_PKT_ENTRY entry = NULL;
        WDF_REQUEST_PARAMETERS params;
        PVOID outBuf = NULL;
        ULONG_PTR info = 0;
        NTSTATUS st;

        WdfSpinLockAcquire(Ctx->RxLock);
        if (!IsListEmpty(listHead)) {
            st = WdfIoQueueRetrieveNextRequest(q, &req);
            if (NT_SUCCESS(st)) {
                PLIST_ENTRY le = RemoveHeadList(listHead);
                entry = CONTAINING_RECORD(le, UKE_BT_PKT_ENTRY, ListEntry);
                InterlockedDecrement(listCnt);
            }
        }
        WdfSpinLockRelease(Ctx->RxLock);

        if (req == NULL || entry == NULL) {
            break;
        }

        /* Complete with ZERO locks held to prevent BthPort re-entrant/PnP deadlock */
        WDF_REQUEST_PARAMETERS_INIT(&params);
        WdfRequestGetParameters(req, &params);
        st = UkeBtGetIoctlBuffers(req, 0, params.Parameters.DeviceIoControl.OutputBufferLength, NULL, &outBuf);
        if (NT_SUCCESS(st) && outBuf != NULL) {
            size_t need = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + entry->PayloadLen;
            if (params.Parameters.DeviceIoControl.OutputBufferLength >= need) {
                PBTHX_HCI_READ_WRITE_CONTEXT hc = (PBTHX_HCI_READ_WRITE_CONTEXT)outBuf;
                hc->Type    = PktType;
                hc->DataLen = entry->PayloadLen;
                RtlCopyMemory(hc->Data, entry->Payload, entry->PayloadLen);
                info = need;
                st = STATUS_SUCCESS;
                if (PktType == UKE_BT_H4_EVT) {
                    InterlockedIncrement(&Ctx->EvtCompleteCount);
                } else {
                    InterlockedIncrement(&Ctx->AclCompleteCount);
                }
                UkeBtMarkDiagDirty(Ctx);
            } else {
                st = STATUS_BUFFER_TOO_SMALL;
            }
        }
        ExFreePoolWithTag(entry, UKE_BT_POOL_TAG);
        WdfRequestCompleteWithInformation(req, st, info);
    }
}

static VOID UkeBtDispatchPendingReads(_In_ PUKE_BT_CTX Ctx)
{
    UkeBtDispatchPendingReadsForType(Ctx, UKE_BT_H4_EVT);
    UkeBtDispatchPendingReadsForType(Ctx, UKE_BT_H4_ACL);
}

static NTSTATUS UkeBtWaitForIbsWake(_In_ PUKE_BT_CTX Ctx)
{
    if (!UkeBtIbsWakeRequired(&Ctx->Ibs, (UkeSeRead32(Ctx, UKE_GENI_IOS) & UKE_GENI_IOS_CTS_N) != 0U)) {
        return STATUS_SUCCESS;
    }

    Ctx->Ibs.HostTx = UkeBtIbsHostWaking;
    for (ULONG attempt = 0U; attempt < 4U && UkeBtReady(Ctx); ++attempt) {
        (void)UkeBtSendIbsByteIgnoreCts(Ctx, UKE_BT_IBS_WAKE_IND);
        InterlockedIncrement(&Ctx->IbsHostWakeSent);
        ULONGLONG deadline = KeQueryInterruptTime() + 300000ULL; /* 30 ms per wake retry */
        do {
            /* This worker owns TxLock and services RX itself while the wake ACK is pending. */
            (void)UkeBtUartDrainRx(Ctx);
            if (Ctx->Ibs.HostTx == UkeBtIbsHostAwake || !UkeBtReady(Ctx)) {
                break;
            }
            UkeBtSleepMs(1U);
        } while (KeQueryInterruptTime() < deadline);
        if (Ctx->Ibs.HostTx == UkeBtIbsHostAwake) {
            break;
        }
    }

    BOOLEAN woke = (BOOLEAN)UkeBtIbsFinishWake(&Ctx->Ibs);
    if (!UkeBtReady(Ctx)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!woke) {
        InterlockedIncrement(&Ctx->IbsWakeTimeouts);
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}

static VOID UkeBtProcessWrite(_In_ PUKE_BT_CTX ctx, _In_ WDFREQUEST Request)
{
    WDF_REQUEST_PARAMETERS params;
    PVOID inBuf = NULL;
    PVOID outBuf = NULL;
    PBTHX_HCI_READ_WRITE_CONTEXT hc;
    NTSTATUS st;
    ULONG_PTR info = 0;

    if (!UkeBtReady(ctx)) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);
    size_t InputBufferLength = params.Parameters.DeviceIoControl.InputBufferLength;
    size_t OutputBufferLength = params.Parameters.DeviceIoControl.OutputBufferLength;
    if (InputBufferLength < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) ||
        OutputBufferLength < sizeof(ULONG)) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    st = UkeBtGetIoctlBuffers(Request, InputBufferLength, OutputBufferLength, &inBuf, &outBuf);
    if (!NT_SUCCESS(st) || inBuf == NULL || outBuf == NULL) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    hc = (PBTHX_HCI_READ_WRITE_CONTEXT)inBuf;
    if ((hc->Type != (UCHAR)HciPacketCommand && hc->Type != (UCHAR)HciPacketAclData) ||
        hc->DataLen == 0U ||
        FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + hc->DataLen > InputBufferLength ||
        hc->DataLen > UKE_BT_MAX_HCI_PKT_LEN) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    {
        uke_bt_u8 *wire = (uke_bt_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 1U + hc->DataLen, UKE_BT_POOL_TAG);
        if (wire == NULL) {
            WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
            return;
        }
        wire[0] = hc->Type;
        RtlCopyMemory(wire + 1U, hc->Data, hc->DataLen);

        WdfWaitLockAcquire(ctx->TxLock, NULL);
        st = STATUS_DEVICE_NOT_READY;
        if (UkeBtReady(ctx)) {
            (void)UkeBtUartDrainRx(ctx);
            if (UkeBtReady(ctx) && ctx->RxRecoveryPending == 0) {
                st = UkeBtWaitForIbsWake(ctx);
            }
        }
        if (NT_SUCCESS(st)) {
            if (UkeBtReady(ctx) && ctx->RxRecoveryPending == 0) {
                st = UkeBtUartWriteSync(ctx, wire, 1U + hc->DataLen);
                /* Drain a fast reply while the UART still has a single consumer. */
                if (UkeBtReady(ctx)) {
                    (void)UkeBtUartDrainRx(ctx);
                }
            } else {
                st = STATUS_DEVICE_NOT_READY;
            }
        }
        WdfWaitLockRelease(ctx->TxLock);

        ExFreePoolWithTag(wire, UKE_BT_POOL_TAG);

        if (NT_SUCCESS(st)) {
            *(PULONG)outBuf = hc->DataLen;
            info = sizeof(ULONG);
            if (hc->Type == (UCHAR)HciPacketCommand) {
                InterlockedIncrement(&ctx->CmdWriteCount);
            } else {
                InterlockedIncrement(&ctx->AclWriteCount);
            }
            UkeBtMarkDiagDirty(ctx);
        } else {
            ctx->LastIoctlCode = IOCTL_BTHX_WRITE_HCI;
            ctx->LastIoctlStatus = (ULONG)st;
            UkeBtMarkDiagDirty(ctx);
        }
    }

    WdfRequestCompleteWithInformation(Request, st, info);
    /* Dispatch any drained RX packets AFTER completing WRITE_HCI and with ZERO locks held */
    UkeBtDispatchPendingReads(ctx);
}

static VOID EvtWriteQueueIoControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfIoQueueGetDevice(Queue));
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(IoControlCode);

    /* The sequential queue delivers the next request only after this one completes. */
    InterlockedExchangePointer(&ctx->PendingWrite, Request);
    WdfWorkItemEnqueue(ctx->TxWorkItem);
}

static VOID EvtTxWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfWorkItemGetParentObject(WorkItem));
    WDFREQUEST request = (WDFREQUEST)InterlockedExchangePointer(&ctx->PendingWrite, NULL);
    if (request != NULL) {
        UkeBtProcessWrite(ctx, request);
    }
}

static VOID EvtFdoIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfIoQueueGetDevice(Queue));
    PVOID inBuf = NULL;
    PVOID outBuf = NULL;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    switch (IoControlCode) {
    case IOCTL_BTHX_GET_VERSION:
        InterlockedIncrement(&ctx->IoctlGetVerCount);
        if (OutputBufferLength >= sizeof(BTHX_VERSION)) {
            st = UkeBtGetIoctlBuffers(Request, 0, sizeof(BTHX_VERSION), NULL, &outBuf);
            if (NT_SUCCESS(st) && outBuf != NULL) {
                PBTHX_VERSION v = (PBTHX_VERSION)outBuf;
                v->Version = BTHX_DDI_VERSION_1;
                info = sizeof(BTHX_VERSION);
            }
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        ctx->LastIoctlCode = IoControlCode;
        ctx->LastIoctlStatus = (ULONG)st;
        UkeBtMarkDiagDirty(ctx);
        WdfRequestCompleteWithInformation(Request, st, info);
        return;

    case IOCTL_BTHX_SET_VERSION:
        InterlockedIncrement(&ctx->IoctlSetVerCount);
        if (InputBufferLength >= sizeof(BTHX_VERSION)) {
            st = UkeBtGetIoctlBuffers(Request, sizeof(BTHX_VERSION), 0, &inBuf, NULL);
            if (NT_SUCCESS(st) && inBuf != NULL) {
                PBTHX_VERSION v = (PBTHX_VERSION)inBuf;
                st = (v->Version == BTHX_DDI_VERSION_1) ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
            }
        } else {
            st = STATUS_INVALID_PARAMETER;
        }
        ctx->LastIoctlCode = IoControlCode;
        ctx->LastIoctlStatus = (ULONG)st;
        UkeBtMarkDiagDirty(ctx);
        WdfRequestCompleteWithInformation(Request, st, 0);
        return;

    case IOCTL_BTHX_QUERY_CAPABILITIES:
        InterlockedIncrement(&ctx->IoctlCapsCount);
        if (OutputBufferLength >= sizeof(BTHX_CAPABILITIES)) {
            st = UkeBtGetIoctlBuffers(Request, 0, sizeof(BTHX_CAPABILITIES), NULL, &outBuf);
            if (NT_SUCCESS(st) && outBuf != NULL) {
                PBTHX_CAPABILITIES caps = (PBTHX_CAPABILITIES)outBuf;
                RtlZeroMemory(caps, sizeof(*caps));
                caps->MaxAclTransferInSize = 1021U;
                caps->ScoSupport           = ScoSupportHCIBypass;
                caps->MaxScoChannels       = 1U;
                caps->IsDeviceIdleCapable  = FALSE;
                caps->IsDeviceWakeCapable  = FALSE;
                info = sizeof(BTHX_CAPABILITIES);
            }
        } else {
            st = STATUS_BUFFER_TOO_SMALL;
        }
        ctx->LastIoctlCode = IoControlCode;
        ctx->LastIoctlStatus = (ULONG)st;
        UkeBtMarkDiagDirty(ctx);
        WdfRequestCompleteWithInformation(Request, st, info);
        return;

    case IOCTL_BTHX_WRITE_HCI:
        InterlockedIncrement(&ctx->IoctlWriteCount);
        UkeBtMarkDiagDirty(ctx);
        st = WdfRequestForwardToIoQueue(Request, ctx->WriteQueue);
        if (!NT_SUCCESS(st)) {
            ctx->LastIoctlCode = IoControlCode;
            ctx->LastIoctlStatus = (ULONG)st;
            WdfRequestComplete(Request, st);
        }
        return;

    case IOCTL_BTHX_READ_HCI:
        InterlockedIncrement(&ctx->IoctlReadCount);
        UkeBtMarkDiagDirty(ctx);
        if (InputBufferLength < sizeof(BTHX_HCI_PACKET_TYPE) ||
            OutputBufferLength < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data)) {
            ctx->LastIoctlCode = IoControlCode;
            ctx->LastIoctlStatus = (ULONG)STATUS_INVALID_PARAMETER;
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        st = UkeBtGetIoctlBuffers(Request, sizeof(BTHX_HCI_PACKET_TYPE), 0, &inBuf, NULL);
        if (!NT_SUCCESS(st) || inBuf == NULL) {
            ctx->LastIoctlCode = IoControlCode;
            ctx->LastIoctlStatus = (ULONG)STATUS_INVALID_PARAMETER;
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        {
            BTHX_HCI_PACKET_TYPE ptype = *(BTHX_HCI_PACKET_TYPE *)inBuf;
            WDFQUEUE targetQ = NULL;
            if (ptype == HciPacketEvent) {
                targetQ = ctx->ReadEventQueue;
            } else if (ptype == HciPacketAclData) {
                targetQ = ctx->ReadDataQueue;
            } else {
                ctx->LastIoctlCode = IoControlCode;
                ctx->LastIoctlStatus = (ULONG)STATUS_INVALID_PARAMETER;
                WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
                return;
            }
            WdfSpinLockAcquire(ctx->RxLock);
            st = WdfRequestForwardToIoQueue(Request, targetQ);
            WdfSpinLockRelease(ctx->RxLock);
            if (!NT_SUCCESS(st)) {
                ctx->LastIoctlCode = IoControlCode;
                ctx->LastIoctlStatus = (ULONG)st;
                WdfRequestComplete(Request, st);
                return;
            }
            UkeBtDispatchPendingReadsForType(ctx, (UCHAR)ptype);
        }
        return;

    default:
        InterlockedIncrement(&ctx->IoctlOtherCount);
        ctx->LastIoctlCode = IoControlCode;
        ctx->LastIoctlStatus = (ULONG)STATUS_INVALID_DEVICE_REQUEST;
        UkeBtMarkDiagDirty(ctx);
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
}

static VOID EvtPdoIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    WDFDEVICE pdo = WdfIoQueueGetDevice(Queue);
    WDFDEVICE fdo = WdfPdoGetParent(pdo);
    WDF_REQUEST_FORWARD_OPTIONS fwdOpts;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_BTHX_GET_VERSION:
    case IOCTL_BTHX_SET_VERSION:
    case IOCTL_BTHX_QUERY_CAPABILITIES:
    case IOCTL_BTHX_WRITE_HCI:
    case IOCTL_BTHX_READ_HCI:
        WDF_REQUEST_FORWARD_OPTIONS_INIT(&fwdOpts);
        fwdOpts.Flags = WDF_REQUEST_FORWARD_OPTION_SEND_AND_FORGET;
        st = WdfRequestForwardToParentDeviceIoQueue(Request, WdfDeviceGetDefaultQueue(fdo), &fwdOpts);
        if (!NT_SUCCESS(st)) {
            WdfRequestComplete(Request, st);
        }
        return;
    default:
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
}

static NTSTATUS UkeBtCreateBthMiniPdo(_In_ PUKE_BT_CTX Ctx)
{
    PWDFDEVICE_INIT devInit;
    WDFDEVICE child = NULL;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_DEVICE_PNP_CAPABILITIES pnpCaps;
    WDF_DEVICE_POWER_CAPABILITIES pwrCaps;
    WDF_IO_QUEUE_CONFIG qCfg;
    UNICODE_STRING cidStr = { 0 };
    DECLARE_CONST_UNICODE_STRING(devId, L"UKEBT\\WCN6750_BTHX");
    DECLARE_CONST_UNICODE_STRING(compatId, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(instId, L"00");
    DECLARE_CONST_UNICODE_STRING(devDesc, L"Xiaomi Pad 7 WCN6750 Bluetooth Radio");
    DECLARE_CONST_UNICODE_STRING(devLoc, L"QUP1 SE2 HS-UART");
    NTSTATUS st;

    if (Ctx->ChildPdo != NULL) {
        return STATUS_SUCCESS;
    }

    devInit = WdfPdoInitAllocate(Ctx->Device);
    if (devInit == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    WdfDeviceInitSetDeviceType(devInit, FILE_DEVICE_BUS_EXTENDER);
    WdfPdoInitAllowForwardingRequestToParent(devInit);

    st = WdfPdoInitAssignDeviceID(devInit, &devId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(devInit, &devId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(devInit, &compatId);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(devInit, &instId);
    if (NT_SUCCESS(st)) {
        st = RtlStringFromGUID(&GUID_UKE_BT_CONTAINER_INTERNAL, &cidStr);
        if (NT_SUCCESS(st)) {
            st = WdfPdoInitAssignContainerID(devInit, &cidStr);
            RtlFreeUnicodeString(&cidStr);
        }
    }
    if (NT_SUCCESS(st)) {
        st = WdfPdoInitAddDeviceText(devInit, &devDesc, &devLoc, 0x409);
        WdfPdoInitSetDefaultLocale(devInit, 0x409);
    }
    if (!NT_SUCCESS(st)) {
        WdfDeviceInitFree(devInit);
        return st;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_BT_PDO_CTX);
    st = WdfDeviceCreate(&devInit, &attrs, &child);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    UkeBtGetPdoCtx(child)->ParentFdo = Ctx->Device;

    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnpCaps);
    pnpCaps.Removable = WdfFalse;
    pnpCaps.SurpriseRemovalOK = WdfTrue;
    pnpCaps.Address = 0;
    pnpCaps.UINumber = 0;
    WdfDeviceSetPnpCapabilities(child, &pnpCaps);

    WDF_DEVICE_POWER_CAPABILITIES_INIT(&pwrCaps);
    pwrCaps.DeviceState[PowerSystemWorking] = PowerDeviceD0;
    pwrCaps.DeviceState[PowerSystemSleeping1] = PowerDeviceD3;
    pwrCaps.DeviceState[PowerSystemSleeping2] = PowerDeviceD3;
    pwrCaps.DeviceState[PowerSystemSleeping3] = PowerDeviceD3;
    pwrCaps.DeviceState[PowerSystemHibernate] = PowerDeviceD3;
    pwrCaps.DeviceState[PowerSystemShutdown]  = PowerDeviceD3;
    WdfDeviceSetPowerCapabilities(child, &pwrCaps);

    /* Non-power-managed queue prevents BthMini pre-D0 GET_VERSION/CAPABILITIES deadlock */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtPdoIoDeviceControl;
    st = WdfIoQueueCreate(child, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }

    st = WdfFdoAddStaticChild(Ctx->Device, child);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }
    Ctx->ChildPdo = child;
    return STATUS_SUCCESS;
}

static VOID UkeBtArmRxWatchdog(_In_ PUKE_BT_CTX Ctx, _In_ ULONG DelayMs)
{
    /* Same lock as D0ExitPreInterruptsDisabled: no rearm after DeviceReady clears. */
    WdfSpinLockAcquire(Ctx->DiagLock);
    if (UkeBtReady(Ctx)) {
        (void)WdfTimerStart(Ctx->RxWatchdog, WDF_REL_TIMEOUT_IN_MS(DelayMs));
    }
    WdfSpinLockRelease(Ctx->DiagLock);
}

static VOID EvtRxWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfWorkItemGetParentObject(WorkItem));

    if (!UkeBtReady(ctx)) {
        return;
    }

    WdfWaitLockAcquire(ctx->TxLock, NULL);
    if (UkeBtReady(ctx)) {
        BOOLEAN watchdog = (BOOLEAN)(InterlockedExchange(&ctx->RxWatchdogDue, 0) != 0);
        if (ctx->RxInterrupt != NULL) {
            ULONG received = UkeBtDrainRuntimeIrq(ctx, watchdog);
            if (watchdog) {
                BOOLEAN healthy = ctx->RxIrqLive != 0 && ctx->RxPollFallback == 0 &&
                                  ctx->RxRecoveryPending == 0 && !ctx->RxWatchdogState.SawPending;
                BOOLEAN activity = received != 0U || UkeBtIrqRxPending(ctx) ||
                                   ctx->H4Parser.State != UkeBtH4Type ||
                                   ctx->EventListCount != 0 || ctx->AclListCount != 0;
                UkeBtArmRxWatchdog(ctx, UkeBtRxWatchdogDelay(&ctx->Ibs, healthy, activity));
            }
        } else {
            (void)UkeBtUartDrainRx(ctx);
        }
    }
    WdfWaitLockRelease(ctx->TxLock);

    if (UkeBtReady(ctx)) {
        UkeBtDispatchPendingReads(ctx);
    }
}

static VOID EvtRxWatchdog(_In_ WDFTIMER Timer)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfTimerGetParentObject(Timer));
    if (UkeBtReady(ctx)) {
        InterlockedExchange(&ctx->RxWatchdogDue, 1);
        WdfWorkItemEnqueue(ctx->RxWorkItem);
    }
}

static EXT_CALLBACK UkeBtHrRxTimerCb;

static VOID UkeBtHrRxTimerCb(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    PUKE_BT_CTX ctx = (PUKE_BT_CTX)Context;
    UNREFERENCED_PARAMETER(Timer);

    if (ctx == NULL || ctx->SeBase == NULL || !UkeBtReady(ctx) ||
        (ctx->RxInterrupt != NULL && ctx->RxPollFallback == 0)) {
        return;
    }

    if (UkeUartDecodeRxFifoBytes(UkeSeRead32(ctx, UKE_GENI_RX_FIFO_STATUS)) != 0U) {
        if (ctx->RxWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->RxWorkItem);
        }
    }
}

static VOID EvtDiagWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfWorkItemGetParentObject(WorkItem));
    UKE_BT_RX_SNAPSHOT snapshot;
    UKE_BT_IBS_STATE ibs;
    ULONG syncDrops;
    ULONG ibsIgnored;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    if (InterlockedCompareExchange(&ctx->DiagPublishing, 1, 0) != 0) {
        UkeBtMarkDiagDirty(ctx);
        return;
    }
    WdfWaitLockAcquire(ctx->TxLock, NULL);
    snapshot = ctx->LastRxSnapshot;
    ibs = ctx->Ibs;
    syncDrops = ctx->H4Parser.SyncDrops;
    ibsIgnored = ctx->H4Parser.IbsIgnored;
    WdfWaitLockRelease(ctx->TxLock);
    UkeBtWriteParamDword(L"BtRxInterruptMode", ctx->RxInterrupt != NULL ? 1U : 0U);
    UkeBtWriteParamDword(L"BtTxBytes", (ULONG)ctx->TxBytesTotal);
    UkeBtWriteParamDword(L"BtRxBytes", (ULONG)ctx->RxBytesTotal);
    UkeBtWriteParamDword(L"BtCmdWrites", (ULONG)ctx->CmdWriteCount);
    UkeBtWriteParamDword(L"BtAclWrites", (ULONG)ctx->AclWriteCount);
    UkeBtWriteParamDword(L"BtEvtCompletes", (ULONG)ctx->EvtCompleteCount);
    UkeBtWriteParamDword(L"BtAclCompletes", (ULONG)ctx->AclCompleteCount);
    UkeBtWriteParamDword(L"BtRxDrops", (ULONG)ctx->RxDrops);
    UkeBtWriteParamDword(L"BtSyncDrops", syncDrops);
    UkeBtWriteParamDword(L"BtIbsIgnored", ibsIgnored);
    UkeBtWriteParamDword(L"BtIbsWakeAckSent", (ULONG)ctx->IbsWakeAckSent);
    UkeBtWriteParamDword(L"BtIbsSleepIndRx", (ULONG)ctx->IbsSleepIndRx);
    UkeBtWriteParamDword(L"BtIbsHostWakeSent", (ULONG)ctx->IbsHostWakeSent);
    UkeBtWriteParamDword(L"BtIbsWakeTimeouts", (ULONG)ctx->IbsWakeTimeouts);
    UkeBtWriteParamDword(L"BtIbsHostTxState", (ULONG)ibs.HostTx);
    UkeBtWriteParamDword(L"BtIbsPeerTxAwake", (ULONG)ibs.PeerTxAwake);
    UkeBtWriteParamDword(L"BtRxIrqCount", (ULONG)ctx->RxIrqCount);
    UkeBtWriteParamDword(L"BtRxIsrEntries", (ULONG)ctx->RxIsrEntries);
    UkeBtWriteParamDword(L"BtRxIsrFalseCount", (ULONG)ctx->RxIsrFalseCount);
    UkeBtWriteParamDword(L"BtRxPollFallback", (ULONG)ctx->RxPollFallback);
    UkeBtWriteParamDword(L"BtRxWatchdogKicks", (ULONG)ctx->RxWatchdogKicks);
    UkeBtWriteParamDword(L"BtRxFifoWrErrs", (ULONG)ctx->RxFifoWrErrs);
    UkeBtWriteParamDword(L"BtRxSeqRecoveries", (ULONG)ctx->RxSeqRecoveries);
    UkeBtWriteParamDword(L"BtLastGeniStatus", snapshot.GeniStatus);
    UkeBtWriteParamDword(L"BtLastSIrqStatus", snapshot.SIrqStatus);
    UkeBtWriteParamDword(L"BtLastSIrqEn", snapshot.SIrqEn);
    UkeBtWriteParamDword(L"BtLastSeIrqEn", snapshot.SeIrqEn);
    UkeBtWriteParamDword(L"BtLastMIrqStatus", snapshot.MIrqStatus);
    UkeBtWriteParamDword(L"BtLastMIrqEn", snapshot.MIrqEn);
    UkeBtWriteParamDword(L"BtLastRxFifoStatus", snapshot.FifoStatus);
    UkeBtWriteParamDword(L"BtLastGeniIos", snapshot.GeniIos);
    UkeBtWriteParamDword(L"BtIoctlGetVer", (ULONG)ctx->IoctlGetVerCount);
    UkeBtWriteParamDword(L"BtIoctlSetVer", (ULONG)ctx->IoctlSetVerCount);
    UkeBtWriteParamDword(L"BtIoctlCaps", (ULONG)ctx->IoctlCapsCount);
    UkeBtWriteParamDword(L"BtIoctlRead", (ULONG)ctx->IoctlReadCount);
    UkeBtWriteParamDword(L"BtIoctlWrite", (ULONG)ctx->IoctlWriteCount);
    UkeBtWriteParamDword(L"BtIoctlOther", (ULONG)ctx->IoctlOtherCount);
    UkeBtWriteParamDword(L"BtLastIoctlCode", ctx->LastIoctlCode);
    UkeBtWriteParamDword(L"BtLastIoctlSt", ctx->LastIoctlStatus);
    InterlockedExchange(&ctx->DiagPublishing, 0);
}

static VOID EvtDiagTimer(_In_ WDFTIMER Timer)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(WdfTimerGetParentObject(Timer));
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedExchange(&ctx->DiagDirty, 0) != 0 &&
        ctx->DiagWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->DiagWorkItem);
    }
}

static VOID UkeBtUnmapAll(_In_ PUKE_BT_CTX Ctx)
{
    if (Ctx->GccHaltDistinct && Ctx->GccHaltPage != NULL) {
        MmUnmapIoSpace(Ctx->GccHaltPage, 0x1000U);
    }
    Ctx->GccHaltPage = NULL;
    Ctx->GccHaltDistinct = FALSE;
    if (Ctx->GccRcgPage != NULL)  { MmUnmapIoSpace(Ctx->GccRcgPage, 0x1000U);  Ctx->GccRcgPage = NULL; }
    if (Ctx->GccWrapPage != NULL) { MmUnmapIoSpace(Ctx->GccWrapPage, 0x1000U); Ctx->GccWrapPage = NULL; }
    if (Ctx->SeBase != NULL)      { MmUnmapIoSpace((PVOID)Ctx->SeBase, UKE_UART_SE_SPAN); Ctx->SeBase = NULL; }
}

static VOID UkeBtFreeQueuedPackets(_In_ PUKE_BT_CTX Ctx)
{
    WdfSpinLockAcquire(Ctx->RxLock);
    while (!IsListEmpty(&Ctx->EventList)) {
        PLIST_ENTRY le = RemoveHeadList(&Ctx->EventList);
        PUKE_BT_PKT_ENTRY e = CONTAINING_RECORD(le, UKE_BT_PKT_ENTRY, ListEntry);
        InterlockedDecrement(&Ctx->EventListCount);
        ExFreePoolWithTag(e, UKE_BT_POOL_TAG);
    }
    while (!IsListEmpty(&Ctx->AclList)) {
        PLIST_ENTRY le = RemoveHeadList(&Ctx->AclList);
        PUKE_BT_PKT_ENTRY e = CONTAINING_RECORD(le, UKE_BT_PKT_ENTRY, ListEntry);
        InterlockedDecrement(&Ctx->AclListCount);
        ExFreePoolWithTag(e, UKE_BT_POOL_TAG);
    }
    WdfSpinLockRelease(Ctx->RxLock);
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    PHYSICAL_ADDRESS pa;
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (!UkeUartLookupConfig(UKE_UART_BT_BASE_PHYS, &ctx->HwCfg) ||
        !UkeUartGetWrapClockSpec(UKE_UART_BT_BASE_PHYS, &ctx->WrapSpec)) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    pa.QuadPart = (LONGLONG)UKE_UART_BT_BASE_PHYS;
    ctx->SeBase = (volatile ULONG *)MmMapIoSpaceEx(pa, UKE_UART_SE_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    ctx->GccWrapPage = UkeMapPage(UKE_GCC_PHYS_BASE + (uke_u64)ctx->WrapSpec.CoreCbcrOffset);
    ctx->GccRcgPage  = UkeMapPage(UKE_GCC_PHYS_BASE + (uke_u64)ctx->HwCfg.SeCmdRcgrOffset);
    if ((ctx->HwCfg.SeBranchHaltOffset & ~0xFFFU) == (ctx->HwCfg.SeCmdRcgrOffset & ~0xFFFU)) {
        ctx->GccHaltPage = ctx->GccRcgPage;
        ctx->GccHaltDistinct = FALSE;
    } else {
        ctx->GccHaltPage = UkeMapPage(UKE_GCC_PHYS_BASE + (uke_u64)ctx->HwCfg.SeBranchHaltOffset);
        ctx->GccHaltDistinct = TRUE;
    }

    if (ctx->SeBase == NULL || ctx->GccWrapPage == NULL ||
        ctx->GccRcgPage == NULL || ctx->GccHaltPage == NULL) {
        UkeBtUnmapAll(ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    {
        NTSTATUS arbSt = UkeArbClientConnectWithRetry(&ctx->Arb, &GUID_UKE_ARB_CLIENT_BT, "uke-bt", 5000U);
        if (!NT_SUCCESS(arbSt)) {
            UkeBtUnmapAll(ctx);
            return arbSt;
        }
    }



    return STATUS_SUCCESS;
}

static uke_bt_s32 UkeBtTryRadioStart(void *Context)
{
    return (uke_bt_s32)UkeBtInitializeRadio((PUKE_BT_CTX)Context);
}

static void UkeBtResetRadio(void *Context)
{
    PUKE_BT_CTX ctx = (PUKE_BT_CTX)Context;
    InterlockedExchange(&ctx->RadioReady, 0);
    if (ctx->SeBase != NULL) {
        UkeBtUartStopCmds(ctx);
    }
    UkeBtTlmmWritePin(UKE_BT_GPIO_BT_EN, (1U << 9), TRUE, 0U);
    UkeBtH4ParserResetFrame(&ctx->H4Parser);
    ctx->Ibs.HostTx = UkeBtIbsHostAsleep;
    ctx->Ibs.PeerTxAwake = FALSE;
    ctx->SyncWaitActive = FALSE;
    ctx->SyncGotEvt = FALSE;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    NTSTATUS status;
    UNREFERENCED_PARAMETER(PreviousState);

    if (ctx->HrRxTimer == NULL) {
        ctx->HrRxTimer = ExAllocateTimer(UkeBtHrRxTimerCb, ctx, EX_TIMER_HIGH_RESOLUTION);
        if (ctx->HrRxTimer == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    InterlockedExchange(&ctx->RxIrqLive, 0);
    InterlockedExchange(&ctx->RxWrite, 0);
    InterlockedExchange(&ctx->RxRead, 0);
    InterlockedExchange(&ctx->RxIrqMasked, 0);
    InterlockedExchange(&ctx->RxRearmAfterDpc, 0);
    InterlockedExchange(&ctx->RxPollFallback, 0);
    InterlockedExchange(&ctx->RxRecoveryPending, 0);
    InterlockedExchange(&ctx->RxWatchdogDue, 0);
    ctx->RxRecoveryRetryAt = 0;
    ctx->RxFaultRecorded = FALSE;
    RtlZeroMemory(&ctx->RxWatchdogState, sizeof(ctx->RxWatchdogState));
    status = (NTSTATUS)UkeBtStartRadio(ctx, UkeBtTryRadioStart, UkeBtResetRadio);
    if (NT_SUCCESS(status) && ctx->ChildPdo == NULL) {
        status = UkeBtCreateBthMiniPdo(ctx);
        if (!NT_SUCCESS(status)) {
            UkeBtResetRadio(ctx);
        }
    }
    if (!NT_SUCCESS(status)) {
        ctx->LastError = (ULONG)status;
        UkeBtWriteParamDword(L"BtLastError", ctx->LastError);
        return status;
    }
    InterlockedExchange(&ctx->RadioReady, 1);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0EntryPostInterruptsEnabled(
    _In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    InterlockedExchange(&ctx->DeviceReady, 1);
    UkeBtMarkDiagDirty(ctx);
    if (ctx->WriteQueue != NULL)     WdfIoQueueStart(ctx->WriteQueue);
    if (ctx->ReadEventQueue != NULL) WdfIoQueueStart(ctx->ReadEventQueue);
    if (ctx->ReadDataQueue != NULL)  WdfIoQueueStart(ctx->ReadDataQueue);
    if (ctx->RxInterrupt != NULL) {
        WdfWorkItemEnqueue(ctx->RxWorkItem);
        UkeBtArmRxWatchdog(ctx, UKE_BT_RX_WATCHDOG_MS);
    }
    if (!UkeBtRxUsesIrq(ctx->RxInterrupt != NULL) && UkeBtReady(ctx)) {
        UkeBtStartFallbackTimer(ctx);
    }
    return STATUS_SUCCESS;
}

static VOID UkeBtDeleteFallbackTimer(_In_ PUKE_BT_CTX Ctx)
{
    if (Ctx->HrRxTimer != NULL) {
        EXT_DELETE_PARAMETERS params;
        ExInitializeDeleteTimerParameters(&params);
        (void)ExDeleteTimer(Ctx->HrRxTimer, TRUE, TRUE, &params);
        Ctx->HrRxTimer = NULL;
    }
}

static NTSTATUS EvtDeviceD0ExitPreInterruptsDisabled(
    _In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    WdfSpinLockAcquire(ctx->DiagLock);
    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->DiagDirty, 0);
    WdfSpinLockRelease(ctx->DiagLock);
    if (ctx->RxWatchdog != NULL) {
        WdfTimerStop(ctx->RxWatchdog, TRUE);
    }
    /* Every runtime interrupt synchronization runs inside this lock and checks DeviceReady. */
    WdfWaitLockAcquire(ctx->TxLock, NULL);
    UkeBtDeleteFallbackTimer(ctx);
    WdfWaitLockRelease(ctx->TxLock);
    if (ctx->WriteQueue != NULL) {
        WdfIoQueuePurgeSynchronously(ctx->WriteQueue);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&ctx->RadioReady, 0);
    if (ctx->RxInterrupt != NULL) {
        KeFlushQueuedDpcs();
    }
    if (ctx->DiagTimer != NULL) {
        WdfTimerStop(ctx->DiagTimer, TRUE);
    }
    if (ctx->RxWorkItem != NULL) {
        WdfWorkItemFlush(ctx->RxWorkItem);
    }
    if (ctx->TxWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TxWorkItem);
    }
    if (ctx->DiagWorkItem != NULL) {
        WdfWorkItemFlush(ctx->DiagWorkItem);
    }
    if (ctx->ReadEventQueue != NULL) WdfIoQueuePurgeSynchronously(ctx->ReadEventQueue);
    if (ctx->ReadDataQueue != NULL)  WdfIoQueuePurgeSynchronously(ctx->ReadDataQueue);
    UkeBtFreeQueuedPackets(ctx);
    if (ctx->SeBase != NULL) {
        /* Only send pre-shutdown if CTS is clear; never block D0Exit waiting on sleeping controller */
        if ((UkeSeRead32(ctx, UKE_GENI_IOS) & UKE_GENI_IOS_CTS_N) == 0U) {
            uke_bt_u8 wire[8];
            uke_bt_u32 wlen = UkeBtBuildPreShutdownCmd(wire, sizeof(wire));
            (void)UkeBtUartWriteSync(ctx, wire, wlen);
            UkeBtSleepMs(10U);
        }
    }
    /* Power down BT_EN without dropping shared Wi-Fi rails. */
    UkeBtResetRadio(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_BT_CTX ctx = UkeBtGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->RadioReady, 0);
    if (ctx->RxWatchdog != NULL) {
        WdfTimerStop(ctx->RxWatchdog, TRUE);
    }
    WdfWaitLockAcquire(ctx->TxLock, NULL);
    UkeBtDeleteFallbackTimer(ctx);
    WdfWaitLockRelease(ctx->TxLock);
    if (ctx->DiagTimer != NULL) {
        WdfTimerStop(ctx->DiagTimer, TRUE);
    }
    if (ctx->RxWorkItem != NULL) {
        WdfWorkItemFlush(ctx->RxWorkItem);
    }
    if (ctx->TxWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TxWorkItem);
    }
    if (ctx->DiagWorkItem != NULL) {
        WdfWorkItemFlush(ctx->DiagWorkItem);
    }
    UkeBtFreeQueuedPackets(ctx);
    UkeBtUnmapAll(ctx);
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDF_WORKITEM_CONFIG wiCfg;
    WDF_TIMER_CONFIG tCfg;
    PNP_BUS_INFORMATION busInfo;
    WDFDEVICE device;
    PUKE_BT_CTX ctx;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_BUS_EXTENDER);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry         = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit          = EvtDeviceD0Exit;
    pnpCfg.EvtDeviceD0EntryPostInterruptsEnabled = EvtDeviceD0EntryPostInterruptsEnabled;
    pnpCfg.EvtDeviceD0ExitPreInterruptsDisabled = EvtDeviceD0ExitPreInterruptsDisabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_BT_CTX);
    st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    ctx = UkeBtGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    InitializeListHead(&ctx->EventList);
    InitializeListHead(&ctx->AclList);

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    {
        WDF_INTERRUPT_CONFIG irqCfg;
        WDF_INTERRUPT_CONFIG_INIT(&irqCfg, UkeBtEvtRxIsr, UkeBtEvtRxDpc);
        irqCfg.EvtInterruptEnable  = UkeBtEvtRxEnable;
        irqCfg.EvtInterruptDisable = UkeBtEvtRxDisable;
        st = WdfInterruptCreate(device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->RxInterrupt);
        if (!NT_SUCCESS(st)) {
            ctx->RxInterrupt = NULL;
        }
    }
    st = WdfSpinLockCreate(&attrs, &ctx->RxLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&attrs, &ctx->DiagLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfWaitLockCreate(&attrs, &ctx->TxLock);
    if (!NT_SUCCESS(st)) return st;

    /* Default parallel non-power-managed queue for BTHX control & READ_HCI */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtFdoIoDeviceControl;
    st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) return st;

    /* Sequential PASSIVE_LEVEL queue for WRITE_HCI UART TX */
    WDF_IO_QUEUE_CONFIG_INIT(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtWriteQueueIoControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    attrs.ParentObject = device;
    st = WdfIoQueueCreate(device, &qCfg, &attrs, &ctx->WriteQueue);
    if (!NT_SUCCESS(st)) return st;

    /* Manual queues for pending BthMini READ_HCI (Event & ACL) requests */
    WDF_IO_QUEUE_CONFIG_INIT(&qCfg, WdfIoQueueDispatchManual);
    qCfg.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->ReadEventQueue);
    if (!NT_SUCCESS(st)) return st;
    st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->ReadDataQueue);
    if (!NT_SUCCESS(st)) return st;

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtRxWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->RxWorkItem);
    if (!NT_SUCCESS(st)) return st;

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtTxWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->TxWorkItem);
    if (!NT_SUCCESS(st)) return st;

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtDiagWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    st = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->DiagWorkItem);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tCfg, EvtDiagTimer);
    tCfg.AutomaticSerialization = FALSE;
    st = WdfTimerCreate(&tCfg, &attrs, &ctx->DiagTimer);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tCfg, EvtRxWatchdog);
    tCfg.AutomaticSerialization = FALSE;
    st = WdfTimerCreate(&tCfg, &attrs, &ctx->RxWatchdog);
    if (!NT_SUCCESS(st)) return st;

    busInfo.BusTypeGuid = GUID_BUS_TYPE_SERENUM;
    busInfo.LegacyBusType = PNPBus;
    busInfo.BusNumber = 0;
    WdfDeviceSetBusInformationForChildren(device, &busInfo);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    UkeBtInitTelemetryPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
