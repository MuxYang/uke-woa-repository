// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4068 4201 4214 4324)
#include <initguid.h>
#include <ntddk.h>
#include <pepfx.h>
#pragma warning(pop)

#include "uke_ppm_idle.h"
#include "uke_ppm_probe_if.h"
#include "../../uke-soc-arb/src/uke_soc_arb_sleep_if.h"
#include "../../common/include/uke/soc_arb_if.h"

#ifndef PNP_DEVICE_NOT_DISABLEABLE
#define PNP_DEVICE_NOT_DISABLEABLE 0x00000020U
#endif

#define UKE_PPM_POOL_TAG            'ppKU'
#define UKE_PPM_REG_PATH_MAX_CHARS  220U
#define UKE_PPM_QTIMER_CTL_BASE     0x17420000ULL
#define UKE_PPM_QTIMER_CTL_SIZE     0x1000U
#define UKE_PPM_QTIMER_FRAME0_BASE  0x17421000ULL
#define UKE_PPM_QTIMER_FRAME0_SIZE  0x1000U
#define UKE_PPM_GICD_BASE           0x17100000ULL
#define UKE_PPM_GICD_SIZE           0x10000U
#define UKE_PPM_GICR_BASE           0x17180000ULL
#define UKE_PPM_GICR_STRIDE         0x40000U
#define UKE_PPM_GICR_SIZE           (UKE_PPM_GICR_STRIDE * UKE_EPSS_CPU_COUNT)
#define UKE_PPM_QTIMER_REG_CNTTIDR  0x08U
#define UKE_PPM_QTIMER_REG_CNTACR0  0x40U
#define UKE_PPM_PSCI_FLAG_SUSPEND   0x00000008U
#define UKE_PPM_PSCI_FLAG_EXT_ID    0x00000010U
#define UKE_PPM_PSCI_FLAG_OSI       0x00000020U

C_ASSERT((PROCESSOR_HALT_VIA_PSCI_CPU_SUSPEND | PROCESSOR_HALT_CACHE_FLUSH_OVERRIDE) ==
         UKE_PPM_HALT_FLAG_POWERDOWN);
C_ASSERT((PROCESSOR_HALT_VIA_PSCI_CPU_SUSPEND | PROCESSOR_HALT_CONTEXT_RETAINED |
          PROCESSOR_HALT_CACHE_COHERENT) == UKE_PPM_HALT_FLAG_RETENTION);

/* GUID_PDC_IDLE_RESILIENCY_ENGAGED is absent from public 26100 headers.
 * Verified against both ARM64 and x64 WDK 26100 PwrTest. */
static const GUID UkePdcResiliency =
    { 0x307bcc77, 0xe09b, 0x43ce, { 0x8d, 0x97, 0x46, 0x75, 0x6f, 0xfb, 0x04, 0xa7 } };

typedef struct _UKE_PPM_DEVICE_EXT {
    PDEVICE_OBJECT Self;
    PDEVICE_OBJECT LowerDevice;
    PVOID ResiliencyRegistration;
    UNICODE_STRING InterfaceName;
    BOOLEAN InterfaceEnabled;
} UKE_PPM_DEVICE_EXT, *PUKE_PPM_DEVICE_EXT;

typedef struct _UKE_PPM_DOMAIN {
    ULONG                 DomainId;
    KSPIN_LOCK            Lock;
    PUCHAR                MmioBase;
    BOOLEAN               MmioValid;
    BOOLEAN               HardwareWriteAllowed;
    UKE_EPSS_DOMAIN_TABLE Hw;

    ULONG                 InitRegEnable;
    ULONG                 InitRegDomainState;
    ULONG                 InitRegDcvsCtrl;
    ULONG                 InitRegPerfLimited;
    ULONG                 InitRegPerfState;
    ULONG                 InitFreqMhz;

    ULONG                 FreqLutRaw[UKE_EPSS_MAX_LUT_ENTRIES];
    ULONG                 VoltLutRaw[UKE_EPSS_MAX_LUT_ENTRIES];

    ULONG                 LastDesiredPerf;
    ULONG                 LastDesiredMin;
    ULONG                 LastDesiredMax;
    ULONG                 LastTargetEpssIdx;
    ULONG                 LastTargetFreqMhz;
    ULONG                 MinTargetFreqMhz;
    ULONG                 MaxTargetFreqMhz;
    ULONG                 MinHwFreqMhz;
    ULONG                 MaxHwFreqMhz;
    ULONG                 LastReadbackPerfReg;
    ULONG                 LastReadbackFreqMhz;
    ULONG                 LastPerfLimitedReg;
    volatile LONG         WriteCount;
    volatile LONG         ReadOnlySkipCount;
} UKE_PPM_DOMAIN, *PUKE_PPM_DOMAIN;

typedef struct _UKE_PPM_CPU {
    ULONG                 CpuIndex;
    ULONG                 DomainId;
    POHANDLE              KernelHandle;
    volatile LONG         WfiArmed;
    BOOLEAN               Prepared;
    BOOLEAN               Registered;
    BOOLEAN               Started;
} UKE_PPM_CPU, *PUKE_PPM_CPU;

typedef struct _UKE_PPM_TRACKED_DEVICE {
    PCWSTR AcpiPath;
    PCWSTR DeviceId;
    PCWSTR PowerName;
    volatile LONG State;
    volatile LONG PowerState;
} UKE_PPM_TRACKED_DEVICE;

/* Stable registry bit positions. Subsystem zero is the union of vetoes. */
static UKE_PPM_TRACKED_DEVICE g_TrackedDevices[] = {
    { L"\\_SB.SPMI", L"ACPI\\UKEM0001", L"SpmiDState", 0, 0 },
    { NULL, L"UKE\\SPMI_BUTTONS", L"ButtonsDState", 0, 0 },
    { NULL, L"UKE\\SPMI_RTC", L"RtcDState", 0, 0 },
    { L"\\_SB.GIO0", L"ACPI\\UKEG0001", L"GpioDState", 0, 0 },
    { NULL, L"ROOT\\UKE_SOC_ARB", L"SocArbDState", 0, 0 },
    { L"\\_SB.GPU0", L"ACPI\\QCOM0732", L"GpuDState", 0, 0 },
    { NULL, L"ACPI\\QCOM0733", L"IrisDState", 0, 0 },
    { NULL, L"ACPI\\UKEW6750", L"WpssDState", 0, 0 },
    { NULL, L"ACPI\\UKEB0002", L"BtDState", 0, 0 },
    { NULL, L"ACPI\\UKEA0001", L"AudioDState", 0, 0 },
    { NULL, L"ACPI\\UKET0001", L"TouchDState", 0, 0 },
    { NULL, L"ACPI\\UKEK0001", L"KbdDState", 0, 0 },
    { NULL, L"ACPI\\UKEL0001", L"BacklightDState", 0, 0 },
    { NULL, L"ACPI\\UKEU0001", L"UsbPhyDState", 0, 0 },
    { NULL, L"ACPI\\UKEI0000", L"I2c0DState", 0, 0 },
    { NULL, L"ACPI\\UKEI0003", L"I2c3DState", 0, 0 },
    { NULL, L"ACPI\\UKEI000A", L"I2cADState", 0, 0 },
    { NULL, L"ACPI\\UKES0004", L"Spi4DState", 0, 0 },
    { NULL, L"ACPI\\UKEU0006", L"Uart6DState", 0, 0 },
    { NULL, L"ACPI\\UKEI0001", L"IrDState", 0, 0 }
};
C_ASSERT(ARRAYSIZE(g_TrackedDevices) == UKE_PPM_DEVICE_COUNT);

typedef struct _UKE_PPM_STATE {
    WCHAR                 ServicePathBuf[UKE_PPM_REG_PATH_MAX_CHARS + 1U];
    UNICODE_STRING        ServicePath;
    PEP_KERNEL_INFORMATION KernelInfo;
    BOOLEAN               PepRegistered;
    NTSTATUS              PepRegisterStatus;
    NTSTATUS              AllowPepPerfStatesStatus;
    ULONG                 ReadOnlyProbe;
    ULONG                 BootStage;

    WORK_QUEUE_ITEM       TelemetryWorkItem;
    KDPC                  TelemetryDpc;
    volatile LONG         PlatformQueries;
    volatile LONG         PlatformTests;
    volatile LONG         PlatformVetoes;
    volatile LONG         PlatformRejected;
    volatile LONG         PlatformPrepares;
    ULONG                 EnableWfiIdle;
    ULONG                 RequireD3Mask;
    volatile LONG         ActiveVetoMask;
    KMUTEX                EpochLock;
    KMUTEX                ProbeLock;
    BOOLEAN               Resiliency;
    volatile LONG         ResiliencyActive;
    volatile LONG         ResiliencyEntries;
    volatile LONG         ResiliencyExits;
    volatile LONG         RpmhArmCount;
    ULONG                 EnableRpmhSleepSet;
    volatile LONG         CoordinatedIdle;
    volatile LONG64       PlatformStartTicks[UKE_PPM_MAX_PLATFORM_STATES];
    KSPIN_LOCK            BlockingLock;
    UKE_PPM_BLOCKING      Blocking[1U + UKE_PPM_DEVICE_COUNT];
    volatile LONG         PlatformEntries[UKE_PPM_MAX_PLATFORM_STATES];
    volatile LONG         PlatformExits[UKE_PPM_MAX_PLATFORM_STATES];
    volatile LONG64       PlatformResidency100ns[UKE_PPM_MAX_PLATFORM_STATES];
    volatile LONG         CsActive;
    volatile LONG         CsEntries;
    volatile LONG         CsExits;
    volatile LONG         SystemEntries;
    volatile LONG         SystemResumes;
    volatile LONG         RpmhStatus;
    volatile LONG         TelemetryQueued;
    volatile LONG         BootTelemetryFlushed;

    UKE_PPM_DOMAIN        Domains[UKE_EPSS_DOMAIN_COUNT];
    UKE_PPM_CPU           Cpus[UKE_EPSS_CPU_COUNT];

    volatile LONG         PreparedCpuMask;
    volatile LONG         RegisteredCpuMask;
    volatile LONG         StartedCpuMask;
    volatile LONG         AbandonedCount;
    volatile LONG         RejectedDeviceCount;
    volatile LONG         QueryCapsCount;
    volatile LONG         QueryPerfCapsCount;
    volatile LONG         QueryDiscreteCount;
    volatile LONG         QueryDomainInfoCount;
    volatile LONG         QueryFeedbackCount;
    volatile LONG         FeedbackReadCount;
    volatile LONG         PerfConstraintsCount;
    volatile LONG         PerfSetCount;
    volatile LONG         PerfSetStateCount;
    volatile LONG         PerfCheckCount;

    /* PSCI / QTimer hardware probe & gated PSCI deep-idle control */
    NTSTATUS              PsciInfoStatus;
    ULONG                 PsciInfoFlags;
    BOOLEAN               PsciCpuSuspendReady;
    ULONG                 QtimerCnttidr;
    ULONG                 QtimerCntacr0;
    BOOLEAN               QtimerProbed;
    ULONG                 EnablePsciOsi;
    NTSTATUS              PsciOsiStatus;
    BOOLEAN               PsciOsiEnabled;
    ULONG                 EnablePsciIdle;
    ULONG                 AllowClusterInS0;
    ULONG                 PsciAutoArmDelayMs;
    ULONG                 RestoreTimerAfterHalt;
    ULONG                 PsciPcStateId;
    KTIMER                LivePsciTimer;
    KDPC                  LivePsciDisarmDpc;
    KTIMER                AutoArmTimer;
    KDPC                  AutoArmDpc;
    WORK_QUEUE_ITEM       AutoArmWorkItem;
    volatile LONG         AutoArmQueued;
    volatile LONG         AutoArmStop;
    volatile LONG         PsciAutoArmed;
    volatile LONG         GicrWakerFixedMask;
    volatile LONG         RuntimePsciCpuMask;
    volatile LONG         RuntimePsciMaxCpuState;
    volatile LONG         RuntimePsciMaxPlatformState;
    volatile LONG         RuntimeAllowClusterInS0;
    volatile LONG         PsciPcAttempts;
    volatile LONG         PsciClusterAttempts;
    volatile LONG         PsciPcSuccess;
    volatile LONG         PsciRailPcSuccess;
    volatile LONG         PsciL3OffSuccess;
    volatile LONG         PsciCxRetSuccess;
    volatile LONG         PsciLlccOffSuccess;
    volatile LONG         PsciPcAborts;
    volatile LONG         PsciPcErrors;
    volatile LONG         PsciPcLastStatus;
    volatile LONG         PsciLastStateId;
    volatile LONG         PsciSuccessCpuMask;
    volatile LONG         PsciAbortCpuMask;
    volatile LONG         PsciCntvCtlBefore;
    volatile LONG         PsciCntvCtlAfter;
    volatile LONG         PsciTimerRestoreCount;
} UKE_PPM_STATE;

static UKE_PPM_STATE g_UkePpm;

static ULONG UkePpmDeviceVetoes(VOID)
{
    return (ULONG)InterlockedCompareExchange(&g_UkePpm.ActiveVetoMask, 0L, 0L);
}

static VOID UkePpmBarrier(VOID)
{
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
}

static ULONG UkePpmReadReg32(_In_ const UKE_PPM_DOMAIN *Dom, _In_ ULONG Offset)
{
    ULONG val = READ_REGISTER_ULONG((volatile ULONG *)(Dom->MmioBase + Offset));
    UkePpmBarrier();
    return val;
}

static VOID UkePpmWriteReg32(_In_ const UKE_PPM_DOMAIN *Dom, _In_ ULONG Offset, _In_ ULONG Value)
{
    UkePpmBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(Dom->MmioBase + Offset), Value);
    UkePpmBarrier();
}

static VOID UkePpmSaveServicePath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }

    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_PPM_REG_PATH_MAX_CHARS) {
        return;
    }

    for (i = 0U; i < charCount; ++i) {
        g_UkePpm.ServicePathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkePpm.ServicePathBuf[charCount] = L'\0';
    g_UkePpm.ServicePath.Buffer = g_UkePpm.ServicePathBuf;
    g_UkePpm.ServicePath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkePpm.ServicePath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static NTSTATUS UkePpmOpenParamsKey(_Out_ PHANDLE ParamsKey)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    UNICODE_STRING paramsSubkey;
    NTSTATUS status;

    *ParamsKey = NULL;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkePpm.ServicePath.Buffer == NULL ||
        g_UkePpm.ServicePath.Length == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkePpm.ServicePath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwCreateKey(&svcKey, KEY_READ | KEY_WRITE, &oaSvc, 0U, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(ParamsKey, KEY_READ | KEY_WRITE, &oaParams, 0U, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(svcKey);
    return status;
}

static ULONG UkePpmReadParamDword(_In_ PCWSTR Name, _In_ ULONG DefaultValue)
{
    HANDLE paramsKey = NULL;
    UNICODE_STRING uName;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16U];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0U;
    NTSTATUS status;

    status = UkePpmOpenParamsKey(&paramsKey);
    if (!NT_SUCCESS(status)) {
        return DefaultValue;
    }

    RtlInitUnicodeString(&uName, Name);
    status = ZwQueryValueKey(
        paramsKey,
        &uName,
        KeyValuePartialInformation,
        info,
        (ULONG)sizeof(buf),
        &resultLen);
    ZwClose(paramsKey);

    if (NT_SUCCESS(status) && info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
        ULONG val = *(const ULONG *)info->Data;
        return val;
    }
    return DefaultValue;
}

static VOID UkePpmWriteParamDword(_In_ HANDLE ParamsKey, _In_ PCWSTR Name, _In_ ULONG Value)
{
    UNICODE_STRING uName;
    RtlInitUnicodeString(&uName, Name);
    (void)ZwSetValueKey(ParamsKey, &uName, 0U, REG_DWORD, &Value, (ULONG)sizeof(Value));
}

static VOID UkePpmWriteParamBinary(
    _In_ HANDLE ParamsKey,
    _In_ PCWSTR Name,
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ ULONG Length)
{
    UNICODE_STRING uName;
    RtlInitUnicodeString(&uName, Name);
    (void)ZwSetValueKey(ParamsKey, &uName, 0U, REG_BINARY, (PVOID)Data, Length);
}

static NTSTATUS UkePpmEnsureAllowPepPerfStates(VOID)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath;
    UNICODE_STRING valName;
    HANDLE keyHandle = NULL;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16U];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resultLen = 0U;
    ULONG enableVal = 1U;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_LEVEL;
    }

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Processor");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwCreateKey(&keyHandle, KEY_READ | KEY_WRITE, &oa, 0U, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlInitUnicodeString(&valName, L"AllowPepPerfStates");
    status = ZwQueryValueKey(
        keyHandle,
        &valName,
        KeyValuePartialInformation,
        info,
        (ULONG)sizeof(buf),
        &resultLen);

    if (!NT_SUCCESS(status) || info->Type != REG_DWORD || info->DataLength != sizeof(ULONG) || (*(const ULONG *)info->Data) == 0U) {
        status = ZwSetValueKey(keyHandle, &valName, 0U, REG_DWORD, &enableVal, (ULONG)sizeof(enableVal));
    } else {
        status = STATUS_SUCCESS;
    }

    ZwClose(keyHandle);
    return status;
}

static NTSTATUS UkePpmOpenDiagKey(_Out_ PHANDLE DiagKey)
{
    HANDLE paramsKey = NULL;
    OBJECT_ATTRIBUTES oaDiag;
    UNICODE_STRING diagSubkey;
    NTSTATUS status;

    *DiagKey = NULL;
    status = UkePpmOpenParamsKey(&paramsKey);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlInitUnicodeString(&diagSubkey, L"Diag");
    InitializeObjectAttributes(&oaDiag, &diagSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
    status = ZwCreateKey(DiagKey, KEY_READ | KEY_WRITE, &oaDiag, 0U, NULL, REG_OPTION_VOLATILE, NULL);
    ZwClose(paramsKey);
    return status;
}

static VOID UkePpmFlushInitTelemetry(VOID)
{
    HANDLE paramsKey = NULL;
    ULONG d;
    static const PCWSTR kDomPrefix[UKE_EPSS_DOMAIN_COUNT] = { L"D0", L"D1", L"D2" };

    if (!NT_SUCCESS(UkePpmOpenDiagKey(&paramsKey))) {
        return;
    }

    UkePpmWriteParamDword(paramsKey, L"PsciCpuIdleAvailable", g_UkePpm.PsciCpuSuspendReady ? 1U : 0U);
    UkePpmWriteParamDword(paramsKey, L"PsciInfoStatus", (ULONG)g_UkePpm.PsciInfoStatus);
    UkePpmWriteParamDword(paramsKey, L"PsciInfoFlags", g_UkePpm.PsciInfoFlags);
    UkePpmWriteParamDword(paramsKey, L"QtimerProbed", g_UkePpm.QtimerProbed ? 1U : 0U);
    UkePpmWriteParamDword(paramsKey, L"QtimerCnttidr", g_UkePpm.QtimerCnttidr);
    UkePpmWriteParamDword(paramsKey, L"QtimerCntacr0", g_UkePpm.QtimerCntacr0);
    UkePpmWriteParamDword(paramsKey, L"EnablePsciOsi", g_UkePpm.EnablePsciOsi);
    UkePpmWriteParamDword(paramsKey, L"PsciOsiStatus", (ULONG)g_UkePpm.PsciOsiStatus);
    UkePpmWriteParamDword(paramsKey, L"PsciOsiEnabled", g_UkePpm.PsciOsiEnabled ? 1U : 0U);
    UkePpmWriteParamDword(paramsKey, L"EnablePsciIdle", g_UkePpm.EnablePsciIdle);
    UkePpmWriteParamDword(paramsKey, L"PsciPcStateId", g_UkePpm.PsciPcStateId);
    UkePpmWriteParamDword(paramsKey, L"ReadOnlyProbe", g_UkePpm.ReadOnlyProbe);
    UkePpmWriteParamDword(paramsKey, L"BootStage", g_UkePpm.BootStage);
    UkePpmWriteParamDword(paramsKey, L"AllowPepPerfStatesStatus", (ULONG)g_UkePpm.AllowPepPerfStatesStatus);
    UkePpmWriteParamDword(paramsKey, L"PepRegistered", g_UkePpm.PepRegistered ? 1U : 0U);
    UkePpmWriteParamDword(paramsKey, L"PepRegisterStatus", (ULONG)g_UkePpm.PepRegisterStatus);

    for (d = 0U; d < UKE_EPSS_DOMAIN_COUNT; ++d) {
        const UKE_PPM_DOMAIN *dom = &g_UkePpm.Domains[d];
        WCHAR nameBuf[48];
        const WCHAR *p = kDomPrefix[d];

        /* Write key domain probe values using simple deterministic names */
        nameBuf[0] = p[0]; nameBuf[1] = p[1]; nameBuf[2] = L'_';

        RtlCopyMemory(&nameBuf[3], L"MmioValid", sizeof(L"MmioValid"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->MmioValid ? 1U : 0U);

        RtlCopyMemory(&nameBuf[3], L"HwWriteAllowed", sizeof(L"HwWriteAllowed"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->HardwareWriteAllowed ? 1U : 0U);

        RtlCopyMemory(&nameBuf[3], L"LutSource", sizeof(L"LutSource"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->Hw.Source);

        RtlCopyMemory(&nameBuf[3], L"StateCount", sizeof(L"StateCount"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->Hw.StateCount);

        RtlCopyMemory(&nameBuf[3], L"HighestMhz", sizeof(L"HighestMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->Hw.HighestFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"LowestMhz", sizeof(L"LowestMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->Hw.LowestFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"InitEnable", sizeof(L"InitEnable"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitRegEnable);

        RtlCopyMemory(&nameBuf[3], L"InitDomState", sizeof(L"InitDomState"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitRegDomainState);

        RtlCopyMemory(&nameBuf[3], L"InitDcvsCtrl", sizeof(L"InitDcvsCtrl"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitRegDcvsCtrl);

        RtlCopyMemory(&nameBuf[3], L"InitPerfLim", sizeof(L"InitPerfLim"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitRegPerfLimited);

        RtlCopyMemory(&nameBuf[3], L"InitPerfSt", sizeof(L"InitPerfSt"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitRegPerfState);

        RtlCopyMemory(&nameBuf[3], L"InitFreqMhz", sizeof(L"InitFreqMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->InitFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"LutRaw", sizeof(L"LutRaw"));
        UkePpmWriteParamBinary(paramsKey, nameBuf, dom->FreqLutRaw, (ULONG)sizeof(dom->FreqLutRaw));

        RtlCopyMemory(&nameBuf[3], L"VoltLutRaw", sizeof(L"VoltLutRaw"));
        UkePpmWriteParamBinary(paramsKey, nameBuf, dom->VoltLutRaw, (ULONG)sizeof(dom->VoltLutRaw));
    }

    ZwClose(paramsKey);
}

static VOID UkePpmFlushRuntimeTelemetry(VOID)
{
    HANDLE paramsKey = NULL;
    ULONG d;
    static const PCWSTR kDomPrefix[UKE_EPSS_DOMAIN_COUNT] = { L"D0", L"D1", L"D2" };

    if (!NT_SUCCESS(UkePpmOpenDiagKey(&paramsKey))) {
        return;
    }

    UNICODE_STRING residencyName = RTL_CONSTANT_STRING(L"PlatformStateResidencyUs");
    ULONGLONG residencyUs =
        (ULONGLONG)InterlockedCompareExchange64(&g_UkePpm.PlatformResidency100ns[0], 0, 0) / 10U;
    ULONG trackedMask = 0U;

    for (d = 0; d < ARRAYSIZE(g_TrackedDevices); ++d) {
        UkePpmWriteParamDword(paramsKey, g_TrackedDevices[d].PowerName, (ULONG)g_TrackedDevices[d].PowerState);
        if (g_TrackedDevices[d].State != UkePpmDeviceEmpty) {
            trackedMask |= 1U << d;
        }
    }
    (void)ZwSetValueKey(paramsKey, &residencyName, 0, REG_QWORD, &residencyUs, sizeof(residencyUs));
    UkePpmWriteParamDword(paramsKey, L"TrackedDeviceMask", trackedMask);
    UkePpmWriteParamDword(paramsKey, L"ActiveDeviceVetoMask", UkePpmDeviceVetoes());
    UkePpmWriteParamDword(paramsKey, L"PlatformQueries", (ULONG)g_UkePpm.PlatformQueries);
    UkePpmWriteParamDword(paramsKey, L"PlatformTests", (ULONG)g_UkePpm.PlatformTests);
    UkePpmWriteParamDword(paramsKey, L"PlatformVetoes", (ULONG)g_UkePpm.PlatformVetoes);
    UkePpmWriteParamDword(paramsKey, L"PlatformRejected", (ULONG)g_UkePpm.PlatformRejected);
    UkePpmWriteParamDword(paramsKey, L"PlatformPrepares", (ULONG)g_UkePpm.PlatformPrepares);
    UkePpmWriteParamDword(paramsKey, L"DripsEntryCount", (ULONG)g_UkePpm.PlatformEntries[0]);
    UkePpmWriteParamDword(paramsKey, L"DripsExitCount", (ULONG)g_UkePpm.PlatformExits[0]);
    UkePpmWriteParamDword(paramsKey, L"L3OffEntryCount", (ULONG)g_UkePpm.PlatformEntries[1]);
    UkePpmWriteParamDword(paramsKey, L"CxRetEntryCount", (ULONG)g_UkePpm.PlatformEntries[2]);
    UkePpmWriteParamDword(paramsKey, L"LlccOffEntryCount", (ULONG)g_UkePpm.PlatformEntries[3]);
    UkePpmWriteParamDword(paramsKey, L"CsEnterCount", (ULONG)g_UkePpm.CsEntries);
    UkePpmWriteParamDword(paramsKey, L"CsExitCount", (ULONG)g_UkePpm.CsExits);
    UkePpmWriteParamDword(paramsKey, L"SystemEnterCount", (ULONG)g_UkePpm.SystemEntries);
    UkePpmWriteParamDword(paramsKey, L"SystemResumeCount", (ULONG)g_UkePpm.SystemResumes);
    UkePpmWriteParamDword(paramsKey, L"ResiliencyEntries", (ULONG)g_UkePpm.ResiliencyEntries);
    UkePpmWriteParamDword(paramsKey, L"ResiliencyExits", (ULONG)g_UkePpm.ResiliencyExits);
    UkePpmWriteParamDword(paramsKey, L"RpmhSleepSetArmCount", (ULONG)g_UkePpm.RpmhArmCount);
    UkePpmWriteParamDword(paramsKey, L"RpmhSleepSetStatus", (ULONG)g_UkePpm.RpmhStatus);

    UkePpmWriteParamDword(paramsKey, L"PreparedCpuMask", (ULONG)g_UkePpm.PreparedCpuMask);
    UkePpmWriteParamDword(paramsKey, L"RegisteredCpuMask", (ULONG)g_UkePpm.RegisteredCpuMask);
    UkePpmWriteParamDword(paramsKey, L"StartedCpuMask", (ULONG)g_UkePpm.StartedCpuMask);
    UkePpmWriteParamDword(paramsKey, L"RejectedDevCnt", (ULONG)g_UkePpm.RejectedDeviceCount);
    UkePpmWriteParamDword(paramsKey, L"QueryCapsCnt", (ULONG)g_UkePpm.QueryCapsCount);
    UkePpmWriteParamDword(paramsKey, L"QueryPerfCapsCnt", (ULONG)g_UkePpm.QueryPerfCapsCount);
    UkePpmWriteParamDword(paramsKey, L"QueryDiscreteCnt", (ULONG)g_UkePpm.QueryDiscreteCount);
    UkePpmWriteParamDword(paramsKey, L"QueryDomainCnt", (ULONG)g_UkePpm.QueryDomainInfoCount);
    UkePpmWriteParamDword(paramsKey, L"QueryFeedbackCnt", (ULONG)g_UkePpm.QueryFeedbackCount);
    UkePpmWriteParamDword(paramsKey, L"FeedbackReadCnt", (ULONG)g_UkePpm.FeedbackReadCount);
    UkePpmWriteParamDword(paramsKey, L"PerfConstrCnt", (ULONG)g_UkePpm.PerfConstraintsCount);
    UkePpmWriteParamDword(paramsKey, L"PerfSetCnt", (ULONG)g_UkePpm.PerfSetCount);
    UkePpmWriteParamDword(paramsKey, L"PerfSetStateCnt", (ULONG)g_UkePpm.PerfSetStateCount);
    UkePpmWriteParamDword(paramsKey, L"PerfCheckCnt", (ULONG)g_UkePpm.PerfCheckCount);
    UkePpmWriteParamDword(paramsKey, L"PsciPcAttempts", (ULONG)g_UkePpm.PsciPcAttempts);
    UkePpmWriteParamDword(paramsKey, L"PsciClusterAttempts", (ULONG)g_UkePpm.PsciClusterAttempts);
    UkePpmWriteParamDword(paramsKey, L"PsciPcSuccess", (ULONG)g_UkePpm.PsciPcSuccess);
    UkePpmWriteParamDword(paramsKey, L"PsciRailPcSuccess", (ULONG)g_UkePpm.PsciRailPcSuccess);
    UkePpmWriteParamDword(paramsKey, L"PsciL3OffSuccess", (ULONG)g_UkePpm.PsciL3OffSuccess);
    UkePpmWriteParamDword(paramsKey, L"PsciCxRetSuccess", (ULONG)g_UkePpm.PsciCxRetSuccess);
    UkePpmWriteParamDword(paramsKey, L"PsciLlccOffSuccess", (ULONG)g_UkePpm.PsciLlccOffSuccess);
    UkePpmWriteParamDword(paramsKey, L"PsciPcAborts", (ULONG)g_UkePpm.PsciPcAborts);
    UkePpmWriteParamDword(paramsKey, L"PsciPcErrors", (ULONG)g_UkePpm.PsciPcErrors);
    UkePpmWriteParamDword(paramsKey, L"PsciPcLastStatus", (ULONG)g_UkePpm.PsciPcLastStatus);
    UkePpmWriteParamDword(paramsKey, L"PsciLastStateId", (ULONG)g_UkePpm.PsciLastStateId);
    UkePpmWriteParamDword(paramsKey, L"PsciSuccessCpuMask", (ULONG)g_UkePpm.PsciSuccessCpuMask);
    UkePpmWriteParamDword(paramsKey, L"PsciAbortCpuMask", (ULONG)g_UkePpm.PsciAbortCpuMask);
    UkePpmWriteParamDword(paramsKey, L"PsciCntvCtlBefore", (ULONG)g_UkePpm.PsciCntvCtlBefore);
    UkePpmWriteParamDword(paramsKey, L"PsciCntvCtlAfter", (ULONG)g_UkePpm.PsciCntvCtlAfter);
    UkePpmWriteParamDword(paramsKey, L"PsciTimerRestoreCount", (ULONG)g_UkePpm.PsciTimerRestoreCount);
    UkePpmWriteParamDword(paramsKey, L"PsciAutoArmed", (ULONG)g_UkePpm.PsciAutoArmed);
    UkePpmWriteParamDword(paramsKey, L"RuntimeCpuMask", (ULONG)g_UkePpm.RuntimePsciCpuMask);
    UkePpmWriteParamDword(paramsKey, L"GicrWakerFixedMask", (ULONG)g_UkePpm.GicrWakerFixedMask);

    for (d = 0U; d < UKE_EPSS_DOMAIN_COUNT; ++d) {
        UKE_PPM_DOMAIN *dom = &g_UkePpm.Domains[d];
        WCHAR nameBuf[48];
        const WCHAR *p = kDomPrefix[d];
        ULONG curPerfReg = 0U;
        ULONG curFreqMhz = 0U;
        ULONG curDomState = 0U;

        if (dom->MmioValid && dom->MmioBase != NULL) {
            curPerfReg = UkePpmReadReg32(dom, UKE_EPSS_REG_PERF_STATE);
            curDomState = UkePpmReadReg32(dom, UKE_EPSS_REG_DOMAIN_STATE);
            curFreqMhz = UkeEpssFreqForRawPerfReg(&dom->Hw, curPerfReg);
        }

        nameBuf[0] = p[0]; nameBuf[1] = p[1]; nameBuf[2] = L'_';

        RtlCopyMemory(&nameBuf[3], L"WriteCount", sizeof(L"WriteCount"));
        UkePpmWriteParamDword(paramsKey, nameBuf, (ULONG)dom->WriteCount);

        RtlCopyMemory(&nameBuf[3], L"RoSkipCount", sizeof(L"RoSkipCount"));
        UkePpmWriteParamDword(paramsKey, nameBuf, (ULONG)dom->ReadOnlySkipCount);

        RtlCopyMemory(&nameBuf[3], L"LastDesPerf", sizeof(L"LastDesPerf"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->LastDesiredPerf);

        RtlCopyMemory(&nameBuf[3], L"LastTgtIdx", sizeof(L"LastTgtIdx"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->LastTargetEpssIdx);

        RtlCopyMemory(&nameBuf[3], L"LastTgtMhz", sizeof(L"LastTgtMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->LastTargetFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"MinTgtMhz", sizeof(L"MinTgtMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->MinTargetFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"MaxTgtMhz", sizeof(L"MaxTgtMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->MaxTargetFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"MinHwMhz", sizeof(L"MinHwMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->MinHwFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"MaxHwMhz", sizeof(L"MaxHwMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->MaxHwFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"CurPerfReg", sizeof(L"CurPerfReg"));
        UkePpmWriteParamDword(paramsKey, nameBuf, curPerfReg);

        RtlCopyMemory(&nameBuf[3], L"CurDomState", sizeof(L"CurDomState"));
        UkePpmWriteParamDword(paramsKey, nameBuf, curDomState);

        RtlCopyMemory(&nameBuf[3], L"CurFreqMhz", sizeof(L"CurFreqMhz"));
        UkePpmWriteParamDword(paramsKey, nameBuf, curFreqMhz);

        RtlCopyMemory(&nameBuf[3], L"LastPerfLim", sizeof(L"LastPerfLim"));
        UkePpmWriteParamDword(paramsKey, nameBuf, dom->LastPerfLimitedReg);
    }

    ZwClose(paramsKey);
}

static WORKER_THREAD_ROUTINE UkePpmTelemetryWorkItemRoutine;
_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS UkePpmSetRpmhSleepSet(_In_ BOOLEAN Arm)
{
    UNICODE_STRING interfaceGuidName;
    PWSTR paths = NULL;
    IO_STATUS_BLOCK iosb;
    HANDLE target = NULL;
    OBJECT_ATTRIBUTES attrs;
    NTSTATUS status;

    status = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_UKE_SOC_ARB, NULL, 0U, &paths);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (*paths == L'\0') {
        ExFreePool(paths);
        return STATUS_NO_SUCH_DEVICE;
    }
    RtlInitUnicodeString(&interfaceGuidName, paths);
    if (paths[interfaceGuidName.Length / sizeof(WCHAR) + 1U] != L'\0') {
        ExFreePool(paths);
        return STATUS_OBJECT_NAME_COLLISION;
    }
    InitializeObjectAttributes(&attrs, &interfaceGuidName, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateFile(&target, FILE_READ_DATA | SYNCHRONIZE, &attrs, &iosb,
                          NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0U);
    if (NT_SUCCESS(status)) {
        ULONG arm = Arm ? 1U : 0U;
        status = ZwDeviceIoControlFile(target, NULL, NULL, NULL, &iosb,
                                      IOCTL_UKE_ARB_SET_SLEEP_EPOCH, &arm, sizeof(arm), NULL, 0U);
        ZwClose(target);
    }
    ExFreePool(paths);
    return status;
}

static VOID UkePpmTelemetryWorkItemRoutine(_In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    /* A producer marks a running snapshot dirty instead of queuing the
     * embedded work item again while the registry writes are in flight. */
    do {
        InterlockedExchange(&g_UkePpm.TelemetryQueued, 1L);
        UkePpmFlushRuntimeTelemetry();
    } while (InterlockedCompareExchange(&g_UkePpm.TelemetryQueued, 0L, 1L) != 1L);
}

static VOID UkePpmScheduleTelemetryFlush(VOID)
{
    if (!g_UkePpm.PepRegistered) {
        return;
    }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) {
        (void)KeInsertQueueDpc(&g_UkePpm.TelemetryDpc, NULL, NULL);
        return;
    }
    if (InterlockedExchange(&g_UkePpm.TelemetryQueued, 2L) == 0L) {
        ExQueueWorkItem(&g_UkePpm.TelemetryWorkItem, DelayedWorkQueue);
    }
}

static KDEFERRED_ROUTINE UkePpmTelemetryDpc;
static VOID UkePpmTelemetryDpc(
    KDPC *Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(DeferredContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    UkePpmScheduleTelemetryFlush();
}

static PUKE_PPM_CPU UkePpmCpuFromHandle(_In_opt_ PEPHANDLE Handle)
{
    ULONG_PTR p = (ULONG_PTR)Handle;
    ULONG_PTR base = (ULONG_PTR)&g_UkePpm.Cpus[0];
    ULONG_PTR end = (ULONG_PTR)&g_UkePpm.Cpus[UKE_EPSS_CPU_COUNT];
    ULONG idx;

    if (Handle == NULL || p < base || p >= end) {
        return NULL;
    }
    if (((p - base) % sizeof(UKE_PPM_CPU)) != 0U) {
        return NULL;
    }
    idx = (ULONG)((p - base) / sizeof(UKE_PPM_CPU));
    if (idx >= UKE_EPSS_CPU_COUNT) {
        return NULL;
    }
    return &g_UkePpm.Cpus[idx];
}

static VOID UkePpmInitDomains(VOID)
{
    ULONG d;
    for (d = 0U; d < UKE_EPSS_DOMAIN_COUNT; ++d) {
        UKE_PPM_DOMAIN *dom = &g_UkePpm.Domains[d];
        PHYSICAL_ADDRESS physAddr;
        ULONG i;

        dom->DomainId = d;
        KeInitializeSpinLock(&dom->Lock);
        dom->MmioValid = FALSE;
        dom->HardwareWriteAllowed = FALSE;

        physAddr.QuadPart = (LONGLONG)UkeEpssPhysBaseForDomain(d);
        dom->MmioBase = (PUCHAR)MmMapIoSpace(physAddr, UKE_EPSS_MMIO_SIZE, MmNonCached);
        if (dom->MmioBase != NULL) {
            dom->MmioValid = TRUE;
            dom->InitRegEnable = UkePpmReadReg32(dom, UKE_EPSS_REG_ENABLE);
            dom->InitRegDomainState = UkePpmReadReg32(dom, UKE_EPSS_REG_DOMAIN_STATE);
            dom->InitRegDcvsCtrl = UkePpmReadReg32(dom, UKE_EPSS_REG_DCVS_CTRL);
            dom->InitRegPerfLimited = UkePpmReadReg32(dom, UKE_EPSS_REG_INTR_CLR);
            dom->InitRegPerfState = UkePpmReadReg32(dom, UKE_EPSS_REG_PERF_STATE);

            for (i = 0U; i < UKE_EPSS_MAX_LUT_ENTRIES; ++i) {
                dom->FreqLutRaw[i] = UkePpmReadReg32(dom, UKE_EPSS_REG_FREQ_LUT + i * UKE_EPSS_LUT_ROW_SIZE);
                dom->VoltLutRaw[i] = UkePpmReadReg32(dom, UKE_EPSS_REG_VOLT_LUT + i * UKE_EPSS_LUT_ROW_SIZE);
            }

            UkeEpssInitDomainFromRawLut((uke_u32)d, (const uke_u32 *)dom->FreqLutRaw, UKE_EPSS_MAX_LUT_ENTRIES, &dom->Hw);
            dom->InitFreqMhz = UkeEpssFreqForRawPerfReg(&dom->Hw, (uke_u32)dom->InitRegPerfState);
            dom->MinTargetFreqMhz = MAXULONG;
            dom->MaxTargetFreqMhz = 0U;
            dom->MinHwFreqMhz = dom->InitFreqMhz;
            dom->MaxHwFreqMhz = dom->InitFreqMhz;
            dom->LastReadbackPerfReg = dom->InitRegPerfState;
            dom->LastReadbackFreqMhz = dom->InitFreqMhz;
            dom->LastPerfLimitedReg = dom->InitRegPerfLimited;
        } else {
            UkeEpssInitDomainFromRawLut(d, NULL, 0U, &dom->Hw);
            dom->MinTargetFreqMhz = MAXULONG;
            dom->MaxTargetFreqMhz = 0U;
            dom->MinHwFreqMhz = MAXULONG;
            dom->MaxHwFreqMhz = 0U;
        }

        if (g_UkePpm.ReadOnlyProbe == 0U &&
            dom->MmioValid &&
            dom->Hw.Source == UKE_EPSS_LUT_SOURCE_HW) {
            dom->HardwareWriteAllowed = TRUE;
        }
    }

    for (d = 0U; d < UKE_EPSS_CPU_COUNT; ++d) {
        g_UkePpm.Cpus[d].CpuIndex = d;
        g_UkePpm.Cpus[d].DomainId = UkeEpssDomainForCpu(d);
        g_UkePpm.Cpus[d].KernelHandle = NULL;
        g_UkePpm.Cpus[d].Prepared = FALSE;
        g_UkePpm.Cpus[d].Registered = FALSE;
        g_UkePpm.Cpus[d].Started = FALSE;
    }
}

static VOID UkePpmUnmapDomains(VOID)
{
    ULONG d;
    for (d = 0U; d < UKE_EPSS_DOMAIN_COUNT; ++d) {
        if (g_UkePpm.Domains[d].MmioBase != NULL) {
            MmUnmapIoSpace(g_UkePpm.Domains[d].MmioBase, UKE_EPSS_MMIO_SIZE);
            g_UkePpm.Domains[d].MmioBase = NULL;
            g_UkePpm.Domains[d].MmioValid = FALSE;
            g_UkePpm.Domains[d].HardwareWriteAllowed = FALSE;
        }
    }
}

static BOOLEAN UkePpmValidDeviceId(_In_opt_ PCUNICODE_STRING Id)
{
    return Id != NULL && Id->Buffer != NULL && Id->Length >= sizeof(WCHAR) &&
           Id->Length <= Id->MaximumLength && Id->Length % sizeof(WCHAR) == 0U;
}

static BOOLEAN UkePpmMatchDeviceId(_In_opt_ PCUNICODE_STRING DeviceId, _Out_ PULONG OutCpuIdx)
{
    uke_u32 cpuIdx = UKE_U32_MAX;
    if (!UkePpmValidDeviceId(DeviceId)) {
        *OutCpuIdx = MAXULONG;
        return FALSE;
    }
    if (UkeEpssParseDeviceIdCpuIndex(
            (const uke_u16 *)DeviceId->Buffer,
            (uke_size)(DeviceId->Length / sizeof(WCHAR)),
            &cpuIdx) &&
        cpuIdx < UKE_EPSS_CPU_COUNT) {
        *OutCpuIdx = (ULONG)cpuIdx;
        return TRUE;
    }
    *OutCpuIdx = MAXULONG;
    return FALSE;
}

static VOID UkePpmAtomicUpdateMin(_Inout_ ULONG *Target, _In_ ULONG Val)
{
    LONG cur;
    if (Val == 0U) {
        return;
    }
    for (;;) {
        cur = InterlockedCompareExchange((volatile LONG *)Target, 0L, 0L);
        if ((ULONG)cur <= Val) {
            return;
        }
        if (InterlockedCompareExchange((volatile LONG *)Target, (LONG)Val, cur) == cur) {
            return;
        }
    }
}

static VOID UkePpmAtomicUpdateMax(_Inout_ ULONG *Target, _In_ ULONG Val)
{
    LONG cur;
    if (Val == 0U) {
        return;
    }
    for (;;) {
        cur = InterlockedCompareExchange((volatile LONG *)Target, 0L, 0L);
        if ((ULONG)cur >= Val) {
            return;
        }
        if (InterlockedCompareExchange((volatile LONG *)Target, (LONG)Val, cur) == cur) {
            return;
        }
    }
}

static VOID UkePpmApplyTargetIndex(
    _Inout_ UKE_PPM_DOMAIN *Dom,
    _In_ ULONG EpssIdx,
    _In_ ULONG TargetFreqMhz,
    _In_ ULONG MinVal,
    _In_ ULONG MaxVal,
    _In_ ULONG DesVal)
{
    InterlockedExchange((volatile LONG *)&Dom->LastDesiredMin, (LONG)MinVal);
    InterlockedExchange((volatile LONG *)&Dom->LastDesiredMax, (LONG)MaxVal);
    InterlockedExchange((volatile LONG *)&Dom->LastDesiredPerf, (LONG)DesVal);
    InterlockedExchange((volatile LONG *)&Dom->LastTargetEpssIdx, (LONG)EpssIdx);
    InterlockedExchange((volatile LONG *)&Dom->LastTargetFreqMhz, (LONG)TargetFreqMhz);
    UkePpmAtomicUpdateMin(&Dom->MinTargetFreqMhz, TargetFreqMhz);
    UkePpmAtomicUpdateMax(&Dom->MaxTargetFreqMhz, TargetFreqMhz);

    if (Dom->HardwareWriteAllowed &&
        Dom->MmioValid &&
        Dom->MmioBase != NULL &&
        Dom->Hw.Source == UKE_EPSS_LUT_SOURCE_HW &&
        EpssIdx <= Dom->Hw.MaxValidLutIndex) {
        ULONG readbackReg;
        ULONG readbackFreq;
        UkePpmWriteReg32(Dom, UKE_EPSS_REG_PERF_STATE, EpssIdx & 0x3FU);
        readbackReg = UkePpmReadReg32(Dom, UKE_EPSS_REG_PERF_STATE);
        readbackFreq = UkeEpssFreqForRawPerfReg(&Dom->Hw, readbackReg);
        InterlockedExchange((volatile LONG *)&Dom->LastReadbackPerfReg, (LONG)readbackReg);
        InterlockedExchange((volatile LONG *)&Dom->LastReadbackFreqMhz, (LONG)readbackFreq);
        UkePpmAtomicUpdateMin(&Dom->MinHwFreqMhz, readbackFreq);
        UkePpmAtomicUpdateMax(&Dom->MaxHwFreqMhz, readbackFreq);
        InterlockedIncrement(&Dom->WriteCount);
    } else {
        InterlockedIncrement(&Dom->ReadOnlySkipCount);
    }
}

static UKE_PPM_TRACKED_DEVICE *UkePpmDeviceFromId(_In_opt_ PCUNICODE_STRING Id)
{
    if (!UkePpmValidDeviceId(Id)) {
        return NULL;
    }

    for (ULONG i = 0; i < ARRAYSIZE(g_TrackedDevices); ++i) {
        UKE_PPM_TRACKED_DEVICE *dev = &g_TrackedDevices[i];
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, dev->DeviceId);
        if (RtlPrefixUnicodeString(&name, Id, TRUE) &&
            (Id->Length == name.Length || Id->Buffer[name.Length / sizeof(WCHAR)] == L'\\')) {
            return dev;
        }
        if (dev->AcpiPath != NULL) {
            RtlInitUnicodeString(&name, dev->AcpiPath);
            if (RtlEqualUnicodeString(&name, Id, TRUE)) {
                return dev;
            }
        }
    }
    return NULL;
}

static UKE_PPM_TRACKED_DEVICE *UkePpmDeviceFromHandle(PEPHANDLE Handle)
{
    for (ULONG i = 0; i < ARRAYSIZE(g_TrackedDevices); ++i) {
        if (Handle == (PEPHANDLE)&g_TrackedDevices[i] &&
            g_TrackedDevices[i].State != UkePpmDeviceEmpty) {
            return &g_TrackedDevices[i];
        }
    }
    return NULL;
}

/* Power callbacks run at PASSIVE_LEVEL. Serialize IOCTLs here so a rapid
 * exit cannot overtake an arm or be coalesced by the telemetry worker. */
_IRQL_requires_(PASSIVE_LEVEL)
static VOID UkePpmResiliencyChanged(_In_ ULONG Engaged)
{
    ULONG edge;
    KeWaitForSingleObject(&g_UkePpm.EpochLock, Executive, KernelMode, FALSE, NULL);
    edge = UkePpmEpochEdge(g_UkePpm.Resiliency, Engaged);
    if (edge) {
        g_UkePpm.Resiliency = Engaged != 0U;
        if (!Engaged) {
            InterlockedExchange(&g_UkePpm.ResiliencyActive, 0L);
        }
        InterlockedIncrement(Engaged ? &g_UkePpm.ResiliencyEntries : &g_UkePpm.ResiliencyExits);
        if (g_UkePpm.EnableRpmhSleepSet == 1U) {
            NTSTATUS status = UkePpmSetRpmhSleepSet(Engaged != 0U);
            /* The exit snapshot must retain an arm error even when the
             * corresponding idempotent disarm succeeded. */
            if (Engaged || status != STATUS_SUCCESS) {
                InterlockedExchange(&g_UkePpm.RpmhStatus, status);
            }
            if (Engaged && status == STATUS_SUCCESS) {
                InterlockedIncrement(&g_UkePpm.RpmhArmCount);
            }
        }
        if (Engaged) {
            InterlockedExchange(&g_UkePpm.ResiliencyActive, 1L);
        }
    }
    KeReleaseMutex(&g_UkePpm.EpochLock, FALSE);
    if (edge == 2U) {
        UkePpmScheduleTelemetryFlush();
    }
}

static POWER_SETTING_CALLBACK UkePpmSettingChanged;
static NTSTATUS UkePpmSettingChanged(LPCGUID Setting, PVOID Value, ULONG Length, PVOID Context)
{
    ULONG value = 0U;
    UNREFERENCED_PARAMETER(Context);
    if (!IsEqualGUID(Setting, &UkePdcResiliency)) {
        return STATUS_NOT_SUPPORTED;
    }
    if (!Value || (Length != sizeof(BOOLEAN) && Length != sizeof(value))) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(&value, Value, Length);
    if (value > 1U) {
        return STATUS_INVALID_PARAMETER;
    }
    UkePpmResiliencyChanged(value);
    return STATUS_SUCCESS;
}

static VOID UkePpmUnregisterSettings(PUKE_PPM_DEVICE_EXT ext)
{
    if (ext->ResiliencyRegistration != NULL) {
        PoUnregisterPowerSettingCallback(ext->ResiliencyRegistration);
        ext->ResiliencyRegistration = NULL;
        UkePpmResiliencyChanged(0U);
    }
}

static NTSTATUS UkePpmRegisterSettings(PUKE_PPM_DEVICE_EXT ext)
{
    NTSTATUS pdc;
    if (ext->ResiliencyRegistration != NULL) {
        return STATUS_SUCCESS;
    }
    pdc = PoRegisterPowerSettingCallback(ext->Self, &UkePdcResiliency,
        UkePpmSettingChanged, ext, &ext->ResiliencyRegistration);
    if (!NT_SUCCESS(pdc)) {
        InterlockedExchange(&g_UkePpm.RpmhStatus, pdc);
    }
    return STATUS_SUCCESS;
}

static ULONG UkePpmPlatformIdleCount(VOID)
{
    if (g_UkePpm.EnableWfiIdle == 0U) {
        return 0U;
    }
    if (g_UkePpm.PsciCpuSuspendReady && g_UkePpm.PsciOsiEnabled && g_UkePpm.EnablePsciIdle >= 2U) {
        ULONG level = g_UkePpm.EnablePsciIdle;
        if (level > UKE_PPM_MAX_PLATFORM_STATES) {
            level = UKE_PPM_MAX_PLATFORM_STATES;
        }
        return level;
    }
    return 1U;
}

static ULONG UkePpmPlatformVeto(_In_ ULONG Platform)
{
    ULONG veto = UkePpmWfiVetoEx(Platform, UkePpmPlatformIdleCount(),
        (ULONG)InterlockedCompareExchange(&g_UkePpm.RegisteredCpuMask, 0, 0),
        UkePpmDeviceVetoes());
    if (veto == 0U && Platform >= UKE_PPM_PLATFORM_L3_OFF) {
        ULONG maxPlat = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciMaxPlatformState, 0L, 0L);
        ULONG allowS0 = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimeAllowClusterInS0, 0L, 0L);
        if (Platform > maxPlat ||
            (allowS0 == 0U && InterlockedCompareExchange(&g_UkePpm.ResiliencyActive, 0L, 0L) == 0L)) {
            return UKE_PPM_VETO_DEVICE;
        }
    }
    return veto;
}

/* Only DPM changes the veto inputs. Serialize each change with accounting
 * and reset. The high-IRQL idle path reads the inputs without this lock. */
_IRQL_requires_max_(DISPATCH_LEVEL)
static VOID UkePpmUpdateBlockingLocked(_In_ BOOLEAN Reset)
{
    ULONGLONG now = KeQueryInterruptTime();
    ULONG mask = UkePpmDeviceVetoes();
    UkePpmUpdateBlocking(&g_UkePpm.Blocking[0], now, UkePpmPlatformVeto(UKE_PPM_PLATFORM_WFI), Reset);
    for (ULONG i = 0U; i < UKE_PPM_DEVICE_COUNT; ++i) {
        UkePpmUpdateBlocking(&g_UkePpm.Blocking[i + 1U], now, mask & (1U << i), Reset);
    }
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID UkePpmSetRegistered(_In_ ULONG Index, _In_ BOOLEAN Registered)
{
    LONG bit = (LONG)(1U << Index);
    KIRQL irql;
    KeAcquireSpinLock(&g_UkePpm.BlockingLock, &irql);
    if (Registered) {
        InterlockedOr(&g_UkePpm.RegisteredCpuMask, bit);
    } else {
        InterlockedAnd(&g_UkePpm.RegisteredCpuMask, ~bit);
    }
    UkePpmUpdateBlockingLocked(FALSE);
    KeReleaseSpinLock(&g_UkePpm.BlockingLock, irql);
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID UkePpmSetDevicePower(_Inout_ UKE_PPM_TRACKED_DEVICE *Device,
    _In_ DEVICE_POWER_STATE Power)
{
    LONG state = Power == PowerDeviceUnspecified ? UkePpmDeviceEmpty :
                 Power == PowerDeviceD3 ? UkePpmDeviceIdle : UkePpmDeviceActive;
    KIRQL irql;
    KeAcquireSpinLock(&g_UkePpm.BlockingLock, &irql);
    InterlockedExchange(&Device->PowerState, (LONG)Power);
    ULONG bit = 1U << (ULONG)(Device - g_TrackedDevices);
    InterlockedExchange(&Device->State, state);
    if (UkePpmDeviceVetoMask((g_UkePpm.RequireD3Mask & bit) != 0U, (ULONG)state, bit)) {
        InterlockedOr(&g_UkePpm.ActiveVetoMask, (LONG)bit);
    } else {
        InterlockedAnd(&g_UkePpm.ActiveVetoMask, ~(LONG)bit);
    }
    UkePpmUpdateBlockingLocked(FALSE);
    KeReleaseSpinLock(&g_UkePpm.BlockingLock, irql);
}

_IRQL_requires_max_(APC_LEVEL)
static BOOLEAN UkePpmCopySocString(_Inout_ PUNICODE_STRING Destination, _In_z_ PCWSTR Source)
{
    UNICODE_STRING value;
    RtlInitUnicodeString(&value, Source);
    if (Destination->Buffer == NULL || Destination->MaximumLength < value.Length + sizeof(WCHAR)) {
        return FALSE;
    }
    RtlCopyMemory(Destination->Buffer, value.Buffer, value.Length + sizeof(WCHAR));
    Destination->Length = value.Length;
    return TRUE;
}

static ULONG UkePpmSubsystemIndex(_In_opt_ PVOID Handle)
{
    for (ULONG i = 0; i < ARRAYSIZE(g_UkePpm.Blocking); ++i) {
        if (Handle == &g_UkePpm.Blocking[i]) {
            return i;
        }
    }
    return MAXULONG;
}

_IRQL_requires_max_(APC_LEVEL)
static BOOLEAN UkePpmSocNotification(_In_ ULONG Notification, _Inout_ PVOID Data)
{
    KIRQL irql;
    if (!g_UkePpm.EnableWfiIdle) {
        return FALSE;
    }
    switch (Notification) {
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_COUNT: {
        PPEP_QUERY_SOC_SUBSYSTEM_COUNT req = (PPEP_QUERY_SOC_SUBSYSTEM_COUNT)Data;
        req->Flags = 0U;
        req->SubsystemCount = UkePpmSocSupportedEx(req->PlatformIdleStateIndex, UkePpmPlatformIdleCount(), 0U) ?
            ARRAYSIZE(g_UkePpm.Blocking) : 0U;
        return req->SubsystemCount != 0U;
    }
    case PEP_DPM_QUERY_SOC_SUBSYSTEM: {
        PPEP_QUERY_SOC_SUBSYSTEM req = (PPEP_QUERY_SOC_SUBSYSTEM)Data;
        if (!UkePpmSocSupportedEx(req->PlatformIdleStateIndex, UkePpmPlatformIdleCount(), req->SubsystemIndex) ||
            !UkePpmCopySocString(&req->ParentName, L"SM7675") ||
            !UkePpmCopySocString(&req->SubsystemName, req->SubsystemIndex == 0U ?
                L"Platform WFI veto" : g_TrackedDevices[req->SubsystemIndex - 1U].DeviceId)) {
            return FALSE;
        }
        req->SubsystemHandle = &g_UkePpm.Blocking[req->SubsystemIndex];
        req->MetadataCount = 1U;
        req->Flags = 0U;
        return TRUE;
    }
    case PEP_DPM_RESET_SOC_SUBSYSTEM_ACCOUNTING: {
        PPEP_RESET_SOC_SUBSYSTEM_ACCOUNTING req = (PPEP_RESET_SOC_SUBSYSTEM_ACCOUNTING)Data;
        if (!UkePpmSocSupportedEx(req->PlatformIdleStateIndex, UkePpmPlatformIdleCount(), 0U)) {
            return FALSE;
        }
        req->Flags = 0U;
        KeAcquireSpinLock(&g_UkePpm.BlockingLock, &irql);
        UkePpmUpdateBlockingLocked(TRUE);
        KeReleaseSpinLock(&g_UkePpm.BlockingLock, irql);
        return TRUE;
    }
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_BLOCKING_TIME: {
        PPEP_QUERY_SOC_SUBSYSTEM_BLOCKING_TIME req = (PPEP_QUERY_SOC_SUBSYSTEM_BLOCKING_TIME)Data;
        ULONGLONG elapsed;
        ULONG index = UkePpmSubsystemIndex(req->SubsystemHandle);
        if (!UkePpmSocSupportedEx(req->PlatformIdleStateIndex, UkePpmPlatformIdleCount(), index)) {
            return FALSE;
        }
        KeAcquireSpinLock(&g_UkePpm.BlockingLock, &irql);
        elapsed = UkePpmBlockingTime(&g_UkePpm.Blocking[index], KeQueryInterruptTime());
        KeReleaseSpinLock(&g_UkePpm.BlockingLock, irql);
        req->BlockingTime = elapsed;
        req->Flags = 0U;
        return TRUE;
    }
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_METADATA: {
        PPEP_QUERY_SOC_SUBSYSTEM_METADATA req = (PPEP_QUERY_SOC_SUBSYSTEM_METADATA)Data;
        ULONG index = UkePpmSubsystemIndex(req->SubsystemHandle);
        if (!UkePpmSocSupportedEx(req->PlatformIdleStateIndex, UkePpmPlatformIdleCount(), index) ||
            req->MetadataCount != 1U || req->Metadata[0] == NULL) {
            return FALSE;
        }
        req->Flags = 0U;
        return UkePpmCopySocString(&req->Metadata[0]->Key, L"Tracked constraints") &&
               UkePpmCopySocString(&req->Metadata[0]->Value, index == 0U ?
                   L"CPU registration and D3 vetoes" :
                   (g_UkePpm.RequireD3Mask & (1U << (index - 1U))) ? L"D3 required" : L"Monitor only");
    }
    default:
        return FALSE;
    }
}

static PEPCALLBACKNOTIFYDPM UkePepAcceptDeviceNotification;
static BOOLEAN UkePepAcceptDeviceNotification(
    _In_ ULONG Notification,
    _In_ PVOID Data)
{
    if (Data == NULL) {
        return FALSE;
    }

    switch (Notification) {
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_COUNT:
    case PEP_DPM_QUERY_SOC_SUBSYSTEM:
    case PEP_DPM_RESET_SOC_SUBSYSTEM_ACCOUNTING:
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_BLOCKING_TIME:
    case PEP_DPM_QUERY_SOC_SUBSYSTEM_METADATA:
        return UkePpmSocNotification(Notification, Data);

    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE req = (PPEP_PREPARE_DEVICE)Data;
        ULONG cpuIdx = MAXULONG;
        if (UkePpmMatchDeviceId(req->DeviceId, &cpuIdx)) {
            g_UkePpm.Cpus[cpuIdx].Prepared = TRUE;
            InterlockedOr(&g_UkePpm.PreparedCpuMask, (LONG)(1U << cpuIdx));
            req->DeviceAccepted = TRUE;
        } else if (UkePpmDeviceFromId(req->DeviceId) != NULL) {
            req->DeviceAccepted = TRUE;
        } else {
            InterlockedIncrement(&g_UkePpm.RejectedDeviceCount);
            req->DeviceAccepted = FALSE;
        }
        return TRUE;
    }

    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE req = (PPEP_ABANDON_DEVICE)Data;
        ULONG cpuIdx = MAXULONG;
        if (UkePpmMatchDeviceId(req->DeviceId, &cpuIdx)) {
            InterlockedIncrement(&g_UkePpm.AbandonedCount);
            InterlockedAnd(&g_UkePpm.PreparedCpuMask, (LONG)~(1U << cpuIdx));
            g_UkePpm.Cpus[cpuIdx].Prepared = FALSE;
            req->DeviceAccepted = TRUE;
        } else if (UkePpmDeviceFromId(req->DeviceId) != NULL) {
            req->DeviceAccepted = TRUE;
        } else {
            req->DeviceAccepted = FALSE;
        }
        return TRUE;
    }

    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 req = (PPEP_REGISTER_DEVICE_V2)Data;
        ULONG cpuIdx = MAXULONG;
        UKE_PPM_TRACKED_DEVICE *tracked;
        if (req->KernelHandle != NULL && UkePpmMatchDeviceId(req->DeviceId, &cpuIdx)) {
            InterlockedExchangePointer(&g_UkePpm.Cpus[cpuIdx].KernelHandle, req->KernelHandle);
            g_UkePpm.Cpus[cpuIdx].Registered = TRUE;
            req->DeviceHandle = (PEPHANDLE)&g_UkePpm.Cpus[cpuIdx];
            req->DeviceAccepted = PepDeviceAccepted;
            UkePpmSetRegistered(cpuIdx, TRUE);
        } else if (req->KernelHandle != NULL && (tracked = UkePpmDeviceFromId(req->DeviceId)) != NULL) {
            UkePpmSetDevicePower(tracked, PowerDeviceD0);
            req->DeviceHandle = (PEPHANDLE)tracked;
            req->DeviceAccepted = PepDeviceAccepted;
            UkePpmScheduleTelemetryFlush();
        } else {
            InterlockedIncrement(&g_UkePpm.RejectedDeviceCount);
            req->DeviceHandle = NULL;
            req->DeviceAccepted = PepDeviceNotAccepted;
        }
        return TRUE;
    }

    case PEP_DPM_UNREGISTER_DEVICE: {
        PPEP_UNREGISTER_DEVICE req = (PPEP_UNREGISTER_DEVICE)Data;
        PUKE_PPM_CPU cpu = UkePpmCpuFromHandle(req->DeviceHandle);
        UKE_PPM_TRACKED_DEVICE *dev = UkePpmDeviceFromHandle(req->DeviceHandle);
        if (cpu != NULL) {
            LONG mask = (LONG)~(1U << cpu->CpuIndex);
            InterlockedAnd(&g_UkePpm.StartedCpuMask, mask);
            UkePpmSetRegistered(cpu->CpuIndex, FALSE);
            cpu->Registered = FALSE;
            cpu->Started = FALSE;
            InterlockedExchangePointer(&cpu->KernelHandle, NULL);
            return TRUE;
        }
        if (dev != NULL) {
            UkePpmSetDevicePower(dev, PowerDeviceUnspecified);
            UkePpmScheduleTelemetryFlush();
            return TRUE;
        }
        return FALSE;
    }

    case PEP_DPM_DEVICE_STARTED: {
        PPEP_DEVICE_STARTED req = (PPEP_DEVICE_STARTED)Data;
        PUKE_PPM_CPU cpu = UkePpmCpuFromHandle(req->DeviceHandle);
        if (cpu != NULL) {
            LONG bit = (LONG)(1U << cpu->CpuIndex);
            LONG prev = InterlockedOr(&g_UkePpm.StartedCpuMask, bit);
            cpu->Started = TRUE;
            if (((prev | bit) == 0xFFL) &&
                InterlockedCompareExchange(&g_UkePpm.BootTelemetryFlushed, 1L, 0L) == 0L) {
                UkePpmScheduleTelemetryFlush();
            }
            return TRUE;
        }
        return UkePpmDeviceFromHandle(req->DeviceHandle) != NULL;
    }

    case PEP_DPM_DEVICE_POWER_STATE: {
        PPEP_DEVICE_POWER_STATE req = (PPEP_DEVICE_POWER_STATE)Data;
        UKE_PPM_TRACKED_DEVICE *dev = UkePpmDeviceFromHandle(req->DeviceHandle);
        if (dev == NULL && UkePpmCpuFromHandle(req->DeviceHandle) == NULL) {
            return FALSE;
        }
        if (dev != NULL && req->PowerState >= PowerDeviceD0 && req->PowerState <= PowerDeviceD3) {
            UkePpmSetDevicePower(dev, req->PowerState);
        }
        req->Complete = TRUE;
        return TRUE;
    }

    case PEP_DPM_DEVICE_IDLE_CONSTRAINTS: {
        PPEP_DEVICE_PLATFORM_CONSTRAINTS req = (PPEP_DEVICE_PLATFORM_CONSTRAINTS)Data;
        UKE_PPM_TRACKED_DEVICE *dev = UkePpmDeviceFromHandle(req->DeviceHandle);
        if (dev == NULL && UkePpmCpuFromHandle(req->DeviceHandle) == NULL) {
            return FALSE;
        }
        if (req->MinimumDStates == NULL && req->PlatformStateCount != 0U) {
            return FALSE;
        }
        for (ULONG i = 0; i < req->PlatformStateCount; ++i) {
            req->MinimumDStates[i] = (i == UKE_PPM_PLATFORM_WFI &&
                dev != NULL && (g_UkePpm.RequireD3Mask & (1U << (ULONG)(dev - g_TrackedDevices))) != 0U)
                ? PowerDeviceD3 : PowerDeviceUnspecified;
        }
        return TRUE;
    }

    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: {
        PPEP_COMPONENT_PLATFORM_CONSTRAINTS req = (PPEP_COMPONENT_PLATFORM_CONSTRAINTS)Data;
        if (UkePpmDeviceFromHandle(req->DeviceHandle) == NULL &&
            UkePpmCpuFromHandle(req->DeviceHandle) == NULL) {
            return FALSE;
        }
        if (req->MinimumFStates == NULL && req->PlatformStateCount != 0U) {
            return FALSE;
        }
        /* F0 (0) means no deeper component F-state is required for the platform state.
         * Returning PEP_UNSPECIFIED_MINIMUM_STATE (MAXULONG) causes PoFx to mark every
         * component of every accepted device as an unsatisfiable DRIPS blocker. */
        for (ULONG i = 0; i < req->PlatformStateCount; ++i) {
            req->MinimumFStates[i] = 0U;
        }
        return TRUE;
    }

    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: {
        PPEP_NOTIFY_COMPONENT_IDLE_STATE req = (PPEP_NOTIFY_COMPONENT_IDLE_STATE)Data;
        if (UkePpmDeviceFromHandle(req->DeviceHandle) == NULL &&
            UkePpmCpuFromHandle(req->DeviceHandle) == NULL) {
            return FALSE;
        }
        req->Completed = TRUE;
        return TRUE;
    }

    case PEP_DPM_REGISTER_DEBUGGER:
    case PEP_DPM_SYSTEM_LATENCY_UPDATE:
    case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
        /* No debug transport, dump callback, or latency override is owned here. */
        return FALSE;

    default:
        return FALSE;
    }
}

static POHANDLE UkePpmKernelCpu(ULONG Cpu)
{
    return (POHANDLE)InterlockedCompareExchangePointer(&g_UkePpm.Cpus[Cpu].KernelHandle, NULL, NULL);
}

static BOOLEAN UkePpmCopyIdleName(PCWSTR Name, PUSHORT Size, PWSTR Buffer)
{
    UNICODE_STRING name;
    USHORT requiredChars;
    RtlInitUnicodeString(&name, Name);
    /* WDK PEP_PPM_QUERY_STATE_NAME / PEP_PPM_QUERY_VETO_REASON NameSize is in WCHARs including NUL. */
    requiredChars = (USHORT)((name.Length / sizeof(WCHAR)) + 1U);
    if (Buffer != NULL && *Size >= requiredChars) {
        RtlCopyMemory(Buffer, Name, (SIZE_T)requiredChars * sizeof(WCHAR));
    }
    *Size = requiredChars;
    return TRUE;
}

static ULONGLONG UkePpmReadCntvct(VOID)
{
#if defined(_M_ARM64)
    ULONGLONG v;
    __isb(_ARM64_BARRIER_SY);
    v = _ReadStatusReg(ARM64_CNTVCT);
    __isb(_ARM64_BARRIER_SY);
    return v;
#else
    return 0ULL;
#endif
}

static ULONG UkePpmReadCntvCtl(VOID)
{
#if defined(_M_ARM64)
    return (ULONG)_ReadStatusReg(ARM64_SYSREG(3, 3, 14, 3, 1));
#else
    return 0U;
#endif
}

static ULONGLONG UkePpmReadCntvCval(VOID)
{
#if defined(_M_ARM64)
    return (ULONGLONG)_ReadStatusReg(ARM64_SYSREG(3, 3, 14, 3, 2));
#else
    return 0ULL;
#endif
}

static VOID UkePpmRestoreCntv(_In_ ULONGLONG Cval, _In_ ULONG Ctl)
{
#if defined(_M_ARM64)
    _WriteStatusReg(ARM64_SYSREG(3, 3, 14, 3, 2), (__int64)Cval);
    _WriteStatusReg(ARM64_SYSREG(3, 3, 14, 3, 1), (__int64)Ctl);
    __isb(_ARM64_BARRIER_SY);
#else
    UNREFERENCED_PARAMETER(Cval);
    UNREFERENCED_PARAMETER(Ctl);
#endif
}

static KDEFERRED_ROUTINE UkePpmLivePsciDisarmDpc;
static VOID UkePpmLivePsciDisarmDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(DeferredContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedExchange(&g_UkePpm.RuntimePsciCpuMask, 0L);
    InterlockedExchange(&g_UkePpm.RuntimePsciMaxCpuState, 0L);
    InterlockedExchange(&g_UkePpm.RuntimePsciMaxPlatformState, 0L);
    InterlockedExchange(&g_UkePpm.RuntimeAllowClusterInS0, 0L);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS UkePpmSetLivePsci(_In_ const UKE_PPM_LIVE_PSCI_IN *In)
{
    ULONG cpuMask = In->CpuMask & UKE_PPM_CPU_MASK;
    ULONG maxCpu = In->MaxCpuState;
    ULONG maxPlat = In->MaxPlatformState;
    ULONG allowS0 = In->AllowClusterInS0 != 0U ? 1U : 0U;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_LEVEL;
    }
    if (maxCpu >= UKE_PPM_MAX_CPU_STATES || maxPlat >= UKE_PPM_MAX_PLATFORM_STATES ||
        In->DurationMs > UKE_PPM_LIVE_MAX_DURATION_MS) {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&g_UkePpm.ProbeLock, Executive, KernelMode, FALSE, NULL);
    (void)KeCancelTimer(&g_UkePpm.LivePsciTimer);
    /* Disarm first so counter reset and parameter updates cannot observe a torn mask. */
    InterlockedExchange(&g_UkePpm.RuntimePsciCpuMask, 0L);
    InterlockedExchange(&g_UkePpm.RuntimePsciMaxCpuState, 0L);
    InterlockedExchange(&g_UkePpm.RuntimePsciMaxPlatformState, 0L);
    InterlockedExchange(&g_UkePpm.RuntimeAllowClusterInS0, 0L);
    UkePpmBarrier();

    if (In->ResetCounters != 0U) {
        InterlockedExchange(&g_UkePpm.PsciPcAttempts, 0L);
        InterlockedExchange(&g_UkePpm.PsciClusterAttempts, 0L);
        InterlockedExchange(&g_UkePpm.PsciPcSuccess, 0L);
        InterlockedExchange(&g_UkePpm.PsciRailPcSuccess, 0L);
        InterlockedExchange(&g_UkePpm.PsciL3OffSuccess, 0L);
        InterlockedExchange(&g_UkePpm.PsciCxRetSuccess, 0L);
        InterlockedExchange(&g_UkePpm.PsciLlccOffSuccess, 0L);
        InterlockedExchange(&g_UkePpm.PsciPcAborts, 0L);
        InterlockedExchange(&g_UkePpm.PsciPcErrors, 0L);
        InterlockedExchange(&g_UkePpm.PsciPcLastStatus, 0L);
        InterlockedExchange(&g_UkePpm.PsciLastStateId, 0L);
        InterlockedExchange(&g_UkePpm.PsciSuccessCpuMask, 0L);
        InterlockedExchange(&g_UkePpm.PsciAbortCpuMask, 0L);
        InterlockedExchange(&g_UkePpm.PsciTimerRestoreCount, 0L);
    }

    if (cpuMask != 0U && maxCpu != 0U) {
        InterlockedExchange(&g_UkePpm.RuntimeAllowClusterInS0, (LONG)allowS0);
        InterlockedExchange(&g_UkePpm.RuntimePsciMaxPlatformState, (LONG)maxPlat);
        InterlockedExchange(&g_UkePpm.RuntimePsciMaxCpuState, (LONG)maxCpu);
        UkePpmBarrier();
        InterlockedExchange(&g_UkePpm.RuntimePsciCpuMask, (LONG)cpuMask);
        if (In->DurationMs > 0U) {
            LARGE_INTEGER dueTime;
            dueTime.QuadPart = -10000LL * (LONGLONG)In->DurationMs;
            (void)KeSetTimer(&g_UkePpm.LivePsciTimer, dueTime, &g_UkePpm.LivePsciDisarmDpc);
        }
    }

    KeReleaseMutex(&g_UkePpm.ProbeLock, FALSE);
    return STATUS_SUCCESS;
}

static ULONG UkePpmCpuIdleCount(VOID);

static VOID UkePpmGetPsciStats(_Out_ PUKE_PPM_PSCI_STATS_OUT Out)
{
    RtlZeroMemory(Out, sizeof(*Out));
    Out->RuntimeCpuMask = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciCpuMask, 0L, 0L);
    Out->RuntimeMaxCpuState = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciMaxCpuState, 0L, 0L);
    Out->RuntimeMaxPlatformState = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciMaxPlatformState, 0L, 0L);
    Out->AllowClusterInS0 = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimeAllowClusterInS0, 0L, 0L);
    Out->EnablePsciIdle = g_UkePpm.EnablePsciIdle;
    Out->PsciOsiEnabled = g_UkePpm.PsciOsiEnabled ? 1U : 0U;
    Out->CpuIdleCount = UkePpmCpuIdleCount();
    Out->PlatformIdleCount = UkePpmPlatformIdleCount();
    Out->PsciPcAttempts = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciPcAttempts, 0L, 0L);
    Out->PsciClusterAttempts = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciClusterAttempts, 0L, 0L);
    Out->PsciPcSuccess = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciPcSuccess, 0L, 0L);
    Out->PsciRailPcSuccess = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciRailPcSuccess, 0L, 0L);
    Out->PsciL3OffSuccess = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciL3OffSuccess, 0L, 0L);
    Out->PsciCxRetSuccess = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciCxRetSuccess, 0L, 0L);
    Out->PsciLlccOffSuccess = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciLlccOffSuccess, 0L, 0L);
    Out->PsciPcAborts = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciPcAborts, 0L, 0L);
    Out->PsciPcErrors = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciPcErrors, 0L, 0L);
    Out->PsciPcLastStatus = InterlockedCompareExchange(&g_UkePpm.PsciPcLastStatus, 0L, 0L);
    Out->PsciLastStateId = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciLastStateId, 0L, 0L);
    Out->PsciSuccessCpuMask = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciSuccessCpuMask, 0L, 0L);
    Out->PsciAbortCpuMask = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciAbortCpuMask, 0L, 0L);
    Out->PsciTimerRestoreCount = (ULONG)InterlockedCompareExchange(&g_UkePpm.PsciTimerRestoreCount, 0L, 0L);
    Out->DripsEntryCount = (ULONG)InterlockedCompareExchange(&g_UkePpm.PlatformEntries[0], 0L, 0L);
    Out->L3OffEntryCount = (ULONG)InterlockedCompareExchange(&g_UkePpm.PlatformEntries[1], 0L, 0L);
    Out->CxRetEntryCount = (ULONG)InterlockedCompareExchange(&g_UkePpm.PlatformEntries[2], 0L, 0L);
    Out->LlccOffEntryCount = (ULONG)InterlockedCompareExchange(&g_UkePpm.PlatformEntries[3], 0L, 0L);
    Out->ResiliencyActive = (ULONG)InterlockedCompareExchange(&g_UkePpm.ResiliencyActive, 0L, 0L);
    Out->GicrWakerFixedMask = (ULONG)InterlockedCompareExchange(&g_UkePpm.GicrWakerFixedMask, 0L, 0L);
}

static VOID UkePpmDumpGic(_Out_ PUKE_PPM_GIC_DUMP_OUT Out)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR base;
    ULONG i;

    RtlZeroMemory(Out, sizeof(*Out));

    pa.QuadPart = (LONGLONG)UKE_PPM_GICD_BASE;
    base = (PUCHAR)MmMapIoSpaceEx(pa, UKE_PPM_GICD_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (base != NULL) {
        Out->GicdValid = 1U;
        Out->GicdCtlr = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x0000U));
        for (i = 1U; i < 32U && Out->PendingSpiCount < UKE_PPM_MAX_PEND_SPIS; ++i) {
            ULONG pend = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x0200U + i * 4U));
            if (pend != 0U) {
                ULONG en = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x0100U + i * 4U));
                ULONG grp = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x0080U + i * 4U));
                ULONG b;
                for (b = 0U; b < 32U && Out->PendingSpiCount < UKE_PPM_MAX_PEND_SPIS; ++b) {
                    if ((pend & (1U << b)) != 0U) {
                        ULONG irq = i * 32U + b;
                        UKE_PPM_GICD_SPI_INFO *slot = &Out->PendingSpis[Out->PendingSpiCount++];
                        ULONG prioWord = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x0400U + (irq & ~3U)));
                        ULONG rLo = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x6000U + irq * 8U));
                        ULONG rHi = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x6004U + irq * 8U));
                        slot->Irq = irq;
                        slot->Enabled = (en & (1U << b)) != 0U ? 1U : 0U;
                        slot->Group1 = (grp & (1U << b)) != 0U ? 1U : 0U;
                        slot->Priority = (prioWord >> ((irq & 3U) * 8U)) & 0xFFU;
                        slot->Irouter = ((ULONGLONG)rHi << 32) | (ULONGLONG)rLo;
                    }
                }
            }
        }
        MmUnmapIoSpace(base, UKE_PPM_GICD_SIZE);
    }

    pa.QuadPart = (LONGLONG)UKE_PPM_GICR_BASE;
    base = (PUCHAR)MmMapIoSpaceEx(pa, UKE_PPM_GICR_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (base != NULL) {
        Out->GicrValid = 1U;
        for (i = 0U; i < UKE_EPSS_CPU_COUNT; ++i) {
            PUCHAR rd = base + (SIZE_T)i * UKE_PPM_GICR_STRIDE;
            PUCHAR sgi = rd + 0x10000U;
            Out->Gicr[i].TyperLo    = READ_REGISTER_ULONG((volatile ULONG *)(rd + 0x0008U));
            Out->Gicr[i].TyperHi    = READ_REGISTER_ULONG((volatile ULONG *)(rd + 0x000CU));
            Out->Gicr[i].Waker      = READ_REGISTER_ULONG((volatile ULONG *)(rd + 0x0014U));
            Out->Gicr[i].Pwrr       = READ_REGISTER_ULONG((volatile ULONG *)(rd + 0x0024U));
            Out->Gicr[i].IGroupR0   = READ_REGISTER_ULONG((volatile ULONG *)(sgi + 0x0080U));
            Out->Gicr[i].IsEnabler0 = READ_REGISTER_ULONG((volatile ULONG *)(sgi + 0x0100U));
            Out->Gicr[i].IsPendr0   = READ_REGISTER_ULONG((volatile ULONG *)(sgi + 0x0200U));
            Out->Gicr[i].IsActiver0 = READ_REGISTER_ULONG((volatile ULONG *)(sgi + 0x0300U));
        }
        MmUnmapIoSpace(base, UKE_PPM_GICR_SIZE);
    }

    pa.QuadPart = (LONGLONG)UKE_PPM_QTIMER_FRAME0_BASE;
    base = (PUCHAR)MmMapIoSpaceEx(pa, UKE_PPM_QTIMER_FRAME0_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (base != NULL) {
        Out->QtimerFrameValid = 1U;
        Out->QtimerCntpCtl = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x002CU));
        Out->QtimerCntvCtl = READ_REGISTER_ULONG((volatile ULONG *)(base + 0x003CU));
        MmUnmapIoSpace(base, UKE_PPM_QTIMER_FRAME0_SIZE);
    }
}

/*
 * SM7675 boots with GICR_WAKER.ProcessorSleep (bit 1) still set on the shared-L2
 * Silver pair (CPU 0 and CPU 1), and Windows HalpGic3InitializeLocalUnit does not
 * clear it. QHEE rejects PSCI CPU_SUSPEND on any CPU whose redistributor still
 * has ProcessorSleep set, which in turn blocks OSI cluster states (L3/CX/LLCC).
 * Clearing ProcessorSleep on awake CPUs matches Linux gic_enable_redist(true).
 */
_IRQL_requires_(PASSIVE_LEVEL)
static ULONG UkePpmWakeAllGicrs(VOID)
{
    PHYSICAL_ADDRESS pa;
    PUCHAR base;
    ULONG fixedMask = 0U;
    ULONG i;

    pa.QuadPart = (LONGLONG)UKE_PPM_GICR_BASE;
    base = (PUCHAR)MmMapIoSpaceEx(pa, UKE_PPM_GICR_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (base == NULL) {
        return 0U;
    }

    for (i = 0U; i < UKE_EPSS_CPU_COUNT; ++i) {
        volatile ULONG *wakerReg = (volatile ULONG *)(base + (SIZE_T)i * UKE_PPM_GICR_STRIDE + 0x0014U);
        ULONG before = READ_REGISTER_ULONG(wakerReg);
        if ((before & 0x2U) != 0U) {
            ULONG spin;
            UkePpmBarrier();
            WRITE_REGISTER_ULONG(wakerReg, before & ~0x2U);
            UkePpmBarrier();
            for (spin = 0U; spin < 10000U; ++spin) {
                if ((READ_REGISTER_ULONG(wakerReg) & 0x4U) == 0U) {
                    break;
                }
            }
            if ((READ_REGISTER_ULONG(wakerReg) & 0x2U) == 0U) {
                fixedMask |= (1U << i);
            }
        }
    }

    MmUnmapIoSpace(base, UKE_PPM_GICR_SIZE);
    return fixedMask;
}

static WORKER_THREAD_ROUTINE UkePpmAutoArmWorkItemRoutine;
static VOID UkePpmAutoArmWorkItemRoutine(_In_ PVOID Context)
{
    ULONG cpuIdleCnt;
    ULONG platIdleCnt;
    UKE_PPM_LIVE_PSCI_IN liveIn;
    ULONG fixedMask;

    UNREFERENCED_PARAMETER(Context);

    if (InterlockedCompareExchange(&g_UkePpm.AutoArmStop, 0L, 0L) != 0L) {
        return;
    }
    if ((ULONG)InterlockedCompareExchange(&g_UkePpm.StartedCpuMask, 0L, 0L) != UKE_PPM_CPU_MASK) {
        return;
    }
    cpuIdleCnt = UkePpmCpuIdleCount();
    platIdleCnt = UkePpmPlatformIdleCount();
    if (cpuIdleCnt < 2U || !g_UkePpm.PsciCpuSuspendReady) {
        return;
    }

    fixedMask = UkePpmWakeAllGicrs();
    if (fixedMask != 0U) {
        InterlockedOr(&g_UkePpm.GicrWakerFixedMask, (LONG)fixedMask);
    }

    RtlZeroMemory(&liveIn, sizeof(liveIn));
    liveIn.CpuMask = UKE_PPM_CPU_MASK;
    liveIn.MaxCpuState = cpuIdleCnt - 1U;
    liveIn.MaxPlatformState = platIdleCnt > 0U ? (platIdleCnt - 1U) : 0U;
    liveIn.DurationMs = 0U;
    liveIn.ResetCounters = 0U;
    liveIn.AllowClusterInS0 = g_UkePpm.AllowClusterInS0;

    if (NT_SUCCESS(UkePpmSetLivePsci(&liveIn))) {
        InterlockedExchange(&g_UkePpm.PsciAutoArmed, 1L);
        UkePpmScheduleTelemetryFlush();
    }
}

static KDEFERRED_ROUTINE UkePpmAutoArmDpc;
static VOID UkePpmAutoArmDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(DeferredContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (InterlockedCompareExchange(&g_UkePpm.AutoArmStop, 0L, 0L) == 0L &&
        InterlockedCompareExchange(&g_UkePpm.AutoArmQueued, 1L, 0L) == 0L) {
        ExQueueWorkItem(&g_UkePpm.AutoArmWorkItem, DelayedWorkQueue);
    }
}

static ULONG UkePpmCpuIdleCount(VOID)
{
    if (g_UkePpm.EnableWfiIdle == 0U) {
        return 0U;
    }
    if (g_UkePpm.PsciCpuSuspendReady) {
        if (g_UkePpm.PsciOsiEnabled && g_UkePpm.EnablePsciIdle >= 2U) {
            return 3U;
        }
        if (g_UkePpm.EnablePsciIdle >= 1U) {
            return 2U;
        }
    }
    return 1U;
}

_IRQL_requires_(PASSIVE_LEVEL)
static VOID UkePpmProbePsciAndQtimer(VOID)
{
    ULONG flags = 0U;
    ULONG retLen = 0U;
    PHYSICAL_ADDRESS pa;
    PUCHAR base;

    g_UkePpm.PsciInfoStatus = HalQuerySystemInformation(
        HalPsciInformation, sizeof(flags), &flags, &retLen);
    if (NT_SUCCESS(g_UkePpm.PsciInfoStatus) && retLen >= sizeof(flags)) {
        g_UkePpm.PsciInfoFlags = flags;
        g_UkePpm.PsciCpuSuspendReady = (flags & UKE_PPM_PSCI_FLAG_SUSPEND) != 0U;
    }

    pa.QuadPart = (LONGLONG)UKE_PPM_QTIMER_CTL_BASE;
    base = (PUCHAR)MmMapIoSpaceEx(pa, UKE_PPM_QTIMER_CTL_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (base != NULL) {
        g_UkePpm.QtimerCnttidr = READ_REGISTER_ULONG((volatile ULONG *)(base + UKE_PPM_QTIMER_REG_CNTTIDR));
        g_UkePpm.QtimerCntacr0 = READ_REGISTER_ULONG((volatile ULONG *)(base + UKE_PPM_QTIMER_REG_CNTACR0));
        g_UkePpm.QtimerProbed = TRUE;
        MmUnmapIoSpace(base, UKE_PPM_QTIMER_CTL_SIZE);
    }

    g_UkePpm.PsciOsiStatus = STATUS_NOT_SUPPORTED;
    if (g_UkePpm.EnablePsciOsi == 1U && NT_SUCCESS(g_UkePpm.PsciInfoStatus) &&
        (g_UkePpm.PsciInfoFlags & UKE_PPM_PSCI_FLAG_OSI) != 0U) {
        ULONG osiMode = 1U;
        g_UkePpm.PsciOsiStatus = HalSetSystemInformation(
            HalSetPsciSuspendMode, sizeof(osiMode), &osiMode);
        g_UkePpm.PsciOsiEnabled = NT_SUCCESS(g_UkePpm.PsciOsiStatus);
    }
}

_IRQL_requires_max_(HIGH_LEVEL)
static BOOLEAN UkePpmNotifyIdle(_In_opt_ PUKE_PPM_CPU Cpu, _In_ ULONG Notification,
    _Inout_opt_ PVOID Data)
{
    ULONG cpuCount = UkePpmCpuIdleCount();
    ULONG platformCount = UkePpmPlatformIdleCount();

    if (Data == NULL) {
        return FALSE;
    }

    switch (Notification) {
    case PEP_NOTIFY_PPM_LPI_SUPPORTED:
        /* When PEP idle management is enabled, override WFI-only firmware _LPI
         * so PEP owns coordinated platform idle (HW DRIPS) and PSCI deep idle. */
        ((PPEP_PPM_LPI_SUPPORTED)Data)->OverrideLpiStates =
            (g_UkePpm.EnableWfiIdle != 0U) ? TRUE : FALSE;
        return TRUE;

    case PEP_NOTIFY_PPM_QUERY_PLATFORM_STATES:
        ((PPEP_PPM_QUERY_PLATFORM_STATES)Data)->PlatformStateCount = platformCount;
        return TRUE;

    case PEP_NOTIFY_PPM_ENTER_SYSTEM_STATE:
    case PEP_NOTIFY_PPM_RESUME_FROM_SYSTEM_STATE: {
        BOOLEAN entering = Notification == PEP_NOTIFY_PPM_ENTER_SYSTEM_STATE;
        SYSTEM_POWER_STATE target = entering ?
            ((PPEP_PPM_ENTER_SYSTEM_STATE)Data)->TargetState :
            ((PPEP_PPM_RESUME_FROM_SYSTEM_STATE)Data)->TargetState;
        if (entering) {
            InterlockedIncrement(&g_UkePpm.SystemEntries);
        } else {
            InterlockedIncrement(&g_UkePpm.SystemResumes);
        }
        /* The public ABI supplies a system target, with S0 represented by Working. */
        if (target == PowerSystemWorking || g_UkePpm.CsActive != 0) {
            BOOLEAN active = entering && target == PowerSystemWorking;
            ULONG edge = UkePpmCsEdge(TRUE,
                InterlockedExchange(&g_UkePpm.CsActive, active ? 1L : 0L) != 0, active);
            if (edge == 1U) {
                InterlockedIncrement(&g_UkePpm.CsEntries);
            } else if (edge == 2U) {
                InterlockedIncrement(&g_UkePpm.CsExits);
            }
        }
        /* ENTER runs with all CPUs at DISPATCH_LEVEL. PoFx forbids
         * queuing work or DPCs here. Publish once on the resume side. */
        if (!entering && (Cpu == NULL || Cpu->CpuIndex == UKE_PPM_INITIATOR)) {
            UkePpmScheduleTelemetryFlush();
        }
        return TRUE;
    }
    }

    if (g_UkePpm.EnableWfiIdle == 0U) {
        return FALSE;
    }

    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_IDLE_STATES_V2: {
        PPEP_PPM_QUERY_IDLE_STATES_V2 req = (PPEP_PPM_QUERY_IDLE_STATES_V2)Data;
        PEP_PROCESSOR_IDLE_STATE_V2 *state = &req->IdleStates[UKE_PPM_WFI_STATE];
        if (Cpu == NULL || req->Count != cpuCount) {
            return FALSE;
        }
        state->Ulong = 0U;
        state->Interruptible = TRUE;
        state->CacheCoherent = TRUE;
        state->ThreadContextRetained = TRUE;
        state->WakesSpuriously = UKE_PPM_WFI_WAKES_SPURIOUSLY;
        state->Latency = 10U;
        state->BreakEvenDuration = 10U;
        if (cpuCount >= 2U) {
            PEP_PROCESSOR_IDLE_STATE_V2 *pc = &req->IdleStates[UKE_PPM_PSCI_PC_STATE];
            BOOLEAN powerDown = (g_UkePpm.PsciPcStateId & UKE_PPM_PSCI_STATE_POWERDOWN_BIT) != 0U;
            static const ULONG kPcLatency100ns[UKE_EPSS_DOMAIN_COUNT] = { 9000U, 11000U, 12000U };
            static const ULONG kPcBreakEven100ns[UKE_EPSS_DOMAIN_COUNT] = { 32000U, 40110U, 62300U };
            ULONG domIdx = Cpu->DomainId < UKE_EPSS_DOMAIN_COUNT ? Cpu->DomainId : 0U;
            pc->Ulong = 0U;
            pc->Interruptible = TRUE;
            pc->CacheCoherent = powerDown ? FALSE : TRUE;
            pc->ThreadContextRetained = powerDown ? FALSE : TRUE;
            pc->WakesSpuriously = UKE_PPM_WFI_WAKES_SPURIOUSLY;
            pc->Latency = powerDown ? kPcLatency100ns[domIdx] : 1000U;
            pc->BreakEvenDuration = powerDown ? kPcBreakEven100ns[domIdx] : 4000U;
        }
        if (cpuCount >= 3U) {
            PEP_PROCESSOR_IDLE_STATE_V2 *rail = &req->IdleStates[UKE_PPM_PSCI_RAIL_PC_STATE];
            static const ULONG kRailLatency100ns[UKE_EPSS_DOMAIN_COUNT] = { 9000U, 11000U, 13500U };
            static const ULONG kRailBreakEven100ns[UKE_EPSS_DOMAIN_COUNT] = { 67000U, 79510U, 74800U };
            ULONG domIdx = Cpu->DomainId < UKE_EPSS_DOMAIN_COUNT ? Cpu->DomainId : 0U;
            rail->Ulong = 0U;
            rail->Interruptible = TRUE;
            rail->CacheCoherent = FALSE;
            rail->ThreadContextRetained = FALSE;
            rail->WakesSpuriously = UKE_PPM_WFI_WAKES_SPURIOUSLY;
            rail->Latency = kRailLatency100ns[domIdx];
            rail->BreakEvenDuration = kRailBreakEven100ns[domIdx];
        }
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_PLATFORM_STATE: {
        PEP_PPM_QUERY_PLATFORM_STATE *req = (PPEP_PPM_QUERY_PLATFORM_STATE)Data;
        PEP_PLATFORM_IDLE_STATE *state = &req->State;
        ULONG used = 0U;
        static const ULONG kPlatLat[UKE_PPM_MAX_PLATFORM_STATES] = { 10U, 23500U, 28010U, 44000U };
        static const ULONG kPlatBe[UKE_PPM_MAX_PLATFORM_STATES] = { 10U, 91440U, 95000U, 101500U };
        UCHAR minCpuState;
        state->DependencyArrayUsed = 0U;
        if (req->StateIndex >= platformCount ||
            state->DependencyArrayCount < UKE_EPSS_CPU_COUNT - 1U) {
            return FALSE;
        }
        state->InitiatingProcessor = UkePpmKernelCpu(UKE_PPM_INITIATOR);
        if (state->InitiatingProcessor == NULL) {
            return FALSE;
        }
        minCpuState = req->StateIndex == UKE_PPM_PLATFORM_WFI ?
            (UCHAR)UKE_PPM_WFI_STATE : (UCHAR)UKE_PPM_PSCI_RAIL_PC_STATE;
        state->InitiatingState = minCpuState;
        state->Latency = kPlatLat[req->StateIndex];
        state->BreakEvenDuration = kPlatBe[req->StateIndex];
        for (ULONG i = 0; i < UKE_EPSS_CPU_COUNT; ++i) {
            if (i != UKE_PPM_INITIATOR) {
                PEP_PROCESSOR_IDLE_DEPENDENCY *dep = &state->DependencyArray[used++];
                dep->TargetProcessor = UkePpmKernelCpu(i);
                if (dep->TargetProcessor == NULL) {
                    return FALSE;
                }
                dep->ExpectedState = minCpuState;
                dep->AllowDeeperStates = (req->StateIndex == UKE_PPM_PLATFORM_WFI && cpuCount > 1U) ? TRUE : FALSE;
                dep->LooseDependency = UKE_PPM_WFI_LOOSE_DEPENDENCY;
            }
        }
        state->DependencyArrayUsed = used;
        InterlockedExchange(&g_UkePpm.CoordinatedIdle, 0L);
        InterlockedIncrement(&g_UkePpm.PlatformQueries);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_PLATFORM_STATE_RESIDENCIES: {
        PPEP_PPM_PLATFORM_STATE_RESIDENCIES req = (PPEP_PPM_PLATFORM_STATE_RESIDENCIES)Data;
        if (req->Count != platformCount || req->States == NULL) {
            return FALSE;
        }
        for (ULONG i = 0U; i < platformCount; ++i) {
            req->States[i].Residency =
                (ULONGLONG)InterlockedCompareExchange64(&g_UkePpm.PlatformResidency100ns[i], 0, 0);
            req->States[i].TransitionCount =
                (ULONGLONG)(ULONG)InterlockedCompareExchange(&g_UkePpm.PlatformExits[i], 0, 0);
        }
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_COORDINATED_STATES: {
        PPEP_PPM_QUERY_COORDINATED_STATES req = (PPEP_PPM_QUERY_COORDINATED_STATES)Data;
        static const ULONG kCoordLat[UKE_PPM_MAX_PLATFORM_STATES] = { 10U, 23500U, 28010U, 44000U };
        static const ULONG kCoordBe[UKE_PPM_MAX_PLATFORM_STATES] = { 10U, 91440U, 95000U, 101500U };
        if (req->Count != platformCount) {
            return FALSE;
        }
        for (ULONG i = 0U; i < platformCount; ++i) {
            RtlZeroMemory(&req->States[i], sizeof(req->States[i]));
            req->States[i].Latency = kCoordLat[i];
            req->States[i].BreakEvenDuration = kCoordBe[i];
            req->States[i].DependencyCount = UKE_EPSS_CPU_COUNT;
            req->States[i].MaximumDependencySize = (i == UKE_PPM_PLATFORM_WFI) ? cpuCount : 1U;
        }
        /* Accepting QUERY_COORDINATED_STATES selects the V2 idle ABI. */
        InterlockedExchange(&g_UkePpm.CoordinatedIdle, 1L);
        InterlockedIncrement(&g_UkePpm.PlatformQueries);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_COORDINATED_DEPENDENCY: {
        PPEP_PPM_QUERY_COORDINATED_DEPENDENCY req = (PPEP_PPM_QUERY_COORDINATED_DEPENDENCY)Data;
        req->DependencySizeUsed = 0U;
        if (req->StateIndex >= platformCount || req->DependencyIndex >= UKE_EPSS_CPU_COUNT) {
            return FALSE;
        }
        req->TargetProcessor = UkePpmKernelCpu(req->DependencyIndex);
        if (req->TargetProcessor == NULL) {
            return FALSE;
        }
        if (req->StateIndex == UKE_PPM_PLATFORM_WFI) {
            if (req->DependencySize < cpuCount) {
                return FALSE;
            }
            for (UCHAR s = 0U; s < (UCHAR)cpuCount; ++s) {
                req->Options[s].ExpectedStateIndex = s;
                req->Options[s].LooseDependency = UKE_PPM_WFI_LOOSE_DEPENDENCY;
                req->Options[s].InitiatingState = TRUE;
                req->Options[s].DependentState = TRUE;
            }
            req->DependencySizeUsed = cpuCount;
        } else {
            if (req->DependencySize < 1U || cpuCount < 3U) {
                return FALSE;
            }
            req->Options[0].ExpectedStateIndex = (UCHAR)UKE_PPM_PSCI_RAIL_PC_STATE;
            req->Options[0].LooseDependency = UKE_PPM_WFI_LOOSE_DEPENDENCY;
            req->Options[0].InitiatingState = TRUE;
            req->Options[0].DependentState = TRUE;
            req->DependencySizeUsed = 1U;
        }
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_COORDINATED_STATE_NAME:
    case PEP_NOTIFY_PPM_QUERY_PROCESSOR_STATE_NAME: {
        PPEP_PPM_QUERY_STATE_NAME req = (PPEP_PPM_QUERY_STATE_NAME)Data;
        static const PCWSTR kCoordNames[UKE_PPM_MAX_PLATFORM_STATES] = {
            L"Uke Platform WFI", L"SM7675 L3-Off", L"SM7675 CX-Ret", L"SM7675 LLCC-Off"
        };
        static const PCWSTR kCpuNames[UKE_PPM_MAX_CPU_STATES] = {
            L"WFI", L"PSCI pc", L"PSCI rail-pc"
        };
        if (Notification == PEP_NOTIFY_PPM_QUERY_COORDINATED_STATE_NAME) {
            if (req->StateIndex >= platformCount) {
                return FALSE;
            }
            return UkePpmCopyIdleName(kCoordNames[req->StateIndex], &req->NameSize, req->Name);
        }
        if (req->StateIndex >= cpuCount) {
            return FALSE;
        }
        return UkePpmCopyIdleName(kCpuNames[req->StateIndex], &req->NameSize, req->Name);
    }

    case PEP_NOTIFY_PPM_QUERY_VETO_REASONS:
        ((PPEP_PPM_QUERY_VETO_REASONS)Data)->VetoReasonCount = UKE_PPM_VETO_COUNT;
        return TRUE;

    case PEP_NOTIFY_PPM_QUERY_VETO_REASON: {
        PPEP_PPM_QUERY_VETO_REASON req = (PPEP_PPM_QUERY_VETO_REASON)Data;
        switch (req->VetoReason) {
        case UKE_PPM_VETO_TOPOLOGY:
            return UkePpmCopyIdleName(L"Uke CPU topology unavailable", &req->NameSize, req->Name);
        case UKE_PPM_VETO_DEVICE:
            return UkePpmCopyIdleName(L"Uke PMIC RTC active", &req->NameSize, req->Name);
        default:
            return FALSE;
        }
    }

    case PEP_NOTIFY_PPM_TEST_IDLE_STATE: {
        PPEP_PPM_TEST_IDLE_STATE req = (PPEP_PPM_TEST_IDLE_STATE)Data;
        if (!UkePpmValidIdleFull(req->ProcessorState, cpuCount, req->PlatformState, platformCount)) {
            return FALSE;
        }
        req->VetoReason = UkePpmPlatformVeto(req->PlatformState);
        if (req->PlatformState != UKE_PPM_NO_PLATFORM && req->PlatformState < platformCount) {
            InterlockedIncrement(&g_UkePpm.PlatformTests);
            if (req->VetoReason != 0U) {
                InterlockedIncrement(&g_UkePpm.PlatformVetoes);
            }
        }
        return TRUE;
    }

    case PEP_NOTIFY_PPM_IS_PROCESSOR_HALTED:
    case PEP_NOTIFY_PPM_INITIATE_WAKE: {
        UKE_PPM_WAKE wake;
        if (Cpu == NULL) {
            return FALSE;
        }
        wake = UkePpmWfiWake(InterlockedCompareExchange(&Cpu->WfiArmed, 0, 0) != 0);
        if (Notification == PEP_NOTIFY_PPM_IS_PROCESSOR_HALTED) {
            ((PPEP_PPM_IS_PROCESSOR_HALTED)Data)->Halted = wake.Halted;
        } else {
            ((PPEP_PPM_INITIATE_WAKE)Data)->NeedInterruptForCompletion = wake.NeedInterruptForCompletion;
        }
        return TRUE;
    }

    case PEP_NOTIFY_PPM_IDLE_PRE_EXECUTE:
    case PEP_NOTIFY_PPM_IDLE_EXECUTE: {
        PPEP_PPM_IDLE_EXECUTE req = (PPEP_PPM_IDLE_EXECUTE)Data;
        BOOLEAN prepare = Notification == PEP_NOTIFY_PPM_IDLE_PRE_EXECUTE;
        ULONG count = 0U;
        PULONG states = NULL;
        uke_u32 platform;
        if (InterlockedCompareExchange(&g_UkePpm.CoordinatedIdle, 0, 0)) {
            PPEP_PPM_IDLE_EXECUTE_V2 v2 = (PPEP_PPM_IDLE_EXECUTE_V2)Data;
            count = v2->CoordinatedStateCount;
            if (count > 0U && count <= UKE_PPM_MAX_PLATFORM_STATES) {
                states = v2->CoordinatedStates;
            }
        }
        if (Cpu == NULL || !UkePpmResolvePlatformEx(req->PlatformState, count, states, platformCount, &platform) ||
            !(prepare ? UkePpmValidPlatformNotificationFull(req->ProcessorState, cpuCount, platform, platformCount) :
                        UkePpmValidIdleFull(req->ProcessorState, cpuCount, platform, platformCount))) {
            req->Status = STATUS_INVALID_PARAMETER;
            return TRUE;
        }
        if (UkePpmValidPlatformAttemptEx(Cpu->CpuIndex, platform, platformCount) && UkePpmPlatformVeto(platform)) {
            InterlockedIncrement(&g_UkePpm.PlatformRejected);
            req->Status = STATUS_DEVICE_BUSY;
            return TRUE;
        }
        req->Status = STATUS_SUCCESS;
        if (UkePpmStartsResidencyFull(prepare, req->ProcessorState, cpuCount, platform, platformCount)) {
            ULONGLONG nowTicks = UkePpmReadCntvct();
            if (count > 0U && states != NULL) {
                for (ULONG i = 0U; i < count; ++i) {
                    ULONG st = states[i];
                    if (st < platformCount &&
                        InterlockedCompareExchange64(&g_UkePpm.PlatformStartTicks[st], (LONG64)nowTicks, 0) == 0) {
                        InterlockedIncrement(&g_UkePpm.PlatformEntries[st]);
                    }
                }
            } else if (platform < platformCount &&
                InterlockedCompareExchange64(&g_UkePpm.PlatformStartTicks[platform], (LONG64)nowTicks, 0) == 0) {
                InterlockedIncrement(&g_UkePpm.PlatformEntries[platform]);
            }
        }
        if (prepare) {
            if (platform < platformCount) {
                InterlockedIncrement(&g_UkePpm.PlatformPrepares);
            }
            return TRUE;
        }
        /* Preserve PoFx's interrupt mask. */
        {
            ULONG liveMask = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciCpuMask, 0L, 0L);
            ULONG maxCpuSt = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciMaxCpuState, 0L, 0L);
            ULONG maxPlatSt = (ULONG)InterlockedCompareExchange(&g_UkePpm.RuntimePsciMaxPlatformState, 0L, 0L);
            ULONG stateId = UkePpmEffectivePsciStateId(
                Cpu->CpuIndex, req->ProcessorState, platform,
                liveMask, maxCpuSt, maxPlatSt, g_UkePpm.PsciPcStateId);
            if (stateId != 0U && g_UkePpm.KernelInfo.ProcessorHalt != NULL) {
                ULONG haltFlags = UkePpmPsciHaltFlags(stateId);
                ULONG ctlBefore = UkePpmReadCntvCtl();
                ULONGLONG cvalBefore = UkePpmReadCntvCval();
                NTSTATUS haltSt;
                ULONG ctlAfter;

                InterlockedExchange(&Cpu->WfiArmed, 1L);
                UkePpmBarrier();
                haltSt = g_UkePpm.KernelInfo.ProcessorHalt(haltFlags, &stateId, NULL);
                ctlAfter = UkePpmReadCntvCtl();
                if (g_UkePpm.RestoreTimerAfterHalt != 0U &&
                    UkePpmShouldRestoreTimer(ctlBefore, ctlAfter)) {
                    UkePpmRestoreCntv(cvalBefore, ctlBefore);
                    InterlockedIncrement(&g_UkePpm.PsciTimerRestoreCount);
                }
                if (!NT_SUCCESS(haltSt)) {
                    /* PSCI returned without powering down (e.g. PSCI_DENIED or
                     * pending wake). Execute WFI so PoFx does not spin in a
                     * tight SMC loop for the remainder of the idle window. */
                    __wfi();
                }
                InterlockedExchange(&Cpu->WfiArmed, 0L);

                InterlockedIncrement(&g_UkePpm.PsciPcAttempts);
                if (platform >= UKE_PPM_PLATFORM_L3_OFF && platform < platformCount) {
                    InterlockedIncrement(&g_UkePpm.PsciClusterAttempts);
                }
                InterlockedExchange(&g_UkePpm.PsciPcLastStatus, (LONG)haltSt);
                InterlockedExchange(&g_UkePpm.PsciLastStateId, (LONG)stateId);
                InterlockedExchange(&g_UkePpm.PsciCntvCtlBefore, (LONG)ctlBefore);
                InterlockedExchange(&g_UkePpm.PsciCntvCtlAfter, (LONG)ctlAfter);
                if (NT_SUCCESS(haltSt)) {
                    if (Cpu->CpuIndex < UKE_EPSS_CPU_COUNT) {
                        InterlockedOr(&g_UkePpm.PsciSuccessCpuMask, (LONG)(1U << Cpu->CpuIndex));
                    }
                    if (stateId == UKE_PPM_PSCI_STATE_LLCC_OFF) {
                        InterlockedIncrement(&g_UkePpm.PsciLlccOffSuccess);
                    } else if (stateId == UKE_PPM_PSCI_STATE_CX_RET) {
                        InterlockedIncrement(&g_UkePpm.PsciCxRetSuccess);
                    } else if (stateId == UKE_PPM_PSCI_STATE_L3_OFF) {
                        InterlockedIncrement(&g_UkePpm.PsciL3OffSuccess);
                    } else if (stateId == UKE_PPM_PSCI_STATE_RAIL_PC) {
                        InterlockedIncrement(&g_UkePpm.PsciRailPcSuccess);
                    } else {
                        InterlockedIncrement(&g_UkePpm.PsciPcSuccess);
                    }
                } else if (haltSt == STATUS_UNSUCCESSFUL) {
                    if (Cpu->CpuIndex < UKE_EPSS_CPU_COUNT) {
                        InterlockedOr(&g_UkePpm.PsciAbortCpuMask, (LONG)(1U << Cpu->CpuIndex));
                    }
                    InterlockedIncrement(&g_UkePpm.PsciPcAborts);
                } else {
                    InterlockedIncrement(&g_UkePpm.PsciPcErrors);
                }
                return TRUE;
            }
        }
        InterlockedExchange(&Cpu->WfiArmed, 1L);
        UkePpmBarrier();
        __wfi();
        InterlockedExchange(&Cpu->WfiArmed, 0L);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_IDLE_COMPLETE: {
        PPEP_PPM_IDLE_COMPLETE req = (PPEP_PPM_IDLE_COMPLETE)Data;
        ULONG count = 0U;
        PULONG states = NULL;
        uke_u32 platform;
        if (InterlockedCompareExchange(&g_UkePpm.CoordinatedIdle, 0, 0)) {
            PPEP_PPM_IDLE_COMPLETE_V2 v2 = (PPEP_PPM_IDLE_COMPLETE_V2)Data;
            count = v2->CoordinatedStateCount;
            if (count > 0U && count <= UKE_PPM_MAX_PLATFORM_STATES) {
                states = v2->CoordinatedStates;
            }
        }
        if (Cpu == NULL || !UkePpmResolvePlatformEx(req->PlatformState, count, states, platformCount, &platform) ||
            !UkePpmValidPlatformNotificationFull(req->ProcessorState, cpuCount, platform, platformCount)) {
            return FALSE;
        }
        if (count > 0U && states != NULL) {
            ULONGLONG nowTicks = UkePpmReadCntvct();
            for (ULONG i = 0U; i < count; ++i) {
                ULONG st = states[i];
                if (st < platformCount) {
                    LONG64 start = InterlockedExchange64(&g_UkePpm.PlatformStartTicks[st], 0);
                    if (start != 0) {
                        ULONGLONG elapsed = UkePpmResidency100ns((ULONGLONG)start, nowTicks);
                        InterlockedAdd64(&g_UkePpm.PlatformResidency100ns[st], (LONG64)elapsed);
                        InterlockedIncrement(&g_UkePpm.PlatformExits[st]);
                    }
                }
            }
        } else if (platform < platformCount) {
            LONG64 start = InterlockedExchange64(&g_UkePpm.PlatformStartTicks[platform], 0);
            if (start != 0) {
                ULONGLONG elapsed = UkePpmResidency100ns((ULONGLONG)start, UkePpmReadCntvct());
                InterlockedAdd64(&g_UkePpm.PlatformResidency100ns[platform], (LONG64)elapsed);
                InterlockedIncrement(&g_UkePpm.PlatformExits[platform]);
            }
        }
        return TRUE;
    }

    default:
        return FALSE;
    }
}

static PEPCALLBACKNOTIFYPPM UkePepAcceptProcessorNotification;
static BOOLEAN UkePepAcceptProcessorNotification(
    _In_ PEPHANDLE Handle,
    _In_ ULONG Notification,
    _Inout_opt_ PVOID Data)
{
    PUKE_PPM_CPU cpu = UkePpmCpuFromHandle(Handle);
    UKE_PPM_DOMAIN *dom;

    if (cpu == NULL || cpu->DomainId >= UKE_EPSS_DOMAIN_COUNT) {
        return UkePpmNotifyIdle(NULL, Notification, Data);
    }
    dom = &g_UkePpm.Domains[cpu->DomainId];

    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES: {
        PPEP_PPM_QUERY_CAPABILITIES caps = (PPEP_PPM_QUERY_CAPABILITIES)Data;
        if (caps == NULL) {
            return FALSE;
        }
        RtlZeroMemory(caps, sizeof(*caps));
        caps->FeedbackCounterCount = 1U;
        caps->IdleStateCount = UkePpmCpuIdleCount();
        caps->PerformanceStatesSupported = TRUE;
        caps->ParkingSupported = FALSE;
        caps->DiscretePerformanceStateCount = (UCHAR)dom->Hw.StateCount;
        caps->Reserved = 0U;
        InterlockedIncrement(&g_UkePpm.QueryCapsCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS: {
        PPEP_PPM_QUERY_FEEDBACK_COUNTERS fb = (PPEP_PPM_QUERY_FEEDBACK_COUNTERS)Data;
        if (fb == NULL || fb->Count < 1U) {
            return FALSE;
        }
        RtlZeroMemory(&fb->Counters[0], sizeof(fb->Counters[0]));
        fb->Counters[0].Affinitized = 0U;
        fb->Counters[0].Type = PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS;
        fb->Counters[0].Counter = PROCESSOR_FEEDBACK_COUNTER_FREQUENCY;
        fb->Counters[0].DiscountIdle = 0U;
        fb->Counters[0].NominalRate = dom->Hw.NominalFreqMhz;
        InterlockedIncrement(&g_UkePpm.QueryFeedbackCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_FEEDBACK_READ: {
        PPEP_PPM_FEEDBACK_READ read = (PPEP_PPM_FEEDBACK_READ)Data;
        ULONG freqMhz;

        if (read == NULL || read->CounterIndex != 0U) {
            return FALSE;
        }
        if (dom->MmioValid && dom->MmioBase != NULL) {
            ULONG raw320 = UkePpmReadReg32(dom, UKE_EPSS_REG_PERF_STATE);
            freqMhz = UkeEpssFreqForRawPerfReg(&dom->Hw, raw320);
            dom->LastReadbackPerfReg = raw320;
            dom->LastReadbackFreqMhz = freqMhz;
            if (freqMhz > 0U) {
                if (freqMhz < dom->MinHwFreqMhz) {
                    dom->MinHwFreqMhz = freqMhz;
                }
                if (freqMhz > dom->MaxHwFreqMhz) {
                    dom->MaxHwFreqMhz = freqMhz;
                }
            }
        } else {
            freqMhz = dom->Hw.NominalFreqMhz;
        }
        read->InstantaneousValue = (ULONG64)freqMhz;
        InterlockedIncrement(&g_UkePpm.FeedbackReadCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES: {
        PPEP_PPM_QUERY_PERF_CAPABILITIES pc = (PPEP_PPM_QUERY_PERF_CAPABILITIES)Data;
        if (pc == NULL) {
            return FALSE;
        }
        pc->HighestPerformance = dom->Hw.HighestFreqMhz;
        pc->NominalPerformance = dom->Hw.NominalFreqMhz;
        pc->LowestNonlinearPerformance = dom->Hw.LowestNonlinearFreqMhz;
        pc->LowestPerformance = dom->Hw.LowestFreqMhz;
        pc->DomainId = dom->DomainId;
        pc->DomainMembers = dom->Hw.MemberCount;
        InterlockedIncrement(&g_UkePpm.QueryPerfCapsCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO: {
        PPEP_PPM_QUERY_DOMAIN_INFO di = (PPEP_PPM_QUERY_DOMAIN_INFO)Data;
        if (di == NULL) {
            return FALSE;
        }
        di->DomainId = dom->DomainId;
        di->CoordinationType = PROCESSOR_DOMAIN_COORDINATION_SW_ALL;
        di->IdleProcessorsDiscounted = TRUE;
        di->SchedulerDirectedTransitionsSupported = TRUE;
        di->AffinitizePerfSet = FALSE;
        di->WorstCaseTransitionLatency = 1000U;
        di->WorstCaseTransitionOverhead = 50U;
        InterlockedIncrement(&g_UkePpm.QueryDomainInfoCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES: {
        PPEP_PPM_QUERY_DISCRETE_PERF_STATES dps = (PPEP_PPM_QUERY_DISCRETE_PERF_STATES)Data;
        ULONG i;

        if (dps == NULL) {
            return FALSE;
        }
        if (dps->Count == 0U || dps->States == NULL) {
            dps->Count = dom->Hw.StateCount;
            return TRUE;
        }
        if (dps->Count < dom->Hw.StateCount) {
            dps->Count = dom->Hw.StateCount;
            return FALSE;
        }
        for (i = 0U; i < dom->Hw.StateCount; ++i) {
            dps->States[i].Performance = dom->Hw.States[i].FreqMhz;
            dps->States[i].Frequency = dom->Hw.States[i].FreqMhz;
            dps->States[i].Reserved[0] = 0U;
            dps->States[i].Reserved[1] = 0U;
            dps->States[i].Reserved[2] = 0U;
            dps->States[i].Reserved[3] = 0U;
        }
        InterlockedIncrement(&g_UkePpm.QueryDiscreteCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT: {
        PPEP_PPM_QUERY_PERF_EPP_SUPPORT epp = (PPEP_PPM_QUERY_PERF_EPP_SUPPORT)Data;
        if (epp == NULL) {
            return FALSE;
        }
        epp->EnergyPerformancePreferenceSupported = FALSE;
        return TRUE;
    }

    case PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT: {
        PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT aut = (PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT)Data;
        if (aut == NULL) {
            return FALSE;
        }
        aut->AutonomousCapability = PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED;
        return TRUE;
    }

    case PEP_NOTIFY_PPM_PERF_CONSTRAINTS: {
        PPEP_PPM_PERF_CONSTRAINTS pc = (PPEP_PPM_PERF_CONSTRAINTS)Data;
        ULONG limReg = 0U;
        if (pc == NULL) {
            return FALSE;
        }
        if (dom->MmioValid && dom->MmioBase != NULL) {
            limReg = UkePpmReadReg32(dom, UKE_EPSS_REG_INTR_CLR);
            dom->LastPerfLimitedReg = limReg;
        }
        pc->GuaranteedPerformanceLimit = dom->Hw.HighestFreqMhz;
        /* REG_INTR_CLR is not a thermal limit register. Leave full range to Windows FxPPM. */
        pc->LimitReasons = 0U;
        InterlockedIncrement(&g_UkePpm.PerfConstraintsCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_PERF_SET: {
        PPEP_PPM_PERF_SET ps = (PPEP_PPM_PERF_SET)Data;
        uke_u32 epssIdx = 0U;
        uke_u32 freqMhz = 0U;

        if (ps == NULL) {
            return FALSE;
        }
        if (!UkeEpssSelectPerformance(
                &dom->Hw,
                (uke_u32)ps->MinimumPerformance,
                (uke_u32)ps->MaximumPerformance,
                (uke_u32)ps->DesiredPerformance,
                &epssIdx,
                &freqMhz)) {
            return FALSE;
        }
        UkePpmApplyTargetIndex(
            dom,
            (ULONG)epssIdx,
            (ULONG)freqMhz,
            ps->MinimumPerformance,
            ps->MaximumPerformance,
            ps->DesiredPerformance);
        InterlockedIncrement(&g_UkePpm.PerfSetCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_PERF_SET_STATE: {
        PPEP_PPM_PERF_SET_STATE pss = (PPEP_PPM_PERF_SET_STATE)Data;
        uke_u32 epssIdx = 0U;
        uke_u32 freqMhz = 0U;

        if (pss == NULL) {
            return FALSE;
        }
        if (!UkeEpssSelectDiscreteState(
                &dom->Hw,
                (uke_u8)pss->MinimumPerformanceState,
                (uke_u8)pss->MaximumPerformanceState,
                (uke_u8)pss->DesiredPerformanceState,
                &epssIdx,
                &freqMhz)) {
            return FALSE;
        }
        UkePpmApplyTargetIndex(
            dom,
            (ULONG)epssIdx,
            (ULONG)freqMhz,
            (ULONG)pss->MinimumPerformanceState,
            (ULONG)pss->MaximumPerformanceState,
            (ULONG)pss->DesiredPerformanceState);
        InterlockedIncrement(&g_UkePpm.PerfSetStateCount);
        return TRUE;
    }

    case PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE: {
        InterlockedIncrement(&g_UkePpm.PerfCheckCount);
        return TRUE;
    }

    default:
        return UkePpmNotifyIdle(cpu, Notification, Data);
    }
}

static IO_COMPLETION_ROUTINE UkePpmSyncCompletion;
static NTSTATUS UkePpmSyncCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PKEVENT evt = (PKEVENT)Context;
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    if (evt != NULL) {
        KeSetEvent(evt, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS UkePpmForwardIrpSync(
    _In_ PDEVICE_OBJECT LowerDevice,
    _In_ PIRP Irp)
{
    KEVENT evt;
    NTSTATUS status;

    KeInitializeEvent(&evt, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, UkePpmSyncCompletion, &evt, TRUE, TRUE, TRUE);
    status = IoCallDriver(LowerDevice, Irp);
    if (status == STATUS_PENDING) {
        (void)KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
        status = Irp->IoStatus.Status;
    }
    return status;
}

static DRIVER_DISPATCH UkePpmDispatchCreateClose;
static NTSTATUS UkePpmDispatchCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

_Dispatch_type_(IRP_MJ_DEVICE_CONTROL)
static DRIVER_DISPATCH UkePpmDispatchDeviceControl;
static NTSTATUS UkePpmDispatchDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(DeviceObject);

    switch (sp->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_UKE_PPM_SET_LIVE_PSCI:
        if (sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(UKE_PPM_LIVE_PSCI_IN) ||
            Irp->AssociatedIrp.SystemBuffer == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            UKE_PPM_LIVE_PSCI_IN inCopy;
            RtlCopyMemory(&inCopy, Irp->AssociatedIrp.SystemBuffer, sizeof(inCopy));
            status = UkePpmSetLivePsci(&inCopy);
        }
        break;

    case IOCTL_UKE_PPM_GET_PSCI_STATS:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(UKE_PPM_PSCI_STATS_OUT) ||
            Irp->AssociatedIrp.SystemBuffer == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            UKE_PPM_PSCI_STATS_OUT stats;
            UkePpmGetPsciStats(&stats);
            RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &stats, sizeof(stats));
            info = sizeof(stats);
            status = STATUS_SUCCESS;
        }
        break;

    case IOCTL_UKE_PPM_DUMP_GIC:
        if (sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(UKE_PPM_GIC_DUMP_OUT) ||
            Irp->AssociatedIrp.SystemBuffer == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            UKE_PPM_GIC_DUMP_OUT dump;
            UkePpmDumpGic(&dump);
            RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer, &dump, sizeof(dump));
            info = sizeof(dump);
            status = STATUS_SUCCESS;
        }
        break;

    default:
        break;
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static DRIVER_DISPATCH UkePpmDispatchPower;
static NTSTATUS UkePpmDispatchPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PUKE_PPM_DEVICE_EXT ext = (PUKE_PPM_DEVICE_EXT)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(ext->LowerDevice, Irp);
}

static DRIVER_DISPATCH UkePpmDispatchPnp;
static NTSTATUS UkePpmDispatchPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PUKE_PPM_DEVICE_EXT ext = (PUKE_PPM_DEVICE_EXT)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = UkePpmForwardIrpSync(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status)) {
            status = UkePpmRegisterSettings(ext);
        }
        if (NT_SUCCESS(status) && ext->InterfaceName.Buffer != NULL && !ext->InterfaceEnabled) {
            if (NT_SUCCESS(IoSetDeviceInterfaceState(&ext->InterfaceName, TRUE))) {
                ext->InterfaceEnabled = TRUE;
            }
        }
        if (NT_SUCCESS(status) &&
            g_UkePpm.EnablePsciIdle >= 1U &&
            g_UkePpm.PsciCpuSuspendReady &&
            g_UkePpm.PsciAutoArmDelayMs > 0U) {
            LARGE_INTEGER dueTime;
            InterlockedExchange(&g_UkePpm.AutoArmStop, 0L);
            dueTime.QuadPart = -10000LL * (LONGLONG)g_UkePpm.PsciAutoArmDelayMs;
            (void)KeSetTimer(&g_UkePpm.AutoArmTimer, dueTime, &g_UkePpm.AutoArmDpc);
        }
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        UkePpmScheduleTelemetryFlush();
        return status;

    case IRP_MN_QUERY_CAPABILITIES:
        status = UkePpmForwardIrpSync(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status) && sp->Parameters.DeviceCapabilities.Capabilities != NULL) {
            PDEVICE_CAPABILITIES caps = sp->Parameters.DeviceCapabilities.Capabilities;
            caps->Removable = FALSE;
            caps->SurpriseRemovalOK = FALSE;
        }
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;

    case IRP_MN_QUERY_PNP_DEVICE_STATE:
        status = UkePpmForwardIrpSync(ext->LowerDevice, Irp);
        if (NT_SUCCESS(status)) {
            Irp->IoStatus.Information |= PNP_DEVICE_NOT_DISABLEABLE;
        }
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;

    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_QUERY_STOP_DEVICE:
        /* PoFxRegisterPlugin cannot be unregistered on a running kernel */
        Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_UNSUCCESSFUL;

    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_STOP_DEVICE:
        InterlockedExchange(&g_UkePpm.AutoArmStop, 1L);
        (void)KeCancelTimer(&g_UkePpm.AutoArmTimer);
        (void)KeCancelTimer(&g_UkePpm.LivePsciTimer);
        InterlockedExchange(&g_UkePpm.RuntimePsciCpuMask, 0L);
        if (ext->InterfaceEnabled && ext->InterfaceName.Buffer != NULL) {
            (void)IoSetDeviceInterfaceState(&ext->InterfaceName, FALSE);
            ext->InterfaceEnabled = FALSE;
        }
        UkePpmUnregisterSettings(ext);
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(ext->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        InterlockedExchange(&g_UkePpm.AutoArmStop, 1L);
        (void)KeCancelTimer(&g_UkePpm.AutoArmTimer);
        (void)KeCancelTimer(&g_UkePpm.LivePsciTimer);
        InterlockedExchange(&g_UkePpm.RuntimePsciCpuMask, 0L);
        if (ext->InterfaceEnabled && ext->InterfaceName.Buffer != NULL) {
            (void)IoSetDeviceInterfaceState(&ext->InterfaceName, FALSE);
            ext->InterfaceEnabled = FALSE;
        }
        if (ext->InterfaceName.Buffer != NULL) {
            RtlFreeUnicodeString(&ext->InterfaceName);
        }
        UkePpmUnregisterSettings(ext);
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(ext->LowerDevice, Irp);
        IoDetachDevice(ext->LowerDevice);
        IoDeleteDevice(DeviceObject);
        return status;

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(ext->LowerDevice, Irp);
    }
}

static DRIVER_ADD_DEVICE UkePpmAddDevice;
static NTSTATUS UkePpmAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject)
{
    PDEVICE_OBJECT fdo = NULL;
    PUKE_PPM_DEVICE_EXT ext;
    NTSTATUS status;

    status = IoCreateDevice(
        DriverObject,
        (ULONG)sizeof(UKE_PPM_DEVICE_EXT),
        NULL,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &fdo);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ext = (PUKE_PPM_DEVICE_EXT)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(*ext));
    ext->Self = fdo;
    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, PhysicalDeviceObject);
    if (ext->LowerDevice == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    (void)IoRegisterDeviceInterface(
        PhysicalDeviceObject,
        &GUID_DEVINTERFACE_UKE_PPM_PEP,
        NULL,
        &ext->InterfaceName);

    fdo->Flags |= DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    PEP_INFORMATION pepInfo;
    NTSTATUS status;

    RtlZeroMemory(&g_UkePpm, sizeof(g_UkePpm));
    UkePpmSaveServicePath(RegistryPath);

    KeInitializeSpinLock(&g_UkePpm.BlockingLock);
    KeInitializeMutex(&g_UkePpm.EpochLock, 0);
    KeInitializeMutex(&g_UkePpm.ProbeLock, 0);
    UkePpmUpdateBlocking(&g_UkePpm.Blocking[0], KeQueryInterruptTime(), UKE_PPM_VETO_TOPOLOGY, TRUE);
    KeInitializeDpc(&g_UkePpm.TelemetryDpc, UkePpmTelemetryDpc, NULL);
    KeInitializeTimer(&g_UkePpm.LivePsciTimer);
    KeInitializeDpc(&g_UkePpm.LivePsciDisarmDpc, UkePpmLivePsciDisarmDpc, NULL);
    KeInitializeTimer(&g_UkePpm.AutoArmTimer);
    KeInitializeDpc(&g_UkePpm.AutoArmDpc, UkePpmAutoArmDpc, NULL);
    ExInitializeWorkItem(&g_UkePpm.AutoArmWorkItem, UkePpmAutoArmWorkItemRoutine, NULL);
    ExInitializeWorkItem(&g_UkePpm.TelemetryWorkItem, UkePpmTelemetryWorkItemRoutine, NULL);
    g_UkePpm.EnableWfiIdle = UkePpmReadParamDword(L"EnableWfiIdle", 1U);
    g_UkePpm.RequireD3Mask = UkePpmD3Policy(UkePpmReadParamDword(L"DripsRequireD3Mask", 0U),
        UkePpmReadParamDword(L"RequireRtcD3", 0U) == 1U);
    g_UkePpm.EnableRpmhSleepSet = UkePpmReadParamDword(L"EnableRpmhSleepSet", 1U);
    g_UkePpm.EnablePsciOsi = UkePpmReadParamDword(L"EnablePsciOsi", 1U);
    g_UkePpm.EnablePsciIdle = UkePpmReadParamDword(L"EnablePsciIdle", 4U);
    g_UkePpm.AllowClusterInS0 = UkePpmReadParamDword(L"AllowClusterInS0", 0U);
    g_UkePpm.PsciAutoArmDelayMs = UkePpmClampAutoArmDelayMs(
        UkePpmReadParamDword(L"PsciAutoArmDelayMs", 15000U));
    g_UkePpm.RestoreTimerAfterHalt = UkePpmReadParamDword(L"RestoreTimerAfterHalt", 1U);
    {
        ULONG overrideId = UkePpmReadParamDword(L"PsciOverrideStateId", 0U);
        g_UkePpm.PsciPcStateId = overrideId != 0U ? overrideId : UKE_PPM_PSCI_STATE_PC;
    }
    g_UkePpm.ReadOnlyProbe = UkePpmReadParamDword(L"ReadOnlyProbe", 1U);
    g_UkePpm.BootStage = 1U;

    UkePpmProbePsciAndQtimer();
    g_UkePpm.AllowPepPerfStatesStatus = UkePpmEnsureAllowPepPerfStates();
    UkePpmInitDomains();

    g_UkePpm.BootStage = 2U;
    UkePpmFlushInitTelemetry();

    RtlZeroMemory(&pepInfo, sizeof(pepInfo));
    pepInfo.Version = PEP_INFORMATION_VERSION;
    pepInfo.Size = (USHORT)sizeof(PEP_INFORMATION);
    pepInfo.AcceptDeviceNotification = UkePepAcceptDeviceNotification;
    pepInfo.AcceptProcessorNotification = UkePepAcceptProcessorNotification;
    pepInfo.AcceptAcpiNotification = NULL;

    RtlZeroMemory(&g_UkePpm.KernelInfo, sizeof(g_UkePpm.KernelInfo));
    g_UkePpm.KernelInfo.Version = PEP_KERNEL_INFORMATION_VERSION;
    g_UkePpm.KernelInfo.Size = (USHORT)sizeof(PEP_KERNEL_INFORMATION);

    status = PoFxRegisterPlugin(&pepInfo, &g_UkePpm.KernelInfo);
    g_UkePpm.PepRegisterStatus = status;
    g_UkePpm.PepRegistered = NT_SUCCESS(status);
    g_UkePpm.BootStage = NT_SUCCESS(status) ? 3U : 0xE0000001U;
    UkePpmFlushInitTelemetry();

    if (!NT_SUCCESS(status)) {
        UkePpmUnmapDomains();
        return status;
    }

    /* No PoFxUnregisterPlugin exists; prevent unsafe driver unload once PEP is live */
    DriverObject->DriverUnload = NULL;
    DriverObject->DriverExtension->AddDevice = UkePpmAddDevice;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = UkePpmDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = UkePpmDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = UkePpmDispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = UkePpmDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = UkePpmDispatchPower;
    UkePpmScheduleTelemetryFlush();

    return STATUS_SUCCESS;
}
