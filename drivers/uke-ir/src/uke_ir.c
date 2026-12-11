// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#pragma warning(pop)

#include "uke_ir_proto.h"
#include "../../common/tier3_km/uke_km_arb_client.h"

/* {554B4502-4952-0000-0000-000000000003} */
static const GUID GUID_UKE_ARB_CLIENT_IR = {
    0x554B4502U, 0x4952U, 0x0000U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x03U }
};

#define UKE_IR_POOL_TAG             'rIKU'
#define UKE_IR_QUP0_SE1_PHYS        0x00A84000ULL
#define UKE_IR_SE_SPAN              0x4000U
#define UKE_IR_GCC_BASE             0x00100000ULL
#define UKE_IR_TLMM_BASE            0x0F100000ULL

/* Verified from gcc-cliffs.ko & uke-cliffs7-board.dts */
#define UKE_IR_GCC_VOTE_OFF         0x52008U
#define UKE_IR_GCC_VOTE_MASK        ((1U << 18) | (1U << 19) | (1U << 20) | (1U << 21) | (1U << 23))
#define UKE_IR_GCC_SE1_CBCR_OFF     0x1813CU
#define UKE_IR_GCC_SE1_RCG_OFF      0x18148U

/* GENI SPI SE register offsets (verified against Linux drivers/spi/spi-geni-qcom.c) */
#define GENI_FORCE_DEFAULT_REG      0x0020U
#define GENI_OUTPUT_CTRL            0x0024U
#define GENI_CGC_CTRL               0x0028U
#define GENI_STATUS                 0x0040U
#define GENI_SER_M_CLK_CFG          0x0048U
#define GENI_IF_DISABLE_RO          0x0064U
#define GENI_FW_REV_RO              0x0068U
#define GENI_CLK_SEL                0x007CU
#define SPI_CPHA                    0x0224U
#define SPI_LOOPBACK_CFG            0x022CU
#define SPI_CPOL                    0x0230U
#define SPI_DEMUX_OUTPUT_INV        0x024CU
#define SPI_DEMUX_SEL               0x0250U
#define GENI_BYTE_GRAN              0x0254U
#define GENI_DMA_MODE_EN            0x0258U
#define SPI_TRANS_CFG               0x025CU
#define GENI_TX_PACKING_CFG0        0x0260U
#define GENI_TX_PACKING_CFG1        0x0264U
#define SPI_WORD_LEN                0x0268U
#define SPI_TX_TRANS_LEN            0x026CU
#define SPI_RX_TRANS_LEN            0x0270U
#define GENI_M_CMD0                 0x0600U
#define GENI_M_CMD_CTRL             0x0604U
#define GENI_M_IRQ_STATUS           0x0610U
#define GENI_M_IRQ_EN               0x0614U
#define GENI_M_IRQ_CLEAR            0x0618U
#define GENI_S_IRQ_CLEAR            0x0648U
#define GENI_TX_FIFO0               0x0700U
#define GENI_TX_FIFO_STATUS         0x0800U
#define GENI_TX_WATERMARK           0x080CU
#define GENI_GSI_EVENT_EN           0x0E18U
#define GENI_SE_IRQ_EN              0x0E1CU
#define GENI_HW_PARAM_0             0x0E24U
#define GENI_DMA_GENERAL_CFG        0x0E30U

typedef struct _UKE_IR_CTX {
    WDFDEVICE       Device;
    WDFWAITLOCK     Lock;
    volatile UINT8 *SeBase;
    UINT32          ClocksReady;
    UINT32          EngineProto;
    UINT32          TxCount;
    UINT32          LastWords;
    UINT32          LastError;
    UINT16         *WordBuf;
    UKE_ARB_CLIENT_SESSION Arb;
} UKE_IR_CTX, *PUKE_IR_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_IR_CTX, UkeIrGetCtx);

static WCHAR g_IrSvcPathBuf[260];
static UNICODE_STRING g_IrSvcPath = { 0, 0, NULL };

static VOID IrWriteDword(_In_ PCWSTR Name, _In_ ULONG Val)
{
    OBJECT_ATTRIBUTES oaSvc, oaP;
    HANDLE hSvc = NULL, hP = NULL;
    UNICODE_STRING sub, vn;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_IrSvcPath.Length == 0) return;
    InitializeObjectAttributes(&oaSvc, &g_IrSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hSvc, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc))) return;
    RtlInitUnicodeString(&sub, L"Parameters");
    InitializeObjectAttributes(&oaP, &sub, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, hSvc, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hP, KEY_SET_VALUE, &oaP, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&vn, Name);
        (void)ZwSetValueKey(hP, &vn, 0, REG_DWORD, &Val, sizeof(Val));
        ZwClose(hP);
    }
    ZwClose(hSvc);
}

static NTSTATUS MapRd32(UINT64 Phys, UINT32 *Out)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    pa.QuadPart = (LONGLONG)(Phys & ~0xFFFULL);
    va = MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    *Out = READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + (Phys & 0xFFFULL)));
    MmUnmapIoSpace(va, 0x1000U);
    return STATUS_SUCCESS;
}

static NTSTATUS MapMod32(UINT64 Phys, UINT32 Clr, UINT32 Set)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    UINT32 v;
    pa.QuadPart = (LONGLONG)(Phys & ~0xFFFULL);
    va = MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    v = READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + (Phys & 0xFFFULL)));
    v = (v & ~Clr) | Set;
    WRITE_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + (Phys & 0xFFFULL)), v);
    (void)READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + (Phys & 0xFFFULL)));
    MmUnmapIoSpace(va, 0x1000U);
    return STATUS_SUCCESS;
}

static UINT32 SeRd(_In_ PUKE_IR_CTX Ctx, _In_ UINT32 Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SeBase + Off));
}

static VOID SeWr(_In_ PUKE_IR_CTX Ctx, _In_ UINT32 Off, _In_ UINT32 Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SeBase + Off), Val);
}

static NTSTATUS UkeIrInitHardware(_Inout_ PUKE_IR_CTX Ctx)
{
    PHYSICAL_ADDRESS pa;
    UINT32 tries, cbcr = 0U, dfs = 0U, pin;
    NTSTATUS st;

    (void)MapRd32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_RCG_OFF + 0x14ULL, &dfs);
    if ((dfs & 1U) == 0U) {
        (void)MapMod32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_RCG_OFF + 4ULL, 0xFFFFFFFFU, 0U);
        (void)MapMod32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_RCG_OFF, 0U, 1U);
        for (tries = 0U; tries < 40U; ++tries) {
            UINT32 cmd = 0U;
            (void)MapRd32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_RCG_OFF, &cmd);
            if ((cmd & 1U) == 0U) break;
            KeStallExecutionProcessor(25U);
        }
    }
    st = UkeArbClientConnectWithRetry(&Ctx->Arb, &GUID_UKE_ARB_CLIENT_IR, "uke-ir", 5000U);
    if (!NT_SUCCESS(st)) return st;

    st = UkeArbClkVoteByGccOffset(&Ctx->Arb, UKE_IR_GCC_VOTE_OFF, UKE_IR_GCC_VOTE_MASK, TRUE);
    if (!NT_SUCCESS(st)) return st;

    for (tries = 0U; tries < 200U; ++tries) {
        (void)MapRd32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_CBCR_OFF, &cbcr);
        if ((cbcr & 0x80000000U) == 0U) {
            Ctx->ClocksReady = 1U;
            break;
        }
        KeStallExecutionProcessor(50U);
    }
    if (!Ctx->ClocksReady) return STATUS_IO_TIMEOUT;

    /* Configure GPIO 4..7 = qup0_se1_l0..l3 (func 1, 6mA driveIdx=2, bias-disable) */
    for (pin = 4U; pin <= 7U; ++pin) {
        UINT64 addr = UKE_IR_TLMM_BASE + ((UINT64)pin * 0x1000ULL);
        UINT32 ctl = 0U;
        if (NT_SUCCESS(MapRd32(addr, &ctl))) {
            ctl &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6) | (1U << 9));
            ctl |= (1U << 2) | (2U << 6);
            if ((ctl & (1U << 11)) != 0U) ctl |= (1U << 12);
            (void)MapMod32(addr, 0xFFFFFFFFU, ctl);
        }
    }

    pa.QuadPart = (LONGLONG)UKE_IR_QUP0_SE1_PHYS;
    Ctx->SeBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_IR_SE_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->SeBase == NULL) return STATUS_INSUFFICIENT_RESOURCES;

    Ctx->EngineProto = (SeRd(Ctx, GENI_FW_REV_RO) >> 8U) & 0xFFU;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeIrTransmitSpiWords(_Inout_ PUKE_IR_CTX Ctx, _In_reads_(WordCount) const UINT16 *Words, _In_ UINT32 WordCount, _In_ UINT32 CarrierHz)
{
    UINT32 spiHz = CarrierHz * UKE_IR_BITS_PER_PULSE;
    UINT32 div = (19200000U + spiHz - 1U) / spiHz;
    UINT32 idx = 0U;
    ULONGLONG deadline;

    if (Ctx->SeBase == NULL || !Ctx->ClocksReady || WordCount == 0U) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (div == 0U) div = 1U;
    if (div > 0xFFFU) div = 0xFFFU;

    SeWr(Ctx, GENI_SE_IRQ_EN, 0U);
    SeWr(Ctx, GENI_GSI_EVENT_EN, 0U);
    SeWr(Ctx, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    SeWr(Ctx, GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    SeWr(Ctx, GENI_CGC_CTRL, SeRd(Ctx, GENI_CGC_CTRL) | 0x7FU);
    SeWr(Ctx, GENI_DMA_GENERAL_CFG, SeRd(Ctx, GENI_DMA_GENERAL_CFG) | 0x0FU);
    SeWr(Ctx, GENI_DMA_MODE_EN, 0U);
    SeWr(Ctx, GENI_OUTPUT_CTRL, 0x7FU);
    SeWr(Ctx, GENI_FORCE_DEFAULT_REG, 1U);
    SeWr(Ctx, GENI_M_IRQ_EN, 0x7FU | (1U << 30U));
    SeWr(Ctx, GENI_CLK_SEL, 0U);
    SeWr(Ctx, GENI_SER_M_CLK_CFG, (div << 4U) | 1U);
    SeWr(Ctx, SPI_CPHA, 0U);
    SeWr(Ctx, SPI_CPOL, 0U);
    SeWr(Ctx, SPI_LOOPBACK_CFG, 0U);
    SeWr(Ctx, SPI_DEMUX_SEL, 0U);
    SeWr(Ctx, SPI_DEMUX_OUTPUT_INV, 0U);
    SeWr(Ctx, SPI_TRANS_CFG, 0U);
    /* 8-bit words, 4 bytes packed per 32-bit FIFO write, MSB-first (matches verified unixnu_GeniSpi.c) */
    {
        UINT32 totalBytes = WordCount * 2U;
        UINT32 byteIdx = 0U;

        SeWr(Ctx, GENI_BYTE_GRAN, 0U);
        SeWr(Ctx, SPI_WORD_LEN, 4U); /* 8 - 4 = 4 */
        SeWr(Ctx, GENI_TX_PACKING_CFG0, 0x0007F8FEU);
        SeWr(Ctx, GENI_TX_PACKING_CFG1, 0x000FFEFEU);
        SeWr(Ctx, SPI_TX_TRANS_LEN, totalBytes);
        SeWr(Ctx, SPI_RX_TRANS_LEN, 0U);
        SeWr(Ctx, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        KeMemoryBarrier();

        IrWriteDword(L"IfDisableRo", SeRd(Ctx, GENI_IF_DISABLE_RO));
        IrWriteDword(L"HwParam0", SeRd(Ctx, GENI_HW_PARAM_0));
        IrWriteDword(L"PreGeniStatus", SeRd(Ctx, GENI_STATUS));

        /* SPI_TX_ONLY = M_CMD 1 */
        SeWr(Ctx, GENI_M_CMD0, (1U << 27U));
        KeMemoryBarrier();

        deadline = (KeQueryInterruptTime() / 10000ULL) + 800ULL;
        {
            UINT32 spinCount = 0U;
            while (byteIdx < totalBytes) {
                UINT32 used = SeRd(Ctx, GENI_TX_FIFO_STATUS) & 0x01FFFFFFU;
                if (used < 15U) {
                    UINT32 fifoWord = 0U;
                    UINT32 j;
                    for (j = 0U; j < 4U && byteIdx < totalBytes; ++j, ++byteIdx) {
                        UINT16 w16 = Words[byteIdx >> 1U];
                        UINT8 b = ((byteIdx & 1U) == 0U) ? (UINT8)(w16 >> 8U) : (UINT8)(w16 & 0xFFU);
                        fifoWord |= ((UINT32)b << (8U * j));
                    }
                    SeWr(Ctx, GENI_TX_FIFO0, fifoWord);
                    spinCount = 0U;
                } else {
                    if ((KeQueryInterruptTime() / 10000ULL) >= deadline) {
                        IrWriteDword(L"TimeoutPhase", 1U);
                        IrWriteDword(L"TimeoutIdx", byteIdx);
                        IrWriteDword(L"TimeoutGeniStatus", SeRd(Ctx, GENI_STATUS));
                        IrWriteDword(L"TimeoutMIrq", SeRd(Ctx, GENI_M_IRQ_STATUS));
                        IrWriteDword(L"TimeoutTxFifo", SeRd(Ctx, GENI_TX_FIFO_STATUS));
                        SeWr(Ctx, GENI_M_CMD_CTRL, (1U << 2U));
                        return STATUS_IO_TIMEOUT;
                    }
                    if (++spinCount > 32U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                        LARGE_INTEGER delay;
                        delay.QuadPart = -10000LL; /* 1 ms yield */
                        KeDelayExecutionThread(KernelMode, FALSE, &delay);
                    } else {
                        KeStallExecutionProcessor(5U);
                    }
                }
            }
        }
        idx = WordCount;
    }

    {
        UINT32 doneSpins = 0U;
        while ((SeRd(Ctx, GENI_M_IRQ_STATUS) & 1U) == 0U) {
            if ((KeQueryInterruptTime() / 10000ULL) >= deadline) {
                IrWriteDword(L"TimeoutPhase", 2U);
                IrWriteDword(L"TimeoutIdx", idx);
                IrWriteDword(L"TimeoutGeniStatus", SeRd(Ctx, GENI_STATUS));
                IrWriteDword(L"TimeoutMIrq", SeRd(Ctx, GENI_M_IRQ_STATUS));
                IrWriteDword(L"TimeoutTxFifo", SeRd(Ctx, GENI_TX_FIFO_STATUS));
                SeWr(Ctx, GENI_M_CMD_CTRL, (1U << 2U));
                return STATUS_IO_TIMEOUT;
            }
            if (++doneSpins > 16U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                LARGE_INTEGER delay;
                delay.QuadPart = -10000LL; /* 1 ms yield */
                KeDelayExecutionThread(KernelMode, FALSE, &delay);
            } else {
                KeStallExecutionProcessor(20U);
            }
        }
    }
    SeWr(Ctx, GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    Ctx->TxCount++;
    Ctx->LastWords = WordCount;
    return STATUS_SUCCESS;
}

static VOID EvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_IR_CTX ctx = UkeIrGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    WdfWaitLockAcquire(ctx->Lock, NULL);
    switch (IoControlCode) {
    case IOCTL_UKE_IR_GET_STATUS: {
        UKE_IR_STATUS *out = NULL;
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) {
            out->ClocksReady = ctx->ClocksReady;
            out->EngineProto = ctx->EngineProto;
            out->TxCount     = ctx->TxCount;
            out->LastWords   = ctx->LastWords;
            out->LastError   = ctx->LastError;
            info = sizeof(*out);
        }
        break;
    }
    case IOCTL_UKE_IR_TX_NEC: {
        UKE_IR_NEC_REQ *req = NULL;
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(st)) {
            UINT32 pulses[70];
            UINT32 carrier = req->CarrierHz ? req->CarrierHz : UKE_IR_DEFAULT_CARRIER_HZ;
            UINT32 duty    = req->DutyPct ? req->DutyPct : UKE_IR_DEFAULT_DUTY_PCT;
            if (carrier < 10000U || carrier > 100000U) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                UINT32 np = UkeIrBuildNecPulses(req->Address, req->Command, pulses, 70U);
                UINT32 nw = UkeIrEncodeSpiWords(pulses, np, carrier, duty, 0U, ctx->WordBuf, UKE_IR_MAX_SPI_WORDS);
                if (nw == 0U) {
                    st = STATUS_INVALID_PARAMETER;
                } else {
                    st = UkeIrTransmitSpiWords(ctx, ctx->WordBuf, nw, carrier);
                    ctx->LastError = (UINT32)st;
                }
            }
        }
        break;
    }
    case IOCTL_UKE_IR_TX_RAW: {
        UKE_IR_RAW_REQ *req = NULL;
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(st)) {
            UINT32 carrier = req->CarrierHz ? req->CarrierHz : UKE_IR_DEFAULT_CARRIER_HZ;
            UINT32 duty    = req->DutyPct ? req->DutyPct : UKE_IR_DEFAULT_DUTY_PCT;
            if (carrier < 10000U || carrier > 100000U) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                UINT32 nw = UkeIrEncodeSpiWords(req->PulsesUs, req->Count, carrier, duty, 0U, ctx->WordBuf, UKE_IR_MAX_SPI_WORDS);
                if (nw == 0U) {
                    st = STATUS_INVALID_PARAMETER;
                } else {
                    st = UkeIrTransmitSpiWords(ctx, ctx->WordBuf, nw, carrier);
                    ctx->LastError = (UINT32)st;
                }
            }
        }
        break;
    }
    default:
        break;
    }
    WdfWaitLockRelease(ctx->Lock);

    IrWriteDword(L"TxCount", ctx->TxCount);
    IrWriteDword(L"LastWords", ctx->LastWords);
    IrWriteDword(L"LastError", ctx->LastError);
    WdfRequestCompleteWithInformation(Request, st, info);
}

static NTSTATUS EvtPrepareHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Trans)
{
    PUKE_IR_CTX ctx = UkeIrGetCtx(Device);
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Trans);

    ctx->WordBuf = (UINT16 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, UKE_IR_MAX_SPI_WORDS * sizeof(UINT16), UKE_IR_POOL_TAG);
    if (ctx->WordBuf == NULL) return STATUS_INSUFFICIENT_RESOURCES;

    st = UkeIrInitHardware(ctx);
    ctx->LastError = (UINT32)st;
    IrWriteDword(L"ClocksReady", ctx->ClocksReady);
    IrWriteDword(L"EngineProto", ctx->EngineProto);
    IrWriteDword(L"LastError", ctx->LastError);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Trans)
{
    PUKE_IR_CTX ctx = UkeIrGetCtx(Device);
    UNREFERENCED_PARAMETER(Trans);
    if (ctx->SeBase != NULL) {
        MmUnmapIoSpace((PVOID)ctx->SeBase, UKE_IR_SE_SPAN);
        ctx->SeBase = NULL;
    }
    if (ctx->WordBuf != NULL) {
        ExFreePoolWithTag(ctx->WordBuf, UKE_IR_POOL_TAG);
        ctx->WordBuf = NULL;
    }
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_IR_CTX ctx = UkeIrGetCtx(Device);
    if (PreviousState != WdfPowerDeviceD0 && ctx->SeBase != NULL && !ctx->ClocksReady) {
        NTSTATUS st = UkeArbClkVoteByGccOffset(&ctx->Arb, UKE_IR_GCC_VOTE_OFF, UKE_IR_GCC_VOTE_MASK, TRUE);
        if (NT_SUCCESS(st)) {
            UINT32 tries, cbcr = 0U;
            for (tries = 0U; tries < 200U; ++tries) {
                (void)MapRd32(UKE_IR_GCC_BASE + UKE_IR_GCC_SE1_CBCR_OFF, &cbcr);
                if ((cbcr & 0x80000000U) == 0U) {
                    ctx->ClocksReady = 1U;
                    break;
                }
                KeStallExecutionProcessor(50U);
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_IR_CTX ctx = UkeIrGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);
    if (ctx->ClocksReady) {
        (void)UkeArbClkVoteByGccOffset(&ctx->Arb, UKE_IR_GCC_VOTE_OFF, UKE_IR_GCC_VOTE_MASK, FALSE);
        ctx->ClocksReady = 0U;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    UNICODE_STRING devName, symName;
    WDFDEVICE dev = NULL;
    PUKE_IR_CTX ctx;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Driver);

    RtlInitUnicodeString(&devName, UKE_IR_DEVICE_NAME_W);
    st = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceInitAssignSDDLString(DeviceInit, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!NT_SUCCESS(st)) return st;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_IR_CTX);
    st = WdfDeviceCreate(&DeviceInit, &attrs, &dev);
    if (!NT_SUCCESS(st)) return st;

    ctx = UkeIrGetCtx(dev);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = dev;
    st = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &ctx->Lock);
    if (!NT_SUCCESS(st)) return st;

    RtlInitUnicodeString(&symName, UKE_IR_SYMLINK_NAME_W);
    st = WdfDeviceCreateSymbolicLink(dev, &symName);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfIoQueueCreate(dev, &qCfg, &attrs, WDF_NO_HANDLE);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    if (RegistryPath != NULL && RegistryPath->Buffer != NULL && RegistryPath->Length < sizeof(g_IrSvcPathBuf) - sizeof(WCHAR)) {
        RtlCopyMemory(g_IrSvcPathBuf, RegistryPath->Buffer, RegistryPath->Length);
        g_IrSvcPathBuf[RegistryPath->Length / sizeof(WCHAR)] = L'\0';
        g_IrSvcPath.Buffer = g_IrSvcPathBuf;
        g_IrSvcPath.Length = RegistryPath->Length;
        g_IrSvcPath.MaximumLength = (USHORT)sizeof(g_IrSvcPathBuf);
    }
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
