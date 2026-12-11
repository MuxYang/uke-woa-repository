// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#pragma warning(pop)

#include "uke_spmi_hw.h"
#include "uke_spmi_bus_if.h"
#include "uke_spmi_irq.h"
#include "../../common/include/uke/spmi_button_irq.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeSpmiTrace, "UkeWoA.Spmi", UKE_ETW_GUID_SPMI);

#define UKE_SPMI_BUS_REG_MAX_CHARS 191U

typedef struct _UKE_SPMI_MMIO_REGION {
    PHYSICAL_ADDRESS PhysAddr;
    PUCHAR           Va;
    ULONG            SpanBytes;
    BOOLEAN          FromAcpi;
} UKE_SPMI_MMIO_REGION;

typedef struct _UKE_SPMI_IRQ_CHANNEL {
    ULONG Apid;
    UCHAR Sid;
    UCHAR Periph;
    UCHAR Mask;
    PUCHAR Va;
    ULONG SavedGate;
    UCHAR SavedConfig[3];
    UCHAR SavedEnable;
    BOOLEAN ConfigSaved;
    BOOLEAN ResumePending;
    volatile LONG PendingMask;
} UKE_SPMI_IRQ_CHANNEL;

typedef struct _UKE_SPMI_BUS_CTX {
    WDFDEVICE            Device;
    WDFWAITLOCK          BusLock;
    EX_RUNDOWN_REF       InterfaceRundown;
    volatile LONG        InterfaceRefCount;
    volatile LONG        HwReady;

    UKE_SPMI_MMIO_REGION Regions[4];
    UKE_SPMI_BUS         Bus;
    PUCHAR               IrqOwnerVa;
    WDFINTERRUPT         Interrupt;
    WDFWORKITEM          IrqWorker;
    UKE_SPMI_IRQ_CHANNEL IrqChannels[2];
    PFN_UKE_SPMI_IRQ_NOTIFY IrqNotify;
    PVOID                IrqClient;
    volatile LONG        IrqPending;
    volatile LONG        IrqConnected;
    volatile LONG        IrqArmed;
    volatile LONG        IrqStormFallback;
    unsigned int         IrqEmpty;
    ULONG                IrqRestoreCount;
    ULONG                IrqRestoreErrorCount;
    ULONG                IrqWakeHint;

    ULONG                DiagStep;
    ULONG                ResAcpiMask;
    ULONG                ResMappedMask;
    ULONG                ChildCount;
    ULONG                SpmiCoreId;
    ULONG                HwApidCount;
    ULONGLONG            TotalReads;
    ULONGLONG            TotalWrites;
    ULONG                ReadErrors;
    ULONG                WriteErrors;
    PUCHAR               ActiveChnlVa;
    ULONG                ActiveChnlApid;
    PUCHAR               CachedChnlVa;
    ULONG                CachedChnlApid;
} UKE_SPMI_BUS_CTX, *PUKE_SPMI_BUS_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_SPMI_BUS_CTX, UkeSpmiBusGetCtx);

static WCHAR g_UkeSpmiSvcPathBuf[UKE_SPMI_BUS_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeSpmiSvcPath = { 0, 0, NULL };

static VOID UkeSpmiBusInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_SPMI_BUS_REG_MAX_CHARS) {
        return;
    }
    for (i = 0U; i < charCount; ++i) {
        g_UkeSpmiSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeSpmiSvcPathBuf[charCount] = L'\0';
    g_UkeSpmiSvcPath.Buffer = g_UkeSpmiSvcPathBuf;
    g_UkeSpmiSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeSpmiSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

typedef struct _UKE_SPMI_BUS_PARAM {
    PCWSTR Name;
    ULONG  Value;
} UKE_SPMI_BUS_PARAM;

static VOID UkeSpmiBusPublishTelemetry(_In_ const UKE_SPMI_BUS_CTX *Ctx)
{
    const UKE_SPMI_BUS_PARAM entries[] = {
        { L"IrqRestoreCount", Ctx->IrqRestoreCount },
        { L"IrqRestoreErrorCount", Ctx->IrqRestoreErrorCount },
        { L"IrqWakeHint", Ctx->IrqWakeHint },
        { L"DiagStep",      Ctx->DiagStep },
        { L"ResAcpiMask",   Ctx->ResAcpiMask },
        { L"ResMappedMask", Ctx->ResMappedMask },
        { L"SpmiCoreId",    Ctx->SpmiCoreId },
        { L"HwApidCount",   Ctx->HwApidCount },
        { L"ChildCount",    Ctx->ChildCount },
        { L"TotalReads",    (ULONG)Ctx->TotalReads },
        { L"ReadErrors",    Ctx->ReadErrors },
        { L"IrqStormFallback", (ULONG)Ctx->IrqStormFallback }
    };
    OBJECT_ATTRIBUTES oaSvc, oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING paramsSubkey, uVal;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeSpmiSvcPath.Length == 0) {
        return;
    }
    InitializeObjectAttributes(&oaSvc, &g_UkeSpmiSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc))) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwCreateKey(&paramsKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        HANDLE diagKey = NULL;
        UNICODE_STRING diagSubkey;
        OBJECT_ATTRIBUTES oaDiag;
        RtlInitUnicodeString(&diagSubkey, L"Diag");
        InitializeObjectAttributes(&oaDiag, &diagSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
        if (NT_SUCCESS(ZwCreateKey(&diagKey, KEY_SET_VALUE, &oaDiag, 0, NULL, REG_OPTION_VOLATILE, NULL))) {
            for (i = 0U; i < ARRAYSIZE(entries); ++i) {
                ULONG val = entries[i].Value;
                RtlInitUnicodeString(&uVal, entries[i].Name);
                (void)ZwSetValueKey(diagKey, &uVal, 0, REG_DWORD, &val, (ULONG)sizeof(val));
            }
            ZwClose(diagKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static NTSTATUS UkeSpmiMapStatus(_In_ UKE_SPMI_STATUS St)
{
    switch (St) {
    case UKE_SPMI_OK:            return STATUS_SUCCESS;
    case UKE_SPMI_ERR_NOT_FOUND: return STATUS_OBJECT_NAME_NOT_FOUND;
    case UKE_SPMI_ERR_TIMEOUT:   return STATUS_IO_TIMEOUT;
    case UKE_SPMI_ERR_DENIED:    return STATUS_ACCESS_DENIED;
    case UKE_SPMI_ERR_INVALID:   return STATUS_INVALID_PARAMETER;
    default:                     return STATUS_IO_DEVICE_ERROR;
    }
}

static uke_u32 UkeSpmiBusMmioRead32(void *rawCtx, UKE_SPMI_REGION region, uke_u32 offset)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)rawCtx;
    ULONG idx = (ULONG)region;

    if (ctx == NULL || idx >= ARRAYSIZE(ctx->Regions)) {
        return 0U;
    }
    if (region == UkeSpmiRegionChnls) {
        ULONG apidOff = ctx->ActiveChnlApid * UKE_SPMI_V7_CHNLS_STRIDE;
        if (ctx->ActiveChnlVa == NULL || offset < apidOff || (offset - apidOff) + sizeof(ULONG) > 0x1000U) {
            return 0U;
        }
        return READ_REGISTER_ULONG((volatile ULONG *)(ctx->ActiveChnlVa + (offset - apidOff)));
    }
    if (ctx->Regions[idx].Va == NULL ||
        offset > ctx->Regions[idx].SpanBytes ||
        (ctx->Regions[idx].SpanBytes - offset) < sizeof(ULONG)) {
        return 0U;
    }
    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Regions[idx].Va + offset));
}

static void UkeSpmiBusMmioWrite32(void *rawCtx, UKE_SPMI_REGION region, uke_u32 offset, uke_u32 value)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)rawCtx;
    ULONG idx = (ULONG)region;

    /* Strict read-only enforcement on Core/Cnfg; Chnls permitted only on the active HLOS-owned 4KB page */
    if (ctx == NULL || idx >= ARRAYSIZE(ctx->Regions)) {
        return;
    }
    if (region == UkeSpmiRegionChnls) {
        ULONG apidOff = ctx->ActiveChnlApid * UKE_SPMI_V7_CHNLS_STRIDE;
        if (ctx->ActiveChnlVa == NULL || offset < apidOff || (offset - apidOff) + sizeof(ULONG) > 0x1000U) {
            return;
        }
        WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->ActiveChnlVa + (offset - apidOff)), value);
        return;
    }
    if (region != UkeSpmiRegionObsrvr) {
        return;
    }
    if (ctx->Regions[idx].Va == NULL ||
        offset > ctx->Regions[idx].SpanBytes ||
        (ctx->Regions[idx].SpanBytes - offset) < sizeof(ULONG)) {
        return;
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->Regions[idx].Va + offset), value);
}

static void UkeSpmiBusMmioDelayUs(void *rawCtx, uke_u32 microseconds)
{
    UNREFERENCED_PARAMETER(rawCtx);
    KeStallExecutionProcessor(microseconds);
}

static const UKE_SPMI_BUS_OPS g_UkeSpmiBusMmioOps = {
    UkeSpmiBusMmioRead32,
    UkeSpmiBusMmioWrite32,
    UkeSpmiBusMmioDelayUs
};

static VOID UkeSpmiBusIfReference(_In_ PVOID Context)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    if (ctx != NULL && ctx->Device != NULL) {
        WdfObjectReference(ctx->Device);
        InterlockedIncrement(&ctx->InterfaceRefCount);
    }
}

static VOID UkeSpmiBusIfDereference(_In_ PVOID Context)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    if (ctx != NULL && ctx->Device != NULL) {
        InterlockedDecrement(&ctx->InterfaceRefCount);
        WdfObjectDereference(ctx->Device);
    }
}

static NTSTATUS UkeSpmiBusIfReadBytes(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _In_ UINT8 RegOff,
    _Out_writes_bytes_(Len) PUINT8 OutBuf,
    _In_ ULONG Len
)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    UKE_SPMI_STATUS spmiSt;
    NTSTATUS status;

    if (ctx == NULL || OutBuf == NULL || Len == 0U || Len > 64U) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&ctx->InterfaceRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (InterlockedCompareExchange(&ctx->HwReady, 1L, 1L) != 1L) {
        WdfWaitLockRelease(ctx->BusLock);
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return STATUS_DEVICE_NOT_READY;
    }

    spmiSt = UkeSpmiReadBytes(&ctx->Bus, Sid, PeriphId, RegOff, OutBuf, (uke_u32)Len);
    status = UkeSpmiMapStatus(spmiSt);
    ctx->TotalReads += 1ULL;
    if (!NT_SUCCESS(status)) {
        ctx->ReadErrors++;
    }
    WdfWaitLockRelease(ctx->BusLock);
    ExReleaseRundownProtection(&ctx->InterfaceRundown);
    return status;
}

static NTSTATUS UkeSpmiBusIfWriteBytes(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _In_ UINT8 RegOff,
    _In_reads_bytes_(Len) const UINT8 *InBuf,
    _In_ ULONG Len
)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    uke_u32 apid = UKE_SPMI_INVALID_APID;
    uke_u8 owner = 0xFFU;
    UKE_SPMI_STATUS spmiSt;
    PHYSICAL_ADDRESS chPa;
    PUCHAR chVa;
    NTSTATUS status;

    if (ctx == NULL || InBuf == NULL || Len == 0U || Len > 64U) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&ctx->InterfaceRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (InterlockedCompareExchange(&ctx->HwReady, 1L, 1L) != 1L) {
        WdfWaitLockRelease(ctx->BusLock);
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return STATUS_DEVICE_NOT_READY;
    }

    spmiSt = UkeSpmiFindApid(&ctx->Bus, Sid, PeriphId, &apid, &owner);
    if (spmiSt != UKE_SPMI_OK) {
        ctx->WriteErrors++;
        WdfWaitLockRelease(ctx->BusLock);
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return UkeSpmiMapStatus(spmiSt);
    }
    if (owner != ctx->Bus.Ee) {
        ctx->WriteErrors++;
        WdfWaitLockRelease(ctx->BusLock);
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return STATUS_ACCESS_DENIED;
    }

    /* Reuse cached 4 KiB single-APID channel map under BusLock to avoid per-write TLB shootdowns */
    if (ctx->CachedChnlVa == NULL || ctx->CachedChnlApid != apid) {
        if (ctx->CachedChnlVa != NULL) {
            MmUnmapIoSpace(ctx->CachedChnlVa, 0x1000U);
            ctx->CachedChnlVa = NULL;
        }
        chPa.QuadPart = (LONGLONG)(UKE_SPMI_PHYS_CHNLS + ((ULONGLONG)apid * UKE_SPMI_V7_CHNLS_STRIDE));
        chVa = (PUCHAR)MmMapIoSpaceEx(chPa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
        if (chVa == NULL) {
            ctx->WriteErrors++;
            WdfWaitLockRelease(ctx->BusLock);
            ExReleaseRundownProtection(&ctx->InterfaceRundown);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ctx->CachedChnlVa = chVa;
        ctx->CachedChnlApid = apid;
    }

    ctx->ActiveChnlVa = ctx->CachedChnlVa;
    ctx->ActiveChnlApid = apid;
    ctx->Bus.ChnlsSpanBytes = (apid + 1U) * UKE_SPMI_V7_CHNLS_STRIDE;
    spmiSt = UkeSpmiWriteBytesApid(&ctx->Bus, apid, RegOff, InBuf, (uke_u32)Len);
    ctx->Bus.ChnlsSpanBytes = 0U;
    ctx->ActiveChnlVa = NULL;
    ctx->ActiveChnlApid = 0U;

    status = UkeSpmiMapStatus(spmiSt);
    ctx->TotalWrites += 1ULL;
    if (!NT_SUCCESS(status)) {
        ctx->WriteErrors++;
    }
    WdfWaitLockRelease(ctx->BusLock);
    ExReleaseRundownProtection(&ctx->InterfaceRundown);
    return status;
}

static NTSTATUS UkeSpmiBusIfFindApid(
    _In_ PVOID Context,
    _In_ UINT8 Sid,
    _In_ UINT8 PeriphId,
    _Out_ PULONG OutApid,
    _Out_opt_ PUINT8 OutOwner
)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    uke_u32 apid = UKE_SPMI_INVALID_APID;
    uke_u8 owner = 0xFFU;
    UKE_SPMI_STATUS spmiSt;

    if (ctx == NULL || OutApid == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!ExAcquireRundownProtection(&ctx->InterfaceRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (InterlockedCompareExchange(&ctx->HwReady, 1L, 1L) != 1L) {
        WdfWaitLockRelease(ctx->BusLock);
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return STATUS_DEVICE_NOT_READY;
    }

    spmiSt = UkeSpmiFindApid(&ctx->Bus, Sid, PeriphId, &apid, &owner);
    WdfWaitLockRelease(ctx->BusLock);
    ExReleaseRundownProtection(&ctx->InterfaceRundown);

    *OutApid = apid;
    if (OutOwner != NULL) {
        *OutOwner = owner;
    }
    return UkeSpmiMapStatus(spmiSt);
}

static NTSTATUS UkeSpmiBusIfGetInfo(
    _In_ PVOID Context,
    _Out_ PULONG OutCoreId,
    _Out_ PULONG OutHwApidCount
)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    if (ctx == NULL || OutCoreId == NULL || OutHwApidCount == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ExAcquireRundownProtection(&ctx->InterfaceRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (InterlockedCompareExchange(&ctx->HwReady, 1L, 1L) != 1L) {
        ExReleaseRundownProtection(&ctx->InterfaceRundown);
        return STATUS_DEVICE_NOT_READY;
    }
    *OutCoreId = ctx->SpmiCoreId;
    *OutHwApidCount = ctx->HwApidCount;
    ExReleaseRundownProtection(&ctx->InterfaceRundown);
    return STATUS_SUCCESS;
}

static ULONG UkeSpmiIrqRead(const UKE_SPMI_IRQ_CHANNEL *Channel, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Channel->Va + Offset));
}

static VOID UkeSpmiIrqWrite(const UKE_SPMI_IRQ_CHANNEL *Channel, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Channel->Va + Offset), Value);
}

/* BusLock serializes this borrowed channel page with peer WriteBytes and observer IO. */
static UKE_SPMI_STATUS UkeSpmiIrqPmicWrite(PUKE_SPMI_BUS_CTX Ctx, UKE_SPMI_IRQ_CHANNEL *Channel,
                                         UCHAR Register, const UCHAR *Data, ULONG Bytes)
{
    UKE_SPMI_STATUS status;
    Ctx->ActiveChnlVa = Channel->Va;
    Ctx->ActiveChnlApid = Channel->Apid;
    Ctx->Bus.ChnlsSpanBytes = (Channel->Apid + 1U) * UKE_SPMI_V7_CHNLS_STRIDE;
    status = UkeSpmiWriteBytesApid(&Ctx->Bus, Channel->Apid, Register, Data, Bytes);
    Ctx->Bus.ChnlsSpanBytes = 0U;
    Ctx->ActiveChnlVa = NULL;
    Ctx->ActiveChnlApid = 0U;
    return status;
}

static BOOLEAN UkeSpmiIrqConfigure(PUKE_SPMI_BUS_CTX Ctx, UKE_SPMI_IRQ_CHANNEL *Channel)
{
    UCHAR config[3];
    if (UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_SET_TYPE,
                            Channel->SavedConfig, sizeof(config)) != UKE_SPMI_OK ||
        UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_EN_SET,
                            &Channel->SavedEnable, 1U) != UKE_SPMI_OK) {
        return FALSE;
    }
    /* ACC_ENABLE gates the whole APID. Leave APIDs with other enabled PMIC
     * sources to their existing owner, even if the channel belongs to EE0. */
    if ((Channel->SavedEnable & ~Channel->Mask) != 0U) {
        return FALSE;
    }
    Channel->ConfigSaved = TRUE;
    UkeSpmiIrqWrite(Channel, UKE_SPMI_IRQ_ACC_ENABLE, 0U);
    for (ULONG i = 0U; i < ARRAYSIZE(config); ++i) {
        config[i] = (UCHAR)(Channel->SavedConfig[i] | Channel->Mask);
    }
    if (UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_EN_CLR, &Channel->Mask, 1U) != UKE_SPMI_OK ||
        UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_SET_TYPE, config, sizeof(config)) != UKE_SPMI_OK ||
        UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_LATCHED_CLR, &Channel->Mask, 1U) != UKE_SPMI_OK ||
        UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_EN_SET, &Channel->Mask, 1U) != UKE_SPMI_OK) {
        return FALSE;
    }
    {
        UCHAR observed[3];
        UCHAR enabled;
        return UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_SET_TYPE,
                                   observed, sizeof(observed)) == UKE_SPMI_OK &&
               RtlCompareMemory(observed, config, sizeof(config)) == sizeof(config) &&
               UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_EN_SET,
                                   &enabled, 1U) == UKE_SPMI_OK && enabled == Channel->Mask;
    }
}

static BOOLEAN UkeSpmiIrqSetGates(WDFINTERRUPT Interrupt, WDFCONTEXT Context)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(WdfInterruptGetDevice(Interrupt));
    ULONG bits = (ULONG)(ULONG_PTR)Context;
    BOOLEAN armed = bits != 0U && ctx->IrqStormFallback == 0 && ctx->IrqConnected != 0;
    for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
        UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
        if (armed && channel->Va != NULL && channel->ConfigSaved && (bits & (1U << i)) != 0U) {
            UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_ACC_ENABLE, 1U);
            if (UkeSpmiIrqRead(channel, UKE_SPMI_IRQ_ACC_ENABLE) != 1U) {
                armed = FALSE;
                InterlockedExchange(&ctx->IrqStormFallback, 1);
            }
        }
    }
    if (!armed) {
        for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
            UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
            if (channel->Va != NULL && channel->ConfigSaved) {
                UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_ACC_ENABLE, 0U);
            }
        }
    }
    InterlockedExchange(&ctx->IrqArmed, armed ? 1 : 0);
    return TRUE;
}

static VOID UkeSpmiIrqDetachLocked(PUKE_SPMI_BUS_CTX Ctx, BOOLEAN RestoreGate)
{
    if (Ctx->Interrupt != NULL && Ctx->IrqConnected != 0) {
        (void)WdfInterruptSynchronize(Ctx->Interrupt, UkeSpmiIrqSetGates, NULL);
    }
    InterlockedExchange(&Ctx->IrqArmed, 0);
    InterlockedExchange(&Ctx->IrqPending, 0);
    Ctx->IrqNotify = NULL;
    Ctx->IrqClient = NULL;
    for (ULONG i = 0U; i < ARRAYSIZE(Ctx->IrqChannels); ++i) {
        UKE_SPMI_IRQ_CHANNEL *channel = &Ctx->IrqChannels[i];
        if (channel->Va == NULL) {
            continue;
        }
        if (channel->ConfigSaved) {
            UCHAR enabled = (UCHAR)(channel->SavedEnable & channel->Mask);
            UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_ACC_ENABLE, 0U);
            (void)UkeSpmiIrqPmicWrite(Ctx, channel, UKE_SPMI_PMIC_INT_EN_CLR, &channel->Mask, 1U);
            (void)UkeSpmiIrqPmicWrite(Ctx, channel, UKE_SPMI_PMIC_INT_SET_TYPE,
                                    channel->SavedConfig, sizeof(channel->SavedConfig));
            if (enabled != 0U) {
                (void)UkeSpmiIrqPmicWrite(Ctx, channel, UKE_SPMI_PMIC_INT_EN_SET, &enabled, 1U);
            }
            if (RestoreGate && Ctx->IrqStormFallback == 0) {
                UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_ACC_ENABLE, channel->SavedGate);
            }
        }
        MmUnmapIoSpace(channel->Va, UKE_SPMI_V7_CHNLS_STRIDE);
        channel->Va = NULL;
        channel->ConfigSaved = FALSE;
        channel->ResumePending = FALSE;
    }
}

static NTSTATUS UkeSpmiIrqSubscribe(PVOID Context, PFN_UKE_SPMI_IRQ_NOTIFY Notify, PVOID Client)
{
    static const UKE_SPMI_IRQ_CHANNEL keys[] = {
        { UKE_SPMI_BUTTON_PON_APID, 0U, 0x13U, 0xC0U, NULL, 0U, {0U}, 0U, FALSE, FALSE, 0 },
        { UKE_SPMI_BUTTON_GPIO_APID, 1U, 0x8DU, 0x01U, NULL, 0U, {0U}, 0U, FALSE, FALSE, 0 }
    };
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    if (Notify == NULL || Client == NULL || !ExAcquireRundownProtection(&ctx->InterfaceRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (ctx->Interrupt == NULL || ctx->IrqConnected == 0 || ctx->IrqStormFallback != 0 ||
        ctx->IrqNotify != NULL || ctx->HwReady == 0) {
        goto Exit;
    }
    for (ULONG i = 0U; i < ARRAYSIZE(keys); ++i) {
        UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
        PHYSICAL_ADDRESS pa;
        uke_u32 apid;
        uke_u8 owner;
        *channel = keys[i];
        if (UkeSpmiFindApid(&ctx->Bus, channel->Sid, channel->Periph, &apid, &owner) != UKE_SPMI_OK ||
            !UkeSpmiIrqAuthorized(ctx->Bus.Ee, owner,
                UkeSpmiBusMmioRead32(ctx, UkeSpmiRegionCore, UKE_SPMI_CORE_APID_MAP_OFF + apid * 4U),
                apid, channel->Apid)) {
            goto Rollback;
        }
        pa.QuadPart = ctx->Regions[UkeSpmiRegionChnls].PhysAddr.QuadPart +
                     (LONGLONG)apid * UKE_SPMI_V7_CHNLS_STRIDE;
        channel->Va = (PUCHAR)MmMapIoSpaceEx(pa, UKE_SPMI_V7_CHNLS_STRIDE, PAGE_READWRITE | PAGE_NOCACHE);
        if (channel->Va == NULL) {
            goto Rollback;
        }
        channel->SavedGate = UkeSpmiIrqRead(channel, UKE_SPMI_IRQ_ACC_ENABLE);
        if (channel->SavedGate > 1U || !UkeSpmiIrqConfigure(ctx, channel)) {
            goto Rollback;
        }
        UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_CLEAR, channel->Mask);
    }
    ctx->IrqClient = Client;
    ctx->IrqNotify = Notify;
    (void)WdfInterruptSynchronize(ctx->Interrupt, UkeSpmiIrqSetGates, (PVOID)(ULONG_PTR)3U);
    if (ctx->IrqArmed != 0) {
        status = STATUS_SUCCESS;
        goto Exit;
    }
Rollback:
    UkeSpmiIrqDetachLocked(ctx, TRUE);
    if (ctx->IrqStormFallback != 0) {
        WdfWorkItemEnqueue(ctx->IrqWorker);
    }
Exit:
    WdfWaitLockRelease(ctx->BusLock);
    ExReleaseRundownProtection(&ctx->InterfaceRundown);
    return status;
}

static VOID UkeSpmiIrqUnsubscribe(PVOID Context, PVOID Client)
{
    PUKE_SPMI_BUS_CTX ctx = (PUKE_SPMI_BUS_CTX)Context;
    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (ctx->IrqClient == Client && Client != NULL) {
        UkeSpmiIrqDetachLocked(ctx, TRUE);
    }
    WdfWaitLockRelease(ctx->BusLock);
}

static BOOLEAN UkeSpmiEvtInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageId)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(WdfInterruptGetDevice(Interrupt));
    ULONG pending = 0;
    UNREFERENCED_PARAMETER(MessageId);

    if (ctx->IrqStormFallback != 0) {
        (void)WdfInterruptQueueWorkItemForIsr(Interrupt);
        return TRUE;
    }
    if (ctx->IrqArmed != 0) {
        for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
            UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
            ULONG summary = READ_REGISTER_ULONG((volatile ULONG *)(ctx->IrqOwnerVa +
                            UkeSpmiIrqOwnerOffset(0, channel->Apid)));
            if (summary != 0xFFFFFFFFU && (summary & (1U << (channel->Apid % 32U))) != 0U) {
                ULONG match = UkeSpmiIrqPending(channel->Apid, summary,
                              UkeSpmiIrqRead(channel, UKE_SPMI_IRQ_STATUS), channel->Mask);
                if (match != 0U) {
                    /* Hold the APID until PASSIVE can clear the PMIC latch. */
                    UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_ACC_ENABLE, 0U);
                    UkeSpmiIrqWrite(channel, UKE_SPMI_IRQ_CLEAR, match);
                    (void)InterlockedOr(&channel->PendingMask, (LONG)match);
                    pending |= 1U << i;
                }
            }
        }
    }
    if (UkeSpmiIrqStorm(&ctx->IrqEmpty, pending)) {
        InterlockedExchange(&ctx->IrqStormFallback, 1);
        if (ctx->IrqArmed != 0) {
            (void)UkeSpmiIrqSetGates(Interrupt, NULL);
        }
        pending |= UKE_SPMI_BUTTON_IRQ_LOST;
    }
    if (pending != 0U) {
        InterlockedOr(&ctx->IrqPending, (LONG)pending);
        (void)WdfInterruptQueueWorkItemForIsr(Interrupt);
    }
    return TRUE;
}

static VOID UkeSpmiEvtInterruptWork(WDFINTERRUPT Interrupt, WDFOBJECT Device)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(Device);
    WdfWorkItemEnqueue(ctx->IrqWorker);
}

static VOID UkeSpmiEvtIrqWorker(WDFWORKITEM WorkItem)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(WdfWorkItemGetParentObject(WorkItem));
    ULONG pending;
    PFN_UKE_SPMI_IRQ_NOTIFY notifyFn = NULL;
    PVOID notifyClient = NULL;
    ULONG notifyMask = 0U;
    BOOLEAN publishTelemetry = FALSE;

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    pending = (ULONG)InterlockedExchange(&ctx->IrqPending, 0);
    if (ctx->IrqArmed != 0 && ctx->IrqNotify != NULL) {
        for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
            UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
            if ((pending & (1U << i)) != 0U) {
                UCHAR match = (UCHAR)InterlockedExchange(&channel->PendingMask, 0);
                if (match != 0U && UkeSpmiIrqPmicWrite(ctx, channel, UKE_SPMI_PMIC_INT_LATCHED_CLR,
                                                      &match, 1U) != UKE_SPMI_OK) {
                    InterlockedExchange(&ctx->IrqStormFallback, 1);
                }
            }
        }
        if (ctx->IrqStormFallback == 0 && pending != 0U) {
            (void)WdfInterruptSynchronize(ctx->Interrupt, UkeSpmiIrqSetGates,
                                          (PVOID)(ULONG_PTR)(pending & 3U));
            notifyFn = ctx->IrqNotify;
            notifyClient = ctx->IrqClient;
            notifyMask = pending;
        }
    }
    if (ctx->IrqStormFallback != 0) {
        if (ctx->IrqNotify != NULL) {
            notifyFn = ctx->IrqNotify;
            notifyClient = ctx->IrqClient;
            notifyMask = UKE_SPMI_BUTTON_IRQ_LOST;
            UkeSpmiIrqDetachLocked(ctx, FALSE);
        }
        if (ctx->IrqConnected != 0) {
            WdfInterruptReportInactive(ctx->Interrupt);
            WdfInterruptDisable(ctx->Interrupt);
        }
        publishTelemetry = TRUE;
    }
    WdfWaitLockRelease(ctx->BusLock);

    if (notifyFn != NULL && notifyMask != 0U) {
        notifyFn(notifyClient, notifyMask);
    }
    if (publishTelemetry) {
        UkeSpmiBusPublishTelemetry(ctx);
    }
}

static NTSTATUS UkeSpmiEvtInterruptEnable(WDFINTERRUPT Interrupt, WDFDEVICE Device)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    UNREFERENCED_PARAMETER(Interrupt);
    ctx->IrqEmpty = 0U;
    InterlockedExchange(&ctx->IrqConnected, 1);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeSpmiEvtInterruptDisable(WDFINTERRUPT Interrupt, WDFDEVICE Device)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    if (ctx->IrqArmed != 0) {
        (void)UkeSpmiIrqSetGates(Interrupt, NULL);
    }
    InterlockedExchange(&ctx->IrqConnected, 0);
    return STATUS_SUCCESS;
}

/* The child normally unsubscribes on D0 exit. A subscription that outlives a
 * parent D-state transition still owns the two PMIC masks and APID gates. */
static EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED UkeSpmiD0ExitPreInterrupts;
static NTSTATUS UkeSpmiD0ExitPreInterrupts(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    WdfWaitLockAcquire(ctx->BusLock, NULL);
    for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
        UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
        channel->ResumePending = TargetState != WdfPowerDeviceD3Final &&
                                 channel->ConfigSaved && ctx->IrqArmed != 0;
    }
    WdfWaitLockRelease(ctx->BusLock);
    return STATUS_SUCCESS;
}

static BOOLEAN UkeSpmiIrqRestoreChannel(PUKE_SPMI_BUS_CTX Ctx, UKE_SPMI_IRQ_CHANNEL *Channel)
{
    UCHAR config[3];
    UCHAR enabled;
    if (UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_SET_TYPE,
                            config, sizeof(config)) != UKE_SPMI_OK ||
        UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_EN_SET,
                            &enabled, 1U) != UKE_SPMI_OK ||
        (enabled & ~Channel->Mask) != 0U) {
        return FALSE;
    }
    if ((config[0] & config[1] & config[2] & Channel->Mask) != Channel->Mask) {
        for (ULONG i = 0; i < ARRAYSIZE(config); ++i) {
            config[i] |= Channel->Mask;
        }
        if (UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_SET_TYPE,
                               config, sizeof(config)) != UKE_SPMI_OK) {
            return FALSE;
        }
    }
    /* A latched edge can be the wake reason. Leave it for the regular ISR. */
    if (enabled != Channel->Mask &&
        UkeSpmiIrqPmicWrite(Ctx, Channel, UKE_SPMI_PMIC_INT_EN_SET,
                           &Channel->Mask, 1U) != UKE_SPMI_OK) {
        return FALSE;
    }
    return UkeSpmiReadBytesApid(&Ctx->Bus, Channel->Apid, UKE_SPMI_PMIC_INT_EN_SET,
                               &enabled, 1U) == UKE_SPMI_OK && enabled == Channel->Mask;
}

static EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED UkeSpmiD0EntryPostInterrupts;
static NTSTATUS UkeSpmiD0EntryPostInterrupts(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    ULONG gates = 0U;
    BOOLEAN restoreFailed = FALSE;
    UNREFERENCED_PARAMETER(PreviousState);

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    if (ctx->IrqConnected != 0 && ctx->IrqNotify != NULL && ctx->IrqStormFallback == 0) {
        for (ULONG i = 0U; i < ARRAYSIZE(ctx->IrqChannels); ++i) {
            UKE_SPMI_IRQ_CHANNEL *channel = &ctx->IrqChannels[i];
            if (channel->ResumePending) {
                channel->ResumePending = FALSE;
                if (UkeSpmiIrqRestoreChannel(ctx, channel)) {
                    gates |= 1U << i;
                } else {
                    restoreFailed = TRUE;
                    break;
                }
            }
        }
        if (gates != 0U && !restoreFailed) {
            (void)WdfInterruptSynchronize(ctx->Interrupt, UkeSpmiIrqSetGates, (PVOID)(ULONG_PTR)gates);
            restoreFailed = ctx->IrqArmed == 0;
            if (!restoreFailed) {
                ++ctx->IrqRestoreCount;
            }
        }
        if (restoreFailed) {
            PFN_UKE_SPMI_IRQ_NOTIFY lostFn = ctx->IrqNotify;
            PVOID lostClient = ctx->IrqClient;
            ++ctx->IrqRestoreErrorCount;
            UkeSpmiIrqDetachLocked(ctx, FALSE);
            WdfWaitLockRelease(ctx->BusLock);
            if (lostFn != NULL) {
                lostFn(lostClient, UKE_SPMI_BUTTON_IRQ_LOST);
            }
            UkeSpmiBusPublishTelemetry(ctx);
            return STATUS_SUCCESS;
        }
    }
    WdfWaitLockRelease(ctx->BusLock);
    if (gates != 0U || restoreFailed) {
        UkeSpmiBusPublishTelemetry(ctx);
    }
    return STATUS_SUCCESS;
}

static BOOLEAN UkeSpmiBusClassifyResource(
    _In_ ULONGLONG physStart,
    _In_ ULONG length,
    _Out_ UKE_SPMI_REGION *outRegion
)
{
    if (physStart == UKE_SPMI_PHYS_CORE) { *outRegion = UkeSpmiRegionCore; return TRUE; }
    if (physStart == UKE_SPMI_PHYS_CNFG) { *outRegion = UkeSpmiRegionCnfg; return TRUE; }
    if (physStart == UKE_SPMI_PHYS_OBSRVR) { *outRegion = UkeSpmiRegionObsrvr; return TRUE; }
    if (physStart == UKE_SPMI_PHYS_CHNLS) { *outRegion = UkeSpmiRegionChnls; return TRUE; }
    if (physStart == UKE_SPMI_PHYS_INTR) { return FALSE; }

    if (length == UKE_SPMI_SPAN_CORE) { *outRegion = UkeSpmiRegionCore; return TRUE; }
    if (length == UKE_SPMI_SPAN_CNFG) { *outRegion = UkeSpmiRegionCnfg; return TRUE; }
    if (length == UKE_SPMI_SPAN_OBSRVR || length == UKE_SPMI_SPAN_OBSRVR_EE) {
        *outRegion = UkeSpmiRegionObsrvr;
        return TRUE;
    }
    if (length == UKE_SPMI_SPAN_CHNLS) { *outRegion = UkeSpmiRegionChnls; return TRUE; }
    return FALSE;
}

static VOID UkeSpmiBusUnmapAll(_Inout_ PUKE_SPMI_BUS_CTX Ctx)
{
    ULONG i;
    if (Ctx->CachedChnlVa != NULL) {
        MmUnmapIoSpace(Ctx->CachedChnlVa, 0x1000U);
        Ctx->CachedChnlVa = NULL;
        Ctx->CachedChnlApid = 0U;
    }
    for (i = 0U; i < ARRAYSIZE(Ctx->Regions); ++i) {
        if (Ctx->Regions[i].Va != NULL) {
            MmUnmapIoSpace(Ctx->Regions[i].Va, Ctx->Regions[i].SpanBytes);
            Ctx->Regions[i].Va = NULL;
        }
        Ctx->Regions[i].SpanBytes = 0U;
        Ctx->Regions[i].PhysAddr.QuadPart = 0;
        Ctx->Regions[i].FromAcpi = FALSE;
    }
    Ctx->ResMappedMask = 0U;
}

static NTSTATUS UkeSpmiBusCreateStaticChild(
    _In_ WDFDEVICE ParentFdo,
    _In_ PUKE_SPMI_BUS_CTX BusCtx,
    _In_ PCWSTR HardwareIdStr,
    _In_ PCWSTR InstanceIdStr,
    _In_ PCWSTR DeviceDescStr
)
{
    PWDFDEVICE_INIT pdoInit;
    WDFDEVICE childPdo = NULL;
    UNICODE_STRING devId, instId, desc, loc;
    UKE_SPMI_BUS_INTERFACE busIf;
    WDF_QUERY_INTERFACE_CONFIG qiCfg;
    NTSTATUS status;

    pdoInit = WdfPdoInitAllocate(ParentFdo);
    if (pdoInit == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    WdfDeviceInitSetDeviceType(pdoInit, FILE_DEVICE_BUS_EXTENDER);
    WdfPdoInitSetDefaultLocale(pdoInit, 0x0409U);

    RtlInitUnicodeString(&devId, HardwareIdStr);
    RtlInitUnicodeString(&instId, InstanceIdStr);
    RtlInitUnicodeString(&desc, DeviceDescStr);
    RtlInitUnicodeString(&loc, L"SPMI PMIC Arbiter v7");

    status = WdfPdoInitAssignDeviceID(pdoInit, &devId);
    if (NT_SUCCESS(status)) {
        status = WdfPdoInitAddHardwareID(pdoInit, &devId);
    }
    if (NT_SUCCESS(status)) {
        status = WdfPdoInitAssignInstanceID(pdoInit, &instId);
    }
    if (NT_SUCCESS(status)) {
        status = WdfPdoInitAddDeviceText(pdoInit, &desc, &loc, 0x0409U);
    }
    if (!NT_SUCCESS(status)) {
        WdfDeviceInitFree(pdoInit);
        return status;
    }

    status = WdfDeviceCreate(&pdoInit, WDF_NO_OBJECT_ATTRIBUTES, &childPdo);
    if (!NT_SUCCESS(status)) {
        if (pdoInit != NULL) {
            WdfDeviceInitFree(pdoInit);
        }
        return status;
    }

    RtlZeroMemory(&busIf, sizeof(busIf));
    busIf.InterfaceHeader.Size = (USHORT)sizeof(busIf);
    busIf.InterfaceHeader.Version = UKE_SPMI_BUS_INTERFACE_VERSION;
    busIf.InterfaceHeader.Context = BusCtx;
    busIf.InterfaceHeader.InterfaceReference = UkeSpmiBusIfReference;
    busIf.InterfaceHeader.InterfaceDereference = UkeSpmiBusIfDereference;
    busIf.ReadBytes = UkeSpmiBusIfReadBytes;
    busIf.FindApid = UkeSpmiBusIfFindApid;
    busIf.GetBusInfo = UkeSpmiBusIfGetInfo;

    WDF_QUERY_INTERFACE_CONFIG_INIT(
        &qiCfg,
        (PINTERFACE)&busIf,
        &GUID_UKE_SPMI_BUS_INTERFACE,
        NULL
    );
    status = WdfDeviceAddQueryInterface(childPdo, &qiCfg);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(childPdo);
        return status;
    }

    {
        const UNICODE_STRING buttonsId = RTL_CONSTANT_STRING(L"UKE\\SPMI_BUTTONS");
        if (RtlEqualUnicodeString(&devId, &buttonsId, TRUE)) {
            UKE_SPMI_BUTTON_IRQ_INTERFACE irqIf = {0};
            irqIf.Header = busIf.InterfaceHeader;
            irqIf.Header.Size = (USHORT)sizeof(irqIf);
            irqIf.Header.Version = UKE_SPMI_BUTTON_IRQ_VERSION;
            irqIf.Subscribe = UkeSpmiIrqSubscribe;
            irqIf.Unsubscribe = UkeSpmiIrqUnsubscribe;
            WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg, (PINTERFACE)&irqIf, &GUID_UKE_SPMI_BUTTON_IRQ_INTERFACE, NULL);
            status = WdfDeviceAddQueryInterface(childPdo, &qiCfg);
            if (!NT_SUCCESS(status)) {
                WdfObjectDelete(childPdo);
                return status;
            }
        }
    }
    status = WdfFdoAddStaticChild(ParentFdo, childPdo);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(childPdo);
        return status;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    static const ULONGLONG fallbackPhys[4] = {
        UKE_SPMI_PHYS_CORE,
        UKE_SPMI_PHYS_CNFG,
        UKE_SPMI_PHYS_OBSRVR,
        UKE_SPMI_PHYS_CHNLS
    };
    static const ULONG maxMapSpan[4] = {
        UKE_SPMI_SPAN_CORE,
        UKE_SPMI_SPAN_CNFG,
        UKE_SPMI_SPAN_OBSRVR_EE,
        0U
    };
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;
    UKE_SPMI_STATUS spmiSt;

    PCM_PARTIAL_RESOURCE_DESCRIPTOR irqRaw = NULL;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR irqTranslated = NULL;
    PHYSICAL_ADDRESS intrPa = {0};
    BOOLEAN validChannelSpan = FALSE;
    ctx->Interrupt = NULL;
    ctx->IrqOwnerVa = NULL;
    InterlockedExchange(&ctx->IrqStormFallback, 0);

    WdfWaitLockAcquire(ctx->BusLock, NULL);
    InterlockedExchange(&ctx->HwReady, 0L);
    UkeSpmiBusUnmapAll(ctx);
    ctx->ResAcpiMask = 0U;
    ctx->SpmiCoreId = 0U;
    ctx->HwApidCount = 0U;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        UKE_SPMI_REGION region;

        if (desc != NULL && desc->Type == CmResourceTypeInterrupt) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR raw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
            if (raw != NULL && raw->Type == CmResourceTypeInterrupt &&
                raw->u.Interrupt.Vector == UKE_SPMI_IRQ_GSI &&
                (raw->ShareDisposition == CmResourceShareDeviceExclusive ||
                 raw->ShareDisposition == CmResourceShareDriverExclusive) &&
                (raw->Flags & (CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE)) == 0U) {
                irqRaw = raw;
                irqTranslated = desc;
            }
        }
        if (desc != NULL && desc->Type == CmResourceTypeMemory &&
            desc->u.Memory.Start.QuadPart == UKE_SPMI_PHYS_INTR &&
            desc->u.Memory.Length == UKE_SPMI_SPAN_INTR) {
            intrPa = desc->u.Memory.Start;
            ctx->ResAcpiMask |= 1U << 4U;
        }

        if (desc == NULL || desc->Type != CmResourceTypeMemory) {
            continue;
        }
        if (UkeSpmiBusClassifyResource((ULONGLONG)desc->u.Memory.Start.QuadPart, desc->u.Memory.Length, &region)) {
            ULONG idx = (ULONG)region;
            if (!ctx->Regions[idx].FromAcpi) {
                ctx->Regions[idx].PhysAddr = desc->u.Memory.Start;
                ctx->Regions[idx].SpanBytes = desc->u.Memory.Length;
                ctx->Regions[idx].FromAcpi = TRUE;
                if (region == UkeSpmiRegionChnls) {
                    validChannelSpan = desc->u.Memory.Length >=
                        (UKE_SPMI_BUTTON_GPIO_APID + 1U) * UKE_SPMI_V7_CHNLS_STRIDE;
                }
                ctx->ResAcpiMask |= (1U << idx);
            }
        }
    }

    /* Strictly cap mapping to 60KB (CORE 12KB + CNFG 16KB + OBSRVR_EE0 32KB); NEVER map CHNLS */
    for (i = 0U; i < ARRAYSIZE(ctx->Regions); ++i) {
        if (i == (ULONG)UkeSpmiRegionChnls) {
            ctx->Regions[i].Va = NULL;
            ctx->Regions[i].SpanBytes = 0U;
            continue;
        }
        if (!ctx->Regions[i].FromAcpi) {
            ctx->Regions[i].PhysAddr.QuadPart = (LONGLONG)fallbackPhys[i];
            ctx->Regions[i].SpanBytes = maxMapSpan[i];
        } else if (ctx->Regions[i].SpanBytes > maxMapSpan[i]) {
            ctx->Regions[i].SpanBytes = maxMapSpan[i];
        }
        if (ctx->Regions[i].SpanBytes == 0U) {
            continue;
        }
        ctx->Regions[i].Va = (PUCHAR)MmMapIoSpaceEx(
            ctx->Regions[i].PhysAddr,
            ctx->Regions[i].SpanBytes,
            PAGE_READWRITE | PAGE_NOCACHE
        );
        if (ctx->Regions[i].Va == NULL) {
            UkeSpmiBusUnmapAll(ctx);
            WdfWaitLockRelease(ctx->BusLock);
            UkeSpmiBusPublishTelemetry(ctx);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ctx->ResMappedMask |= (1U << i);
    }

    if (UkeSpmiBusInit(
            &ctx->Bus,
            UKE_SPMI_DEFAULT_EE,
            UKE_SPMI_UEFI_MAX_APIDS,
            ctx->Regions[UkeSpmiRegionCore].SpanBytes,
            ctx->Regions[UkeSpmiRegionCnfg].SpanBytes,
            ctx->Regions[UkeSpmiRegionObsrvr].SpanBytes,
            0U,
            &g_UkeSpmiBusMmioOps,
            ctx) != UKE_SPMI_OK) {
        UkeSpmiBusUnmapAll(ctx);
        WdfWaitLockRelease(ctx->BusLock);
        UkeSpmiBusPublishTelemetry(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    ctx->SpmiCoreId = UkeSpmiReadCoreId(&ctx->Bus);
    ctx->DiagStep = 2U;
    if (!UkeSpmiIsV7CoreId(ctx->SpmiCoreId)) {
        UkeSpmiBusUnmapAll(ctx);
        WdfWaitLockRelease(ctx->BusLock);
        UkeSpmiBusPublishTelemetry(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    spmiSt = UkeSpmiScanApids(&ctx->Bus);
    ctx->HwApidCount = ctx->Bus.HwApidCount;
    if (spmiSt != UKE_SPMI_OK) {
        UkeSpmiBusUnmapAll(ctx);
        WdfWaitLockRelease(ctx->BusLock);
        UkeSpmiBusPublishTelemetry(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (intrPa.QuadPart != 0 && irqRaw != NULL && ctx->HwApidCount > UKE_SPMI_BUTTON_GPIO_APID &&
        validChannelSpan &&
        ctx->Regions[UkeSpmiRegionChnls].PhysAddr.QuadPart == UKE_SPMI_PHYS_CHNLS) {
        ctx->IrqOwnerVa = (PUCHAR)MmMapIoSpaceEx(intrPa, UKE_SPMI_SPAN_INTR, PAGE_READONLY | PAGE_NOCACHE);
        if (ctx->IrqOwnerVa != NULL) {
            WDF_INTERRUPT_CONFIG config;
            /* A level IRQ at DIRQL can starve its own DPC during an unknown-source
             * storm. KMDF masks the level line while dispatching a passive ISR. */
            WDF_INTERRUPT_CONFIG_INIT(&config, UkeSpmiEvtInterruptIsr, NULL);
            config.PassiveHandling = TRUE;
            config.EvtInterruptWorkItem = UkeSpmiEvtInterruptWork;
            config.InterruptRaw = irqRaw;
            config.InterruptTranslated = irqTranslated;
            ctx->IrqWakeHint = (irqRaw->Flags & CM_RESOURCE_INTERRUPT_WAKE_HINT) != 0U;
            config.EvtInterruptEnable = UkeSpmiEvtInterruptEnable;
            config.EvtInterruptDisable = UkeSpmiEvtInterruptDisable;
            if (NT_SUCCESS(WdfInterruptCreate(Device, &config, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt))) {
                ctx->ResMappedMask |= 1U << 4U;
            } else {
                MmUnmapIoSpace(ctx->IrqOwnerVa, UKE_SPMI_SPAN_INTR);
                ctx->IrqOwnerVa = NULL;
            }
        }
    }
    ctx->DiagStep = 3U;
    ExReInitializeRundownProtection(&ctx->InterfaceRundown);
    InterlockedExchange(&ctx->HwReady, 1L);
    WdfWaitLockRelease(ctx->BusLock);

    UKE_TRACE_LIFECYCLE(g_UkeSpmiTrace, "PrepareHardware", STATUS_SUCCESS, ctx->HwApidCount);
    UkeSpmiBusPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_SPMI_BUS_CTX ctx = UkeSpmiBusGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->HwReady, 0L);
    ExWaitForRundownProtectionRelease(&ctx->InterfaceRundown);
    if (ctx->Interrupt != NULL) {
        WdfWorkItemFlush(ctx->IrqWorker);
    }
    WdfWaitLockAcquire(ctx->BusLock, NULL);
    UkeSpmiIrqDetachLocked(ctx, FALSE);
    ctx->Interrupt = NULL;
    if (ctx->IrqOwnerVa != NULL) {
        MmUnmapIoSpace(ctx->IrqOwnerVa, UKE_SPMI_SPAN_INTR);
        ctx->IrqOwnerVa = NULL;
    }
    UkeSpmiBusUnmapAll(ctx);
    WdfWaitLockRelease(ctx->BusLock);

    UKE_TRACE_LIFECYCLE(g_UkeSpmiTrace, "ReleaseHardware", STATUS_SUCCESS, (ULONG)ctx->InterfaceRefCount);
    UkeSpmiBusPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    static const struct {
        PCWSTR HwId;
        PCWSTR Desc;
    } kChildren[UKE_SPMI_STATIC_CHILD_COUNT] = {
        { L"UKE\\SPMI_BUTTONS", L"UKE SM7675 SPMI Hardware Buttons" },
        { L"UKE\\SPMI_BATTERY", L"UKE SM7675 SPMI Battery" },
        { L"UKE\\SPMI_RTC",     L"UKE SM7675 SPMI PMIC RTC" }
    };
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE device;
    PUKE_SPMI_BUS_CTX ctx;
    NTSTATUS status;
    ULONG i;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0ExitPreInterruptsDisabled = UkeSpmiD0ExitPreInterrupts;
    pnpCfg.EvtDeviceD0EntryPostInterruptsEnabled = UkeSpmiD0EntryPostInterrupts;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_SPMI_BUS_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeSpmiBusGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->DiagStep = 1U;
    ExInitializeRundownProtection(&ctx->InterfaceRundown);
    ExRundownCompleted(&ctx->InterfaceRundown);

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->BusLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        WDF_WORKITEM_CONFIG config;
        WDF_WORKITEM_CONFIG_INIT(&config, UkeSpmiEvtIrqWorker);
        config.AutomaticSerialization = FALSE;
        status = WdfWorkItemCreate(&config, &attrs, &ctx->IrqWorker);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    for (i = 0U; i < UKE_SPMI_STATIC_CHILD_COUNT; ++i) {
        status = UkeSpmiBusCreateStaticChild(device, ctx, kChildren[i].HwId, L"0", kChildren[i].Desc);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        ctx->ChildCount++;
    }

    /* H7: Publish v2 bus interface + device interface on FDO for peer drivers (uke-usb-phy, uke-wpss). */
    {
        UKE_SPMI_BUS_INTERFACE_V2 fdoIf;
        WDF_QUERY_INTERFACE_CONFIG qiCfg;

        RtlZeroMemory(&fdoIf, sizeof(fdoIf));
        fdoIf.InterfaceHeader.Size = (USHORT)sizeof(fdoIf);
        fdoIf.InterfaceHeader.Version = (USHORT)UKE_SPMI_BUS_INTERFACE_VERSION_2;
        fdoIf.InterfaceHeader.Context = ctx;
        fdoIf.InterfaceHeader.InterfaceReference = UkeSpmiBusIfReference;
        fdoIf.InterfaceHeader.InterfaceDereference = UkeSpmiBusIfDereference;
        fdoIf.ReadBytes = UkeSpmiBusIfReadBytes;
        fdoIf.FindApid = UkeSpmiBusIfFindApid;
        fdoIf.GetBusInfo = UkeSpmiBusIfGetInfo;
        fdoIf.WriteBytes = UkeSpmiBusIfWriteBytes;

        WDF_QUERY_INTERFACE_CONFIG_INIT(
            &qiCfg,
            (PINTERFACE)&fdoIf,
            &GUID_UKE_SPMI_BUS_INTERFACE,
            NULL
        );
        status = WdfDeviceAddQueryInterface(device, &qiCfg);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_SPMI_BUS, NULL);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    UkeSpmiBusPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static VOID EvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeSpmiTrace);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeSpmiTrace);
    UkeSpmiBusInitTelemetryPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    config.EvtDriverUnload = EvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeSpmiTrace);
    }
    return status;
}
