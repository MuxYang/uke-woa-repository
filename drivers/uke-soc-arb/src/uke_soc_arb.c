// SPDX-License-Identifier: MIT
/*
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) SoC Resource Arbiter Driver (uke_soc_arb.sys)
 *
 * Lightweight KMDF 1.33 provider for shared SM7675 SoC hardware blocks:
 *   - AOP CmdDb (0x81C60000) + APPS RSC drv-2 (0x17A20000): typed VRM/ARC/BCM (ADR-004)
 *   - apps_smmu (0x15000000): 7-invariant CB/SMR allocator + DMA quarantine (ADR-005/006)
 *   - GCC APCS Votes (0x00152000): refcounted Vote1/Vote2/PLL spinlock RMW (H8/CLK-1)
 *   - AOSS QMP Mailbox (0x0C300000) + IPCC (0x00406000): serialized JSON TX (H6)
 *   - TCSR HW Spinlock 3 (0x01F43000): serialized APPS host lock (H5)
 *
 * Strictly zero reverse dependencies (ntoskrnl + hal + wdf only).
 * uke-ufs NEVER depends on uke-soc-arb.sys (ADR-003).
 */

#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <uke/soc_arb_if.h>
#include "uke_soc_arb_hw.h"
#include "uke_soc_arb_sleep_if.h"
#include "../../common/tier1_proto/uke_rpmh_agg.h"
#include "../../common/tier1_proto/uke_smmu_alloc.h"
#include "../../common/tier1_proto/uke_clk_agg.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeSocArbTrace, "UkeWoA.SocArb", UKE_ETW_GUID_SOC_ARB);

#define UKE_ARB_POOL_TAG 'brAU'

typedef struct _UKE_ARB_CLIENT_SLOT {
    BOOLEAN Active;
    GUID    ClientGuid;
    CHAR    Name[32];
} UKE_ARB_CLIENT_SLOT;

typedef struct _UKE_ARB_DEV_CTX {
    WDFDEVICE            Device;
    volatile UINT8      *CmdDbVa;
    volatile UINT8      *RscVa;
    volatile UINT8      *SmmuVa;
    UINT32               SmmuGrSize;
    volatile UINT8      *SmmuCbVa[UKE_SMMU_MAX_CBS];
    volatile UINT8      *GccVoteVa;
    volatile UINT8      *QmpVa;
    volatile UINT8      *IpccVa;
    volatile UINT8      *Tcsr3Va;
    UINT32               SmmuPageSize;
    UINT32               SmmuCbBaseOff;
    UINT32               CmdDbVrmBound;
    UINT32               CmdDbArcBound;
    UINT32               CmdDbBcmBound;

    /* Strict lock hierarchy: QmpLock(1) -> RscLock(2) -> SmmuLock(3) -> ClkLock(4) -> Tcsr3Lock(5) */
    KMUTEX               QmpLock;
    KMUTEX               RscLock;
    KMUTEX               SmmuLock;
    KSPIN_LOCK           ClkLock;
    KSPIN_LOCK           Tcsr3Lock;
    KMUTEX               ClientTableLock;

    UKE_RPMH_AGG         RpmhAgg;
    UKE_ARB_SLEEP_TCS    SleepSet;
    ULONG                EnableSleepSetVotes;
    ULONG                SleepSetArmCount;
    ULONG                SleepSetClearCount;
    ULONG                SleepSetErrorCount;
    ULONG                SleepSetVoteCount;
    UKE_SMMU_ALLOC       SmmuAlloc;
    UKE_CLK_AGG          ClkAgg;
    UKE_ARB_CLIENT_SLOT  Clients[UKE_RPMH_MAX_CLIENTS];

    LONG                 ActiveClients;
    LONG                 InterfaceRefCount;
    LONG                 QmpMsgCount;
    LONG                 Tcsr3AcquireCount;
    EX_RUNDOWN_REF       HwRundown;
    BOOLEAN              HwReady;
    BOOLEAN              SleepIoReady;
} UKE_ARB_DEV_CTX, *PUKE_ARB_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_ARB_DEV_CTX, UkeArbGetCtx)

static NTSTATUS MapStatusToNt(UKE_STATUS st)
{
    switch (st) {
    case UKE_STATUS_OK:             return STATUS_SUCCESS;
    case UKE_STATUS_INVALID_PARAM:  return STATUS_INVALID_PARAMETER;
    case UKE_STATUS_NOT_FOUND:      return STATUS_OBJECT_NAME_NOT_FOUND;
    case UKE_STATUS_ALREADY_EXISTS: return STATUS_OBJECT_NAME_COLLISION;
    case UKE_STATUS_NO_RESOURCES:   return STATUS_INSUFFICIENT_RESOURCES;
    case UKE_STATUS_BUSY:           return STATUS_DEVICE_BUSY;
    case UKE_STATUS_TIMEOUT:        return STATUS_IO_TIMEOUT;
    case UKE_STATUS_NOT_SUPPORTED:  return STATUS_NOT_SUPPORTED;
    case UKE_STATUS_ACCESS_DENIED:  return STATUS_ACCESS_DENIED;
    case UKE_STATUS_INCOMPATIBLE:   return STATUS_CONFLICTING_ADDRESSES;
    case UKE_STATUS_QUARANTINED:    return STATUS_DEVICE_DOES_NOT_EXIST;
    case UKE_STATUS_OUT_OF_RANGE:   return STATUS_INVALID_PARAMETER;
    case UKE_STATUS_NOT_READY:      return STATUS_DEVICE_NOT_READY;
    default:                        return STATUS_UNSUCCESSFUL;
    }
}

/* ==================== MMIO Ops Callbacks ==================== */

static uke_u32 KmRead32(void *base, uke_u32 off)
{
    return (uke_u32)READ_REGISTER_ULONG((volatile ULONG *)(((volatile UINT8 *)base) + off));
}

static void KmWrite32(void *base, uke_u32 off, uke_u32 val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(((volatile UINT8 *)base) + off), (ULONG)val);
}

static void KmDelayUs(void *ctx, uke_u32 us)
{
    UNREFERENCED_PARAMETER(ctx);
    if (us >= 2000U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER delay;
        delay.QuadPart = -((LONGLONG)us * 10LL);
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        return;
    }
    KeStallExecutionProcessor((ULONG)us);
}

static void KmBarrier(void *ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeMemoryBarrier();
}

static UKE_ARB_MMIO_OPS ArbRscOps(PUKE_ARB_DEV_CTX Dev)
{
    UKE_ARB_MMIO_OPS ops = { (void *)Dev->RscVa, KmRead32, KmWrite32, KmDelayUs, KmBarrier };
    return ops;
}

static UKE_STATUS ArbClearSleepSetLocked(PUKE_ARB_DEV_CTX Dev, const UKE_ARB_MMIO_OPS *Ops)
{
    UKE_STATUS st;
    if (Dev->SleepSet.SleepMask == 0U && Dev->SleepSet.WakeMask == 0U) {
        return UKE_STATUS_OK;
    }
    st = UkeArbRscClearSleepSet(Ops, &Dev->SleepSet);
    if (st == UKE_STATUS_OK) {
        ++Dev->SleepSetClearCount;
        Dev->SleepSetVoteCount = 0U;
    }
    return st;
}

static UKE_STATUS ArbRpmhEmitBatch(void *ctx, const UKE_RPMH_CMD *cmds, uke_u32 count)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    UKE_ARB_MMIO_OPS ops;
    UKE_STATUS st;

    if (!dev->HwReady || dev->RscVa == NULL) {
        return UKE_STATUS_NOT_READY;
    }
    ops = ArbRscOps(dev);
    /* Any later active vote invalidates the wake snapshot. */
    st = ArbClearSleepSetLocked(dev, &ops);
    if (st != UKE_STATUS_OK) {
        ++dev->SleepSetErrorCount;
        return st;
    }
    return UkeArbRscEmitBatch(&ops, cmds, count, 1000000U);
}

static uke_u32 ArbSmmuReadGr0(void *ctx, uke_u32 off)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    return KmRead32((void *)dev->SmmuVa, off);
}

static void ArbSmmuWriteGr0(void *ctx, uke_u32 off, uke_u32 val)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    KmWrite32((void *)dev->SmmuVa, off, val);
}

static uke_u32 ArbSmmuReadGr1(void *ctx, uke_u32 off)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    if (dev == NULL || dev->SmmuVa == NULL || (dev->SmmuPageSize + off + 4U) > dev->SmmuGrSize) {
        return 0U;
    }
    return KmRead32((void *)dev->SmmuVa, dev->SmmuPageSize + off);
}

static void ArbSmmuWriteGr1(void *ctx, uke_u32 off, uke_u32 val)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    if (dev == NULL || dev->SmmuVa == NULL || (dev->SmmuPageSize + off + 4U) > dev->SmmuGrSize) {
        return;
    }
    KmWrite32((void *)dev->SmmuVa, dev->SmmuPageSize + off, val);
}

static volatile UINT8 *ArbSmmuGetCbVa(PUKE_ARB_DEV_CTX dev, uke_u32 cbIdx)
{
    PHYSICAL_ADDRESS pa;
    if (dev == NULL || cbIdx >= UKE_SMMU_MAX_CBS || cbIdx >= dev->SmmuAlloc.NumCbs) {
        return NULL;
    }
    if (dev->SmmuCbVa[cbIdx] != NULL) {
        return dev->SmmuCbVa[cbIdx];
    }
    pa.QuadPart = (LONGLONG)(UKE_ARB_SMMU_PHYS + (UINT64)dev->SmmuCbBaseOff +
                             ((UINT64)cbIdx * (UINT64)dev->SmmuPageSize));
    dev->SmmuCbVa[cbIdx] = (volatile UINT8 *)MmMapIoSpaceEx(pa, dev->SmmuPageSize, PAGE_READWRITE | PAGE_NOCACHE);
    return dev->SmmuCbVa[cbIdx];
}

static uke_u32 ArbSmmuReadCb(void *ctx, uke_u32 cbIdx, uke_u32 off)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    volatile UINT8 *va;

    if (dev == NULL || cbIdx >= dev->SmmuAlloc.NumCbs || (off + 4U) > dev->SmmuPageSize) {
        return 0U;
    }
    va = ArbSmmuGetCbVa(dev, cbIdx);
    return (va != NULL) ? KmRead32((void *)va, off) : 0U;
}

static void ArbSmmuWriteCb(void *ctx, uke_u32 cbIdx, uke_u32 off, uke_u32 val)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    volatile UINT8 *va;

    if (dev == NULL || cbIdx >= dev->SmmuAlloc.NumCbs || (off + 4U) > dev->SmmuPageSize) {
        return;
    }
    va = ArbSmmuGetCbVa(dev, cbIdx);
    if (va != NULL) {
        KmWrite32((void *)va, off, val);
    }
}

static uke_u32 ArbClkOffset(uke_u32 regIdx)
{
    switch (regIdx) {
    case UKE_GCC_VOTE_REG_BRANCH_1: return 0x08U;
    case UKE_GCC_VOTE_REG_BRANCH_2: return 0x10U;
    case UKE_GCC_VOTE_REG_PLL:      return 0x20U;
    default:                        return 0x08U;
    }
}

static uke_u32 ArbClkRead(void *ctx, uke_u32 regIdx)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    return KmRead32((void *)dev->GccVoteVa, ArbClkOffset(regIdx));
}

static void ArbClkWrite(void *ctx, uke_u32 regIdx, uke_u32 val)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)ctx;
    KmWrite32((void *)dev->GccVoteVa, ArbClkOffset(regIdx), val);
    KeMemoryBarrier();
}

static VOID WriteDiagDword(_In_z_ PCWSTR Name, _In_ ULONG Val)
{
    UNICODE_STRING keyPath;
    UNICODE_STRING valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\uke_soc_arb\\Parameters\\Diag");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0U, NULL, REG_OPTION_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0U, REG_DWORD, &Val, sizeof(Val));
        ZwClose(hKey);
    }
}

static VOID ArbPublishSleepSet(PUKE_ARB_DEV_CTX Dev, NTSTATUS Status)
{
    WriteDiagDword(L"SleepSetArmCount", Dev->SleepSetArmCount);
    WriteDiagDword(L"SleepSetClearCount", Dev->SleepSetClearCount);
    WriteDiagDword(L"SleepSetErrorCount", Dev->SleepSetErrorCount);
    WriteDiagDword(L"SleepSetVoteCount", Dev->SleepSetVoteCount);
    WriteDiagDword(L"SleepSetWakeMask", Dev->SleepSet.WakeMask);
    WriteDiagDword(L"SleepSetSleepMask", Dev->SleepSet.SleepMask);
    WriteDiagDword(L"SleepSetStatus", (ULONG)Status);
}

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL ArbEvtSleepSetControl;
static VOID ArbEvtSleepSetControl(
    WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength, size_t InputLength, ULONG IoControlCode)
{
    PUKE_ARB_DEV_CTX dev = UkeArbGetCtx(WdfIoQueueGetDevice(Queue));
    ULONG *arm;
    NTSTATUS status;
    UKE_STATUS st;
    UKE_ARB_MMIO_OPS ops;

    UNREFERENCED_PARAMETER(OutputLength);

    if (IoControlCode != IOCTL_UKE_ARB_SET_SLEEP_EPOCH) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    if (WdfRequestGetRequestorMode(Request) != KernelMode) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }
    status = WdfRequestRetrieveInputBuffer(Request, sizeof(*arm), (PVOID *)&arm, NULL);
    if (!NT_SUCCESS(status) || InputLength != sizeof(*arm) || *arm > 1U) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    ops = ArbRscOps(dev);
    if (!dev->HwReady || !dev->SleepIoReady) {
        st = UKE_STATUS_NOT_READY;
    } else if (dev->EnableSleepSetVotes != 1U) {
        st = UKE_STATUS_NOT_SUPPORTED;
    } else if (*arm == 0U) {
        st = ArbClearSleepSetLocked(dev, &ops);
    } else if (dev->SleepSetVoteCount != 0U) {
        st = UKE_STATUS_OK;
    } else {
        UKE_RPMH_CMD votes[UKE_RPMH_MAX_ARC_RAILS];
        ULONG count = UkeArbBuildRetainedVotes(&dev->RpmhAgg, votes);
        if (count == 0U) {
            st = UKE_STATUS_NOT_READY;
        } else {
            st = UkeArbRscProgramSleepSet(&ops, &dev->SleepSet, votes, votes, count);
            if (st == UKE_STATUS_OK) {
                ++dev->SleepSetArmCount;
                dev->SleepSetVoteCount = count;
            }
        }
    }
    if (st != UKE_STATUS_OK) {
        ++dev->SleepSetErrorCount;
    }
    status = MapStatusToNt(st);
    ArbPublishSleepSet(dev, status);
    KeReleaseMutex(&dev->RscLock, FALSE);
    WdfRequestComplete(Request, status);
}

/* ==================== UKE_SOC_ARB_INTERFACE Methods ==================== */

static NTSTATUS ArbIfRegisterClient(
    _In_ PVOID Context,
    _In_ const GUID *ClientGuid,
    _In_z_ const char *ClientName,
    _In_ UINT32 RequestedVersion,
    _Out_ UKE_ARB_CLIENT_HANDLE *OutClient
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    uke_u32 cid = 0U;
    UKE_STATUS st;
    SIZE_T i;

    if (dev == NULL || ClientGuid == NULL || ClientName == NULL || OutClient == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (RequestedVersion != UKE_SOC_ARB_INTERFACE_VERSION) {
        return STATUS_REVISION_MISMATCH;
    }
    if (!dev->HwReady) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->ClientTableLock, Executive, KernelMode, FALSE, NULL);
    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    st = UkeRpmhRegisterClient(&dev->RpmhAgg, &cid);
    KeReleaseMutex(&dev->RscLock, FALSE);

    if (st == UKE_STATUS_OK && cid < UKE_RPMH_MAX_CLIENTS) {
        dev->Clients[cid].Active = TRUE;
        dev->Clients[cid].ClientGuid = *ClientGuid;
        RtlZeroMemory(dev->Clients[cid].Name, sizeof(dev->Clients[cid].Name));
        for (i = 0U; i < (sizeof(dev->Clients[cid].Name) - 1U) && ClientName[i] != '\0'; ++i) {
            dev->Clients[cid].Name[i] = ClientName[i];
        }
        InterlockedIncrement(&dev->ActiveClients);
        *OutClient = (UKE_ARB_CLIENT_HANDLE)(cid + 1U); /* 1-based handle; 0 = invalid */
    }
    KeReleaseMutex(&dev->ClientTableLock, FALSE);

    if (st == UKE_STATUS_OK) {
        WriteDiagDword(L"ActiveClients", (ULONG)dev->ActiveClients);
    }

    return MapStatusToNt(st);
}

static NTSTATUS ArbIfUnregisterClient(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ BOOLEAN DmaConfirmedStopped
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    uke_u32 cid;
    KIRQL oldIrql;
    UKE_STATUS stRpmh, stSmmu;

    if (dev == NULL || Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    cid = (uke_u32)(Client - 1U);

    KeWaitForSingleObject(&dev->ClientTableLock, Executive, KernelMode, FALSE, NULL);
    if (!dev->Clients[cid].Active) {
        KeReleaseMutex(&dev->ClientTableLock, FALSE);
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    /* Follow lock order: RSC(2) -> SMMU(3) -> CLK(4) */
    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    stRpmh = UkeRpmhUnregisterClient(&dev->RpmhAgg, cid);
    KeReleaseMutex(&dev->RscLock, FALSE);

    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);
    stSmmu = UkeSmmuReleaseClient(&dev->SmmuAlloc, cid, DmaConfirmedStopped ? UKE_TRUE : UKE_FALSE);
    KeReleaseMutex(&dev->SmmuLock, FALSE);

    KeAcquireSpinLock(&dev->ClkLock, &oldIrql);
    (VOID)UkeClkAggUnregisterClient(&dev->ClkAgg, cid);
    KeReleaseSpinLock(&dev->ClkLock, oldIrql);

    dev->Clients[cid].Active = FALSE;
    InterlockedDecrement(&dev->ActiveClients);
    KeReleaseMutex(&dev->ClientTableLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);

    WriteDiagDword(L"ActiveClients", (ULONG)dev->ActiveClients);
    WriteDiagDword(L"SmmuQuarantinedCbs", (ULONG)dev->SmmuAlloc.QuarantinedRegions);

    if (stSmmu == UKE_STATUS_QUARANTINED) {
        return MapStatusToNt(stSmmu);
    }
    return MapStatusToNt(stRpmh);
}

static NTSTATUS ArbIfVoteVrm(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ const UKE_ARB_VRM_VOTE *Vote
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_STATUS st;

    if (dev == NULL || Vote == NULL || Vote->RailName == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    st = UkeRpmhVoteVrm(
        &dev->RpmhAgg,
        (uke_u32)(Client - 1U),
        Vote->RailName,
        Vote->VoltageMv,
        Vote->HasMode,
        Vote->Mode,
        Vote->Enable
    );
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfVoteArc(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_z_ const char *ArcName,
    _In_ UINT32 MinVlvl
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_STATUS st;

    if (dev == NULL || ArcName == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    st = UkeRpmhVoteArc(&dev->RpmhAgg, (uke_u32)(Client - 1U), ArcName, MinVlvl);
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfVoteBcm(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_z_ const char *BcmName,
    _In_ UINT32 VoteX,
    _In_ UINT32 VoteY
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_STATUS st;

    if (dev == NULL || BcmName == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    st = UkeRpmhVoteBcm(&dev->RpmhAgg, (uke_u32)(Client - 1U), BcmName, VoteX, VoteY);
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfCmdDbLookup(
    _In_ PVOID Context,
    _In_z_ const char *Name,
    _Out_ PUINT32 OutAddr,
    _Out_ PUINT32 OutSlvId
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_ARB_CMDDB_ENTRY ent;
    UKE_STATUS st;

    if (dev == NULL || Name == NULL || OutAddr == NULL || OutSlvId == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (dev->CmdDbVa == NULL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_DEVICE_NOT_READY;
    }
    st = UkeArbCmdDbLookupRaw(dev->CmdDbVa, UKE_ARB_CMDDB_SIZE, Name, &ent);
    ExReleaseRundownProtection(&dev->HwRundown);
    if (st == UKE_STATUS_OK) {
        *OutAddr = ent.Addr;
        *OutSlvId = ent.SlvId;
    }
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfVoteVrmByAddr(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 VoltageMv,
    _In_ UINT8 HasMode,
    _In_ UINT8 Mode,
    _In_ UINT8 Enable
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    const char *name;
    UKE_STATUS st;

    if (dev == NULL || CmdDbAddr == 0U ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    name = UkeRpmhFindVrmNameByAddr(&dev->RpmhAgg, CmdDbAddr);
    if (name == NULL) {
        KeReleaseMutex(&dev->RscLock, FALSE);
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    st = UkeRpmhVoteVrm(&dev->RpmhAgg, (uke_u32)(Client - 1U), name, VoltageMv, HasMode, Mode, Enable);
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfVoteArcHlvlByAddr(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 MinHlvl
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    const char *name;
    UKE_STATUS st;

    if (dev == NULL || CmdDbAddr == 0U ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    name = UkeRpmhFindArcNameByAddr(&dev->RpmhAgg, CmdDbAddr);
    if (name == NULL) {
        KeReleaseMutex(&dev->RscLock, FALSE);
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    st = UkeRpmhVoteArcHlvl(&dev->RpmhAgg, (uke_u32)(Client - 1U), name, MinHlvl);
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfVoteBcmByAddr(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UINT32 CmdDbAddr,
    _In_ UINT32 VoteX,
    _In_ UINT32 VoteY
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    const char *name;
    UKE_STATUS st;

    if (dev == NULL || CmdDbAddr == 0U ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    name = UkeRpmhFindBcmNameByAddr(&dev->RpmhAgg, CmdDbAddr);
    if (name == NULL) {
        KeReleaseMutex(&dev->RscLock, FALSE);
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    st = UkeRpmhVoteBcm(&dev->RpmhAgg, (uke_u32)(Client - 1U), name, VoteX, VoteY);
    KeReleaseMutex(&dev->RscLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfSmmuAcquire(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ const UKE_ARB_SMMU_REQ *Req,
    _Out_ UKE_ARB_SMMU_GRANT *OutGrant
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_SMMU_ALLOC_REQ aReq;
    uke_u32 hid = 0U, smr = 0U, cb = 0U;
    uke_u8 shared = 0U;
    UKE_STATUS st;

    if (dev == NULL || Req == NULL || OutGrant == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(&aReq, sizeof(aReq));
    aReq.ClientId = (uke_u32)(Client - 1U);
    aReq.Sid = Req->Sid;
    aReq.SidMask = Req->SidMask;
    aReq.TransMode = (Req->TransMode == UKE_SMMU_MODE_STAGE1_LPAE)
        ? UKE_SMMU_ALLOC_STAGE1_LPAE
        : UKE_SMMU_ALLOC_BYPASS_S1_OFF;
    aReq.IovaBase = Req->IovaBase;
    aReq.IovaSize = Req->IovaSize;
    aReq.CbarAttr = Req->CbarAttr;
    aReq.MairAttr = Req->MairAttr;
    aReq.TlbDomain = Req->TlbDomain;
    aReq.AllowShare = Req->AllowShare;
    aReq.PreferCbHint = Req->PreferCbHint;
    aReq.AllowReuseExisting = Req->AllowReuseExisting;

    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);
    st = UkeSmmuAcquire(&dev->SmmuAlloc, &aReq, &hid, &smr, &cb, &shared);
    KeReleaseMutex(&dev->SmmuLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);

    if (st == UKE_STATUS_OK) {
        RtlZeroMemory(OutGrant, sizeof(*OutGrant));
        OutGrant->Handle = hid;
        OutGrant->SmrIdx = smr;
        OutGrant->CbIdx = cb;
        OutGrant->CbPhysBase = UKE_ARB_SMMU_PHYS + (UINT64)dev->SmmuCbBaseOff +
                               ((UINT64)cb * (UINT64)dev->SmmuPageSize);
        OutGrant->Shared = shared;
        WriteDiagDword(L"SmmuActiveHandles", (ULONG)dev->SmmuAlloc.ActiveHandleCount);
    }
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfSmmuBindExtraSid(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UKE_ARB_SMMU_HANDLE PrimaryHandle,
    _In_ UINT16 ExtraSid,
    _In_ UINT16 ExtraSidMask,
    _Out_ PUINT32 OutExtraSmrIdx
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    uke_u32 smrIdx = 0U;
    UKE_STATUS st;

    if (dev == NULL || OutExtraSmrIdx == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);
    st = UkeSmmuBindExtraSid(&dev->SmmuAlloc, (uke_u32)(Client - 1U), PrimaryHandle, ExtraSid, ExtraSidMask, &smrIdx);
    KeReleaseMutex(&dev->SmmuLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    if (st == UKE_STATUS_OK) {
        *OutExtraSmrIdx = smrIdx;
    }
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfSmmuRelease(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UKE_ARB_SMMU_HANDLE SmmuHandle,
    _In_ BOOLEAN DmaConfirmedStopped,
    _In_ UINT64 QuarantinedBytesIfUnstopped
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_STATUS st;

    if (dev == NULL || Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);
    st = UkeSmmuRelease(
        &dev->SmmuAlloc,
        (uke_u32)(Client - 1U),
        SmmuHandle,
        DmaConfirmedStopped ? UKE_TRUE : UKE_FALSE,
        QuarantinedBytesIfUnstopped
    );
    KeReleaseMutex(&dev->SmmuLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    WriteDiagDword(L"SmmuActiveHandles", (ULONG)dev->SmmuAlloc.ActiveHandleCount);
    WriteDiagDword(L"SmmuQuarantinedCbs", (ULONG)dev->SmmuAlloc.QuarantinedRegions);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfSmmuTlbiSync(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UKE_ARB_SMMU_HANDLE SmmuHandle
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_STATUS st;

    if (dev == NULL || Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);
    st = UkeSmmuTlbiSync(&dev->SmmuAlloc, (uke_u32)(Client - 1U), SmmuHandle);
    KeReleaseMutex(&dev->SmmuLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfClkVote(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UKE_GCC_VOTE_REG RegDomain,
    _In_ UINT32 BitMask,
    _In_ BOOLEAN Enable
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    KIRQL oldIrql;
    UKE_STATUS st;

    if (dev == NULL || Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS ||
        (UINT32)RegDomain >= UKE_CLK_VOTE_REGS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    KeAcquireSpinLock(&dev->ClkLock, &oldIrql);
    st = UkeClkAggVote(&dev->ClkAgg, (uke_u32)(Client - 1U), (uke_u32)RegDomain, BitMask, Enable ? UKE_TRUE : UKE_FALSE);
    KeReleaseSpinLock(&dev->ClkLock, oldIrql);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfQmpSend(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_reads_bytes_(JsonLen) const char *JsonMsg,
    _In_ UINT32 JsonLen,
    _In_ UINT32 TimeoutMs
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_ARB_MMIO_OPS qOps, iOps;
    UKE_STATUS st;

    if (dev == NULL || JsonMsg == NULL || JsonLen == 0U ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (TimeoutMs > 30000U) {
        TimeoutMs = 30000U;
    }

    qOps.Ctx = (void *)dev->QmpVa;
    qOps.Read32 = KmRead32;
    qOps.Write32 = KmWrite32;
    qOps.DelayUs = KmDelayUs;
    qOps.Barrier = KmBarrier;

    iOps.Ctx = (void *)dev->IpccVa;
    iOps.Read32 = KmRead32;
    iOps.Write32 = KmWrite32;
    iOps.DelayUs = KmDelayUs;
    iOps.Barrier = KmBarrier;

    KeWaitForSingleObject(&dev->QmpLock, Executive, KernelMode, FALSE, NULL);
    st = UkeArbQmpSendJson(&qOps, &iOps, JsonMsg, JsonLen, TimeoutMs * 1000U);
    if (st == UKE_STATUS_OK) {
        InterlockedIncrement(&dev->QmpMsgCount);
    }
    KeReleaseMutex(&dev->QmpLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
    return MapStatusToNt(st);
}

static NTSTATUS ArbIfTcsr3Lock(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UINT32 TimeoutUs,
    _Out_ PUINT8 OutSavedIrql
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    KIRQL oldIrql;
    UKE_ARB_MMIO_OPS tOps;
    UKE_STATUS st;

    if (dev == NULL || OutSavedIrql == NULL ||
        Client == UKE_ARB_INVALID_CLIENT || Client > UKE_RPMH_MAX_CLIENTS) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!dev->HwReady || !ExAcquireRundownProtection(&dev->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (TimeoutUs > 2000U) {
        TimeoutUs = 2000U;
    }

    tOps.Ctx = (void *)dev->Tcsr3Va;
    tOps.Read32 = KmRead32;
    tOps.Write32 = KmWrite32;
    tOps.DelayUs = KmDelayUs;
    tOps.Barrier = KmBarrier;

    KeAcquireSpinLock(&dev->Tcsr3Lock, &oldIrql);
    st = UkeArbTcsr3AcquireHw(&tOps, TimeoutUs);
    if (st != UKE_STATUS_OK) {
        KeReleaseSpinLock(&dev->Tcsr3Lock, oldIrql);
        ExReleaseRundownProtection(&dev->HwRundown);
        return MapStatusToNt(st);
    }
    InterlockedIncrement(&dev->Tcsr3AcquireCount);
    *OutSavedIrql = (UINT8)oldIrql;
    return STATUS_SUCCESS;
}

static VOID ArbIfTcsr3Unlock(
    _In_ PVOID Context,
    _In_ UKE_ARB_CLIENT_HANDLE Client,
    _In_ UINT8 SavedIrql
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    UKE_ARB_MMIO_OPS tOps;

    UNREFERENCED_PARAMETER(Client);
    if (dev == NULL) {
        return;
    }

    if (dev->Tcsr3Va != NULL) {
        tOps.Ctx = (void *)dev->Tcsr3Va;
        tOps.Read32 = KmRead32;
        tOps.Write32 = KmWrite32;
        tOps.DelayUs = KmDelayUs;
        tOps.Barrier = KmBarrier;
        UkeArbTcsr3ReleaseHw(&tOps);
    }
    KeReleaseSpinLock(&dev->Tcsr3Lock, (KIRQL)SavedIrql);
    ExReleaseRundownProtection(&dev->HwRundown);
}

static NTSTATUS ArbIfGetStats(
    _In_ PVOID Context,
    _Out_ UKE_ARB_DIAG_STATS *OutStats
)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    if (dev == NULL || OutStats == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(OutStats, sizeof(*OutStats));
    OutStats->ActiveClients = (UINT32)dev->ActiveClients;
    OutStats->VrmVoteOps = dev->RpmhAgg.VrmVoteOps;
    OutStats->ArcVoteOps = dev->RpmhAgg.ArcVoteOps;
    OutStats->BcmVoteOps = dev->RpmhAgg.BcmVoteOps;
    OutStats->SmmuActiveHandles = dev->SmmuAlloc.ActiveHandleCount;
    OutStats->SmmuQuarantinedCbs = dev->SmmuAlloc.QuarantinedRegions;
    OutStats->SmmuQuarantinedBytes = dev->SmmuAlloc.QuarantinedBytes;
    OutStats->ClkVoteMask[0] = dev->ClkAgg.UnionMask[0];
    OutStats->ClkVoteMask[1] = dev->ClkAgg.UnionMask[1];
    OutStats->ClkVoteMask[2] = dev->ClkAgg.UnionMask[2];
    OutStats->QmpMsgCount = (UINT32)dev->QmpMsgCount;
    OutStats->Tcsr3AcquireCount = (UINT32)dev->Tcsr3AcquireCount;
    return STATUS_SUCCESS;
}

/* ==================== PnP / WDF Lifecycle ==================== */

static volatile UINT8 *MapFixedMmio(UINT64 phys, UINT32 size)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile UINT8 *)MmMapIoSpaceEx(pa, (SIZE_T)size, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID UnmapAllMmio(_Inout_ PUKE_ARB_DEV_CTX dev)
{
    UINT32 i;
    dev->HwReady = FALSE;
    for (i = 0U; i < UKE_SMMU_MAX_CBS; ++i) {
        if (dev->SmmuCbVa[i] != NULL) {
            MmUnmapIoSpace((PVOID)dev->SmmuCbVa[i], dev->SmmuPageSize);
            dev->SmmuCbVa[i] = NULL;
        }
    }
    if (dev->CmdDbVa != NULL)   { MmUnmapIoSpace((PVOID)dev->CmdDbVa, UKE_ARB_CMDDB_SIZE); dev->CmdDbVa = NULL; }
    if (dev->RscVa != NULL)     { MmUnmapIoSpace((PVOID)dev->RscVa, UKE_ARB_RSC_SIZE); dev->RscVa = NULL; }
    if (dev->SmmuVa != NULL)    { MmUnmapIoSpace((PVOID)dev->SmmuVa, dev->SmmuGrSize); dev->SmmuVa = NULL; dev->SmmuGrSize = 0U; }
    if (dev->GccVoteVa != NULL) { MmUnmapIoSpace((PVOID)dev->GccVoteVa, UKE_ARB_GCC_VOTE_SIZE); dev->GccVoteVa = NULL; }
    if (dev->QmpVa != NULL)     { MmUnmapIoSpace((PVOID)dev->QmpVa, UKE_ARB_QMP_SIZE); dev->QmpVa = NULL; }
    if (dev->IpccVa != NULL)    { MmUnmapIoSpace((PVOID)dev->IpccVa, UKE_ARB_IPCC_SIZE); dev->IpccVa = NULL; }
    if (dev->Tcsr3Va != NULL)   { MmUnmapIoSpace((PVOID)dev->Tcsr3Va, UKE_ARB_TCSR3_SIZE); dev->Tcsr3Va = NULL; }
}

static NTSTATUS EvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_ARB_DEV_CTX dev = UkeArbGetCtx(Device);
    UKE_RPMH_HW_OPS rpmhOps;
    UKE_SMMU_HW_OPS smmuOps;
    UKE_CLK_HW_OPS clkOps;
    uke_u32 idr1, numPageNdxb;
    UKE_STATUS st;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    dev->CmdDbVa   = MapFixedMmio(UKE_ARB_CMDDB_PHYS, UKE_ARB_CMDDB_SIZE);
    dev->RscVa     = MapFixedMmio(UKE_ARB_RSC_PHYS, UKE_ARB_RSC_SIZE);
    dev->SmmuGrSize = UKE_ARB_SMMU_GR_SIZE;
    dev->SmmuVa    = MapFixedMmio(UKE_ARB_SMMU_PHYS, dev->SmmuGrSize);
    dev->GccVoteVa = MapFixedMmio(UKE_ARB_GCC_VOTE_PHYS, UKE_ARB_GCC_VOTE_SIZE);
    dev->QmpVa     = MapFixedMmio(UKE_ARB_QMP_PHYS, UKE_ARB_QMP_SIZE);
    dev->IpccVa    = MapFixedMmio(UKE_ARB_IPCC_PHYS, UKE_ARB_IPCC_SIZE);
    dev->Tcsr3Va   = MapFixedMmio(UKE_ARB_TCSR3_PHYS, UKE_ARB_TCSR3_SIZE);

    if (dev->CmdDbVa == NULL || dev->RscVa == NULL || dev->SmmuVa == NULL ||
        dev->GccVoteVa == NULL || dev->QmpVa == NULL || dev->IpccVa == NULL ||
        dev->Tcsr3Va == NULL) {
        UnmapAllMmio(dev);
        WriteDiagDword(L"ArbReady", 0U);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Decode live QSMMUv500 geometry from IDR1 (never hardcode CB base offset!). */
    idr1 = KmRead32((void *)dev->SmmuVa, UKE_SMMU_GR0_IDR1);
    dev->SmmuPageSize = ((idr1 & (1U << 31)) != 0U) ? 0x10000U : 0x1000U;
    numPageNdxb = (idr1 >> 28U) & 0x7U;
    dev->SmmuCbBaseOff = dev->SmmuPageSize << (numPageNdxb + 1U);
    if (dev->SmmuGrSize < (2U * dev->SmmuPageSize)) {
        MmUnmapIoSpace((PVOID)dev->SmmuVa, dev->SmmuGrSize);
        dev->SmmuGrSize = 2U * dev->SmmuPageSize;
        dev->SmmuVa = MapFixedMmio(UKE_ARB_SMMU_PHYS, dev->SmmuGrSize);
        if (dev->SmmuVa == NULL) {
            dev->SmmuGrSize = 0U;
            UnmapAllMmio(dev);
            WriteDiagDword(L"ArbReady", 0U);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    rpmhOps.Ctx = dev;
    rpmhOps.EmitBatch = ArbRpmhEmitBatch;
    st = UkeRpmhInit(&dev->RpmhAgg, &rpmhOps);
    if (st != UKE_STATUS_OK) {
        UnmapAllMmio(dev);
        return MapStatusToNt(st);
    }

    UkeArbCmdDbBindAll(
        dev->CmdDbVa,
        UKE_ARB_CMDDB_SIZE,
        &dev->RpmhAgg,
        &dev->CmdDbVrmBound,
        &dev->CmdDbArcBound,
        &dev->CmdDbBcmBound
    );

    smmuOps.Ctx = dev;
    smmuOps.ReadGr0 = ArbSmmuReadGr0;
    smmuOps.WriteGr0 = ArbSmmuWriteGr0;
    smmuOps.ReadGr1 = ArbSmmuReadGr1;
    smmuOps.WriteGr1 = ArbSmmuWriteGr1;
    smmuOps.ReadCb = ArbSmmuReadCb;
    smmuOps.WriteCb = ArbSmmuWriteCb;
    smmuOps.Barrier = KmBarrier;
    st = UkeSmmuAllocInit(&dev->SmmuAlloc, &smmuOps, 0U);
    if (st != UKE_STATUS_OK) {
        UnmapAllMmio(dev);
        return MapStatusToNt(st);
    }

    clkOps.Ctx = dev;
    clkOps.ReadReg = ArbClkRead;
    clkOps.WriteReg = ArbClkWrite;
    st = UkeClkAggInit(&dev->ClkAgg, &clkOps);
    if (st != UKE_STATUS_OK) {
        UnmapAllMmio(dev);
        return MapStatusToNt(st);
    }

    ExReInitializeRundownProtection(&dev->HwRundown);
    dev->HwReady = TRUE;
    ArbPublishSleepSet(dev, STATUS_SUCCESS);
    WriteDiagDword(L"ArbReady", 1U);
    WriteDiagDword(L"CmdDbVrmBound", dev->CmdDbVrmBound);
    WriteDiagDword(L"CmdDbArcBound", dev->CmdDbArcBound);
    WriteDiagDword(L"CmdDbBcmBound", dev->CmdDbBcmBound);
    WriteDiagDword(L"SmmuNumSmrs", dev->SmmuAlloc.NumSmrs);
    WriteDiagDword(L"SmmuNumCbs", dev->SmmuAlloc.NumCbs);
    WriteDiagDword(L"SmmuCbBaseOff", dev->SmmuCbBaseOff);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_ENTRY ArbEvtD0Entry;
static NTSTATUS ArbEvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_ARB_DEV_CTX dev = UkeArbGetCtx(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    dev->SleepIoReady = TRUE;
    KeReleaseMutex(&dev->RscLock, FALSE);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_EXIT ArbEvtD0Exit;
static NTSTATUS ArbEvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_ARB_DEV_CTX dev = UkeArbGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    dev->SleepIoReady = FALSE;
    if (dev->SleepSet.SleepMask != 0U || dev->SleepSet.WakeMask != 0U) {
        UKE_ARB_MMIO_OPS ops = ArbRscOps(dev);
        UKE_STATUS st = ArbClearSleepSetLocked(dev, &ops);
        if (st != UKE_STATUS_OK) {
            ++dev->SleepSetErrorCount;
        }
        ArbPublishSleepSet(dev, MapStatusToNt(st));
    }
    KeReleaseMutex(&dev->RscLock, FALSE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_ARB_DEV_CTX dev = UkeArbGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    dev->HwReady = FALSE;
    ExWaitForRundownProtectionRelease(&dev->HwRundown);
    KeWaitForSingleObject(&dev->RscLock, Executive, KernelMode, FALSE, NULL);
    if (dev->RscVa != NULL) {
        UKE_ARB_MMIO_OPS ops = ArbRscOps(dev);
        UKE_STATUS st = ArbClearSleepSetLocked(dev, &ops);
        if (st != UKE_STATUS_OK) {
            ++dev->SleepSetErrorCount;
        }
        ArbPublishSleepSet(dev, MapStatusToNt(st));
    }
    UnmapAllMmio(dev);
    KeReleaseMutex(&dev->RscLock, FALSE);
    WriteDiagDword(L"ArbReady", 0U);
    return STATUS_SUCCESS;
}

static VOID ArbIfReference(_In_ PVOID Context)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    if (dev != NULL && dev->Device != NULL) {
        WdfObjectReference(dev->Device);
        InterlockedIncrement(&dev->InterfaceRefCount);
    }
}

static VOID ArbIfDereference(_In_ PVOID Context)
{
    PUKE_ARB_DEV_CTX dev = (PUKE_ARB_DEV_CTX)Context;
    if (dev != NULL && dev->Device != NULL) {
        InterlockedDecrement(&dev->InterfaceRefCount);
        WdfObjectDereference(dev->Device);
    }
}

static NTSTATUS EvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    PUKE_ARB_DEV_CTX dev;
    UKE_SOC_ARB_INTERFACE arbIf;
    WDF_QUERY_INTERFACE_CONFIG qiCfg;
    WDF_IO_QUEUE_CONFIG queue;
    WDFKEY key;
    UNICODE_STRING enableSleepVotes = RTL_CONSTANT_STRING(L"EnableSleepSetVotes");
    NTSTATUS status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceD0Entry = ArbEvtD0Entry;
    pnp.EvtDeviceD0Exit = ArbEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_ARB_DEV_CTX);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;

    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    dev = UkeArbGetCtx(device);
    RtlZeroMemory(dev, sizeof(*dev));
    dev->Device = device;
    KeInitializeMutex(&dev->QmpLock, 0U);
    KeInitializeMutex(&dev->RscLock, 0U);
    KeInitializeMutex(&dev->SmmuLock, 0U);
    KeInitializeSpinLock(&dev->ClkLock);
    KeInitializeSpinLock(&dev->Tcsr3Lock);
    KeInitializeMutex(&dev->ClientTableLock, 0U);
    ExInitializeRundownProtection(&dev->HwRundown);
    ExRundownCompleted(&dev->HwRundown);

    RtlZeroMemory(&arbIf, sizeof(arbIf));
    arbIf.InterfaceHeader.Size = (USHORT)sizeof(arbIf);
    arbIf.InterfaceHeader.Version = (USHORT)UKE_SOC_ARB_INTERFACE_VERSION;
    arbIf.InterfaceHeader.Context = dev;
    arbIf.InterfaceHeader.InterfaceReference = ArbIfReference;
    arbIf.InterfaceHeader.InterfaceDereference = ArbIfDereference;
    arbIf.RegisterClient = ArbIfRegisterClient;
    arbIf.UnregisterClient = ArbIfUnregisterClient;
    arbIf.VoteVrm = ArbIfVoteVrm;
    arbIf.VoteArc = ArbIfVoteArc;
    arbIf.VoteBcm = ArbIfVoteBcm;
    arbIf.CmdDbLookup = ArbIfCmdDbLookup;
    arbIf.VoteVrmByAddr = ArbIfVoteVrmByAddr;
    arbIf.VoteArcHlvlByAddr = ArbIfVoteArcHlvlByAddr;
    arbIf.VoteBcmByAddr = ArbIfVoteBcmByAddr;
    arbIf.SmmuAcquire = ArbIfSmmuAcquire;
    arbIf.SmmuBindExtraSid = ArbIfSmmuBindExtraSid;
    arbIf.SmmuRelease = ArbIfSmmuRelease;
    arbIf.SmmuTlbiSync = ArbIfSmmuTlbiSync;
    arbIf.ClkVote = ArbIfClkVote;
    arbIf.QmpSend = ArbIfQmpSend;
    arbIf.Tcsr3Lock = ArbIfTcsr3Lock;
    arbIf.Tcsr3Unlock = ArbIfTcsr3Unlock;
    arbIf.GetStats = ArbIfGetStats;

    WDF_QUERY_INTERFACE_CONFIG_INIT(
        &qiCfg,
        (PINTERFACE)&arbIf,
        &GUID_UKE_SOC_ARB_INTERFACE,
        NULL
    );
    status = WdfDeviceAddQueryInterface(device, &qiCfg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.PowerManaged = WdfFalse;
    queue.EvtIoDeviceControl = ArbEvtSleepSetControl;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_QUERY_VALUE,
                                                     WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryQueryULong(key, &enableSleepVotes, &dev->EnableSleepSetVotes);
        WdfRegistryClose(key);
    }
    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_SOC_ARB, NULL);
}

static VOID EvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeSocArbTrace);
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeSocArbTrace);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    cfg.EvtDriverUnload = EvtDriverUnload;
    cfg.DriverPoolTag = UKE_ARB_POOL_TAG;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeSocArbTrace);
    }
    return status;
}
