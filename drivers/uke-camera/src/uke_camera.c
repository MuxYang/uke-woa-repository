// SPDX-License-Identifier: MIT
/*
 * uke_camera.c - KMDF camera control-plane driver for Xiaomi Pad 7 (SM7675 / uke).
 *
 * v1.0.0.5:
 *   - Rear Camera OV13B10 (live-verified 4/4 in Windows 11):
 *     AOP CmdDb + APPS RSC drv-2 (5 PMIC5 VRM rails + MMCX/MXC NOM floor)
 *     + GCC/CAMCC clocks (GDSC + Lucid OLE PLL0 + CPAS/CCI0/MCLK0)
 *     + EGPIO-safe TLMM pinmux/GPIOs + CCI0 Master 1 Queue 1 100 kHz Standard Mode
 *     OV13B10 Chip ID read (0x300A -> 0x560D42) + guaranteed clean reverse unwind.
 *   - Front Camera OV08D10 (AAC):
 *     AOP CmdDb (ldob20/ldoc3/smpb2/bobb1 + mmcx/mxc NOM floor) + CAMCC MCLK4 (19.2 MHz)
 *     + wasOn-safe GCC QUPv3_1 SE0 clocks (0x00152010 vote2 + 0x0011E010 RCG2)
 *     + TLMM GPIOs 0/1/3/68/160 + QUP1_SE0 (0x00880000) GENI I2C FIFO/SE_DMA
 *     + apps_smmu (0x15000000) SID 0x423 temporary Stage-1-off bypass + <4GB MmNonCached bounce
 *     + guaranteed clean reverse unwind.
 *     Accessible BOTH on ACPI\UKEC0002 (\\.\UkeCameraFront) AND via dedicated Front IOCTLs
 *     (IOCTL_UKE_CAM_READ_FRONT_ID / IOCTL_UKE_CAM_GET_FRONT_STATUS) on ACPI\UKEC0001
 *     (\\.\UkeCameraRear) for zero-reboot, zero-DSDT-edit live testing.
 *   - Preserves binary compatibility with v1 (60 B) and v2 (124 B) UkeCameraProbe clients.
 */
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <spb.h>
#ifdef _M_ARM64
#include <intrin.h>
#endif
#pragma warning(pop)
#include <initguid.h>

#include "uke_camera_model.h"
#include "uke_camera_hw.h"
#include "uke_camera_abi.h"

/* {0b7a4c11-2f6e-4a8e-9b3c-7d1e5f0a6c92} */
DEFINE_GUID(GUID_DEVINTERFACE_UKE_CAMERA,
    0x0b7a4c11, 0x2f6e, 0x4a8e, 0x9b, 0x3c, 0x7d, 0x1e, 0x5f, 0x0a, 0x6c, 0x92);

typedef struct _UKE_CAM_CTX {
    WDFDEVICE Device;
    BOOLEAN IsFront;
    BOOLEAN PreInit;
    BOOLEAN AutoProbeOnStart;
    BOOLEAN Stopping;
    BOOLEAN CciMapped;
    PVOID CciBase;
    PHYSICAL_ADDRESS CciPhys;
    ULONG CciLength;

    /* Self-power control-plane MMIO mappings (Rear + Front) */
    BOOLEAN SelfPowerReady;
    BOOLEAN FrontSelfPowerReady;
    PVOID CmdDbBase;
    PVOID RscBase;
    PVOID GccCamPageBase;
    PVOID CamCcBase;
    PVOID TlmmBase;
    PVOID GccQup1S0PageBase;
    PVOID GccQup1WrapPageBase;
    PVOID GccVotePageBase;
    PVOID Qup1Se0Base;
    PVOID SmmuBase;
    PVOID Csiphy1Base;
    PVOID Csiphy4Base;
    PVOID IfeLite0Base;
    PVOID CpasTopBase;
    PVOID CamCestaBase;
    UKE_CAM_HW_CTX HwCtx;

    /* Front camera SPB I2C state (legacy PlatformPreInit=1 fallback) */
    BOOLEAN SpbReady;
    LARGE_INTEGER SpbConnId;
    WDFIOTARGET SpbTarget;

    /* Rear / primary device status & diagnostics */
    ULONG CciVersion;
    ULONG IdReadAttempts;
    ULONG IdReadFailures;
    ULONG LastNtStatus;
    ULONG LastIdValue;
    BOOLEAN IdMatch;
    BOOLEAN BlockedPower;
    UKE_CAM_REAR_PROBE_RESULT LastRearRes;

    /* Front OV08D10 status & diagnostics (isolated from Rear state on ACPI\UKEC0001) */
    ULONG FrontIdReadAttempts;
    ULONG FrontIdReadFailures;
    ULONG FrontLastNtStatus;
    ULONG FrontLastIdValue;
    BOOLEAN FrontIdMatch;
    UKE_CAM_FRONT_PROBE_RESULT LastFrontRes;

    const UKE_CAM_SENSOR_INFO *Info;
} UKE_CAM_CTX, *PUKE_CAM_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_CAM_CTX, UkeCamGetCtx)

static ULONG UkeCamReadRegistryDword(WDFDEVICE Device, PCWSTR Name, ULONG Default)
{
    WDFKEY key = NULL;
    UNICODE_STRING valueName;
    ULONG value = Default;
    NTSTATUS status;

    status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                      WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) {
        return Default;
    }
    RtlInitUnicodeString(&valueName, Name);
    (void)WdfRegistryQueryULong(key, &valueName, &value);
    WdfRegistryClose(key);
    return value;
}

static VOID UkeCamWriteTelemetry(PUKE_CAM_CTX ctx)
{
    WDFKEY key = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE,
                                             WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return;
    }
    {
        UNICODE_STRING n;
        RtlInitUnicodeString(&n, L"CamCciVersion");
        (void)WdfRegistryAssignULong(key, &n, ctx->CciVersion);
        RtlInitUnicodeString(&n, L"CamIdAttempts");
        (void)WdfRegistryAssignULong(key, &n, ctx->IdReadAttempts);
        RtlInitUnicodeString(&n, L"CamIdFailures");
        (void)WdfRegistryAssignULong(key, &n, ctx->IdReadFailures);
        RtlInitUnicodeString(&n, L"CamLastId");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastIdValue);
        RtlInitUnicodeString(&n, L"CamIdMatch");
        (void)WdfRegistryAssignULong(key, &n, ctx->IdMatch ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamBlockedPower");
        (void)WdfRegistryAssignULong(key, &n, ctx->BlockedPower ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamLastNtStatus");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastNtStatus);
        RtlInitUnicodeString(&n, L"CamSpbReady");
        (void)WdfRegistryAssignULong(key, &n, ctx->SpbReady ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamSelfPowerReady");
        (void)WdfRegistryAssignULong(key, &n, ctx->SelfPowerReady ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamLastHwError");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.HwError);
        RtlInitUnicodeString(&n, L"CamLastHwStep");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.LastStep);
        RtlInitUnicodeString(&n, L"CamRawWord0");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.RawWord0);
        RtlInitUnicodeString(&n, L"CamSidUsed");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.SidUsed);
        RtlInitUnicodeString(&n, L"CamSidEcho");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.SidEcho);
        RtlInitUnicodeString(&n, L"CamCciIrqStatus");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.CciIrqStatus);
        RtlInitUnicodeString(&n, L"CamCciReadLevel");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.CciReadLevel);
        RtlInitUnicodeString(&n, L"CamRailEnMask");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.RailEnMask);
        RtlInitUnicodeString(&n, L"CamClkEnMask");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.ClkEnMask);
        RtlInitUnicodeString(&n, L"CamPinMask");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.PinMask);
        RtlInitUnicodeString(&n, L"CamMmCxHlvl");
        (void)WdfRegistryAssignULong(key, &n, ctx->HwCtx.MmCxNomHlvl);
        RtlInitUnicodeString(&n, L"CamMxcHlvl");
        (void)WdfRegistryAssignULong(key, &n, ctx->HwCtx.MxcNomHlvl);
        RtlInitUnicodeString(&n, L"CamMmCxPinned");
        (void)WdfRegistryAssignULong(key, &n, ctx->HwCtx.MmCxPinned);
        RtlInitUnicodeString(&n, L"CamUnwindOk");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.UnwindOk);
        RtlInitUnicodeString(&n, L"CamRscId");
        (void)WdfRegistryAssignULong(key, &n, ctx->HwCtx.RscId);
        RtlInitUnicodeString(&n, L"CamGdscStatus");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastRearRes.GdscStatus);
        RtlInitUnicodeString(&n, L"CamFrontSelfPowerReady");
        (void)WdfRegistryAssignULong(key, &n, ctx->FrontSelfPowerReady ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamFrontLastId");
        (void)WdfRegistryAssignULong(key, &n, ctx->FrontLastIdValue);
        RtlInitUnicodeString(&n, L"CamFrontId4");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.Id4);
        RtlInitUnicodeString(&n, L"CamFrontIdMatch");
        (void)WdfRegistryAssignULong(key, &n, ctx->FrontIdMatch ? 1U : 0U);
        RtlInitUnicodeString(&n, L"CamFrontHwError");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.HwError);
        RtlInitUnicodeString(&n, L"CamFrontHwStep");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.LastStep);
        RtlInitUnicodeString(&n, L"CamFrontGeniFwRev");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.GeniFwRev);
        RtlInitUnicodeString(&n, L"CamFrontGeniDmaIf");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.GeniDmaIf);
        RtlInitUnicodeString(&n, L"CamFrontSmmuSlot");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.SmmuSlot);
        RtlInitUnicodeString(&n, L"CamFrontSmmuBank");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.SmmuBank);
        RtlInitUnicodeString(&n, L"CamFrontUnwindOk");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.UnwindOk);
        RtlInitUnicodeString(&n, L"CamFrontQupVotePre");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.QupVoteBefore);
        RtlInitUnicodeString(&n, L"CamFrontQupVotePost");
        (void)WdfRegistryAssignULong(key, &n, ctx->LastFrontRes.QupVoteAfterUnw);
    }
    WdfRegistryClose(key);
}

static VOID UkeCamHwDelayUsCallback(void *UserCtx, uke_u32 Microseconds)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Microseconds == 0U) {
        return;
    }
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && Microseconds >= 1000U) {
        LARGE_INTEGER interval;
        interval.QuadPart = -((LONGLONG)Microseconds * 10LL);
        (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        return;
    }
    while (Microseconds > 50U) {
        KeStallExecutionProcessor(50U);
        Microseconds -= 50U;
    }
    if (Microseconds > 0U) {
        KeStallExecutionProcessor(Microseconds);
    }
}

static uke_u64 UkeCamHwGetTimeUsCallback(void *UserCtx)
{
    UNREFERENCED_PARAMETER(UserCtx);
    return (uke_u64)(KeQueryInterruptTime() / 10ULL);
}

static int UkeCamHwAllocDmaPageCallback(
    void *UserCtx,
    uke_u32 Bytes,
    volatile uke_u8 **OutVa,
    uke_u64 *OutPa
)
{
    PHYSICAL_ADDRESS low = { 0 };
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary = { 0 };
    PHYSICAL_ADDRESS pa;
    PVOID va;
    volatile uke_u8 *p;
    uke_u32 i;

    UNREFERENCED_PARAMETER(UserCtx);
    if (OutVa == NULL || OutPa == NULL || Bytes == 0U) {
        return 0;
    }
    *OutVa = NULL;
    *OutPa = 0ULL;

    /* Strict <4GB physically contiguous MmNonCached page (matches live-proven uke_qup_spi). */
    high.QuadPart = 0xFFFFFFFFLL;
    va = MmAllocateContiguousMemorySpecifyCache((SIZE_T)Bytes, low, high, boundary, MmNonCached);
    if (va == NULL) {
        return 0;
    }
    pa = MmGetPhysicalAddress(va);
    if ((uke_u64)pa.QuadPart == 0ULL || (uke_u64)pa.QuadPart > 0xFFFFFFFFULL) {
        MmFreeContiguousMemorySpecifyCache(va, (SIZE_T)Bytes, MmNonCached);
        return 0;
    }
    p = (volatile uke_u8 *)va;
    for (i = 0U; i < Bytes; ++i) {
        p[i] = 0U;
    }
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
    *OutVa = p;
    *OutPa = (uke_u64)pa.QuadPart;
    return 1;
}

static void UkeCamHwFreeDmaPageCallback(
    void *UserCtx,
    volatile uke_u8 *Va,
    uke_u32 Bytes
)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Va != NULL && Bytes > 0U) {
        MmFreeContiguousMemorySpecifyCache((PVOID)Va, (SIZE_T)Bytes, MmNonCached);
    }
}

static PVOID UkeCamMapFixedMmio(ULONGLONG physAddr, ULONG size)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)physAddr;
    return MmMapIoSpaceEx(pa, size, PAGE_NOCACHE | PAGE_READWRITE);
}

static VOID UkeCamUnmapSelfPowerMmio(PUKE_CAM_CTX ctx)
{
    if (ctx->CamCestaBase != NULL) {
        MmUnmapIoSpace(ctx->CamCestaBase, UKE_CAM_CESTA_SIZE);
        ctx->CamCestaBase = NULL;
    }
    if (ctx->CpasTopBase != NULL) {
        MmUnmapIoSpace(ctx->CpasTopBase, UKE_CAM_CPAS_TOP_SIZE);
        ctx->CpasTopBase = NULL;
    }
    if (ctx->IfeLite0Base != NULL) {
        MmUnmapIoSpace(ctx->IfeLite0Base, UKE_CAM_IFE_LITE0_SIZE);
        ctx->IfeLite0Base = NULL;
    }
    if (ctx->Csiphy4Base != NULL) {
        MmUnmapIoSpace(ctx->Csiphy4Base, UKE_CAM_CSIPHY4_SIZE);
        ctx->Csiphy4Base = NULL;
    }
    if (ctx->Csiphy1Base != NULL) {
        MmUnmapIoSpace(ctx->Csiphy1Base, UKE_CAM_CSIPHY1_SIZE);
        ctx->Csiphy1Base = NULL;
    }
    if (ctx->SmmuBase != NULL) {
        MmUnmapIoSpace(ctx->SmmuBase, UKE_CAM_APPS_SMMU_SIZE);
        ctx->SmmuBase = NULL;
    }
    if (ctx->Qup1Se0Base != NULL) {
        MmUnmapIoSpace(ctx->Qup1Se0Base, UKE_CAM_QUP1_SE0_SIZE);
        ctx->Qup1Se0Base = NULL;
    }
    if (ctx->GccVotePageBase != NULL) {
        MmUnmapIoSpace(ctx->GccVotePageBase, UKE_CAM_GCC_VOTE_PAGE_SIZE);
        ctx->GccVotePageBase = NULL;
    }
    if (ctx->GccQup1WrapPageBase != NULL) {
        MmUnmapIoSpace(ctx->GccQup1WrapPageBase, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);
        ctx->GccQup1WrapPageBase = NULL;
    }
    if (ctx->GccQup1S0PageBase != NULL) {
        MmUnmapIoSpace(ctx->GccQup1S0PageBase, UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);
        ctx->GccQup1S0PageBase = NULL;
    }
    if (ctx->TlmmBase != NULL) {
        MmUnmapIoSpace(ctx->TlmmBase, UKE_CAM_TLMM_SIZE);
        ctx->TlmmBase = NULL;
    }
    if (ctx->CamCcBase != NULL) {
        MmUnmapIoSpace(ctx->CamCcBase, UKE_CAM_CAMCC_SIZE);
        ctx->CamCcBase = NULL;
    }
    if (ctx->GccCamPageBase != NULL) {
        MmUnmapIoSpace(ctx->GccCamPageBase, UKE_CAM_GCC_CAM_PAGE_SIZE);
        ctx->GccCamPageBase = NULL;
    }
    if (ctx->RscBase != NULL) {
        MmUnmapIoSpace(ctx->RscBase, UKE_CAM_APPS_RSC_SIZE);
        ctx->RscBase = NULL;
    }
    if (ctx->CmdDbBase != NULL) {
        MmUnmapIoSpace(ctx->CmdDbBase, UKE_CAM_CMDDB_SIZE);
        ctx->CmdDbBase = NULL;
    }
    ctx->SelfPowerReady = FALSE;
    ctx->FrontSelfPowerReady = FALSE;
}

static VOID UkeCamInitSelfPower(PUKE_CAM_CTX ctx)
{
    UKE_CAM_HW_MMIO mmio;
    UKE_CAM_HW_OPS ops;
    uke_u32 err;

    RtlZeroMemory(&mmio, sizeof(mmio));
    RtlZeroMemory(&ops, sizeof(ops));
    ops.DelayUs      = UkeCamHwDelayUsCallback;
    ops.GetTimeUs    = UkeCamHwGetTimeUsCallback;
    ops.AllocDmaPage = UkeCamHwAllocDmaPageCallback;
    ops.FreeDmaPage  = UkeCamHwFreeDmaPageCallback;
    ops.UserCtx      = ctx;

    ctx->CmdDbBase           = UkeCamMapFixedMmio(UKE_CAM_CMDDB_BASE, UKE_CAM_CMDDB_SIZE);
    ctx->RscBase             = UkeCamMapFixedMmio(UKE_CAM_APPS_RSC_BASE, UKE_CAM_APPS_RSC_SIZE);
    ctx->GccCamPageBase      = UkeCamMapFixedMmio(UKE_CAM_GCC_CAM_PAGE_BASE, UKE_CAM_GCC_CAM_PAGE_SIZE);
    ctx->CamCcBase           = UkeCamMapFixedMmio(UKE_CAM_CAMCC_BASE, UKE_CAM_CAMCC_SIZE);
    ctx->TlmmBase            = UkeCamMapFixedMmio(UKE_CAM_TLMM_BASE, UKE_CAM_TLMM_SIZE);
    ctx->GccQup1S0PageBase   = UkeCamMapFixedMmio(UKE_CAM_GCC_QUP1_S0_PAGE_BASE, UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);
    ctx->GccQup1WrapPageBase = UkeCamMapFixedMmio(UKE_CAM_GCC_QUP1_WR_PAGE_BASE, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);
    ctx->GccVotePageBase     = UkeCamMapFixedMmio(UKE_CAM_GCC_VOTE_PAGE_BASE, UKE_CAM_GCC_VOTE_PAGE_SIZE);
    ctx->Qup1Se0Base         = UkeCamMapFixedMmio(UKE_CAM_QUP1_SE0_BASE, UKE_CAM_QUP1_SE0_SIZE);
    ctx->SmmuBase            = UkeCamMapFixedMmio(UKE_CAM_APPS_SMMU_BASE, UKE_CAM_APPS_SMMU_SIZE);
    ctx->Csiphy1Base         = UkeCamMapFixedMmio(UKE_CAM_CSIPHY1_BASE, UKE_CAM_CSIPHY1_SIZE);
    ctx->Csiphy4Base         = UkeCamMapFixedMmio(UKE_CAM_CSIPHY4_BASE, UKE_CAM_CSIPHY4_SIZE);
    ctx->IfeLite0Base        = UkeCamMapFixedMmio(UKE_CAM_IFE_LITE0_BASE, UKE_CAM_IFE_LITE0_SIZE);
    ctx->CpasTopBase         = UkeCamMapFixedMmio(UKE_CAM_CPAS_TOP_BASE, UKE_CAM_CPAS_TOP_SIZE);
    ctx->CamCestaBase        = UkeCamMapFixedMmio(UKE_CAM_CESTA_BASE, UKE_CAM_CESTA_SIZE);

    mmio.CmdDbBase           = (const volatile uke_u8 *)ctx->CmdDbBase;
    mmio.CmdDbSize           = (ctx->CmdDbBase != NULL) ? UKE_CAM_CMDDB_SIZE : 0U;
    mmio.RscBase             = (volatile uke_u8 *)ctx->RscBase;
    mmio.RscSize             = (ctx->RscBase != NULL) ? UKE_CAM_APPS_RSC_SIZE : 0U;
    mmio.GccCamPageBase      = (volatile uke_u8 *)ctx->GccCamPageBase;
    mmio.GccCamPageSize      = (ctx->GccCamPageBase != NULL) ? UKE_CAM_GCC_CAM_PAGE_SIZE : 0U;
    mmio.CamCcBase           = (volatile uke_u8 *)ctx->CamCcBase;
    mmio.CamCcSize           = (ctx->CamCcBase != NULL) ? UKE_CAM_CAMCC_SIZE : 0U;
    mmio.TlmmBase            = (volatile uke_u8 *)ctx->TlmmBase;
    mmio.TlmmSize            = (ctx->TlmmBase != NULL) ? UKE_CAM_TLMM_SIZE : 0U;
    mmio.CciBase             = (volatile uke_u8 *)ctx->CciBase;
    mmio.CciSize             = ctx->CciMapped ? ctx->CciLength : 0U;
    mmio.GccQup1S0PageBase   = (volatile uke_u8 *)ctx->GccQup1S0PageBase;
    mmio.GccQup1S0PageSize   = (ctx->GccQup1S0PageBase != NULL) ? UKE_CAM_GCC_QUP1_S0_PAGE_SIZE : 0U;
    mmio.GccQup1WrapPageBase = (volatile uke_u8 *)ctx->GccQup1WrapPageBase;
    mmio.GccQup1WrapPageSize = (ctx->GccQup1WrapPageBase != NULL) ? UKE_CAM_GCC_QUP1_WR_PAGE_SIZE : 0U;
    mmio.GccVotePageBase     = (volatile uke_u8 *)ctx->GccVotePageBase;
    mmio.GccVotePageSize     = (ctx->GccVotePageBase != NULL) ? UKE_CAM_GCC_VOTE_PAGE_SIZE : 0U;
    mmio.Qup1Se0Base         = (volatile uke_u8 *)ctx->Qup1Se0Base;
    mmio.Qup1Se0Size         = (ctx->Qup1Se0Base != NULL) ? UKE_CAM_QUP1_SE0_SIZE : 0U;
    mmio.SmmuBase            = (volatile uke_u8 *)ctx->SmmuBase;
    mmio.SmmuSize            = (ctx->SmmuBase != NULL) ? UKE_CAM_APPS_SMMU_SIZE : 0U;
    mmio.Csiphy1Base         = (volatile uke_u8 *)ctx->Csiphy1Base;
    mmio.Csiphy1Size         = (ctx->Csiphy1Base != NULL) ? UKE_CAM_CSIPHY1_SIZE : 0U;
    mmio.Csiphy4Base         = (volatile uke_u8 *)ctx->Csiphy4Base;
    mmio.Csiphy4Size         = (ctx->Csiphy4Base != NULL) ? UKE_CAM_CSIPHY4_SIZE : 0U;
    mmio.IfeLite0Base        = (volatile uke_u8 *)ctx->IfeLite0Base;
    mmio.IfeLite0Size        = (ctx->IfeLite0Base != NULL) ? UKE_CAM_IFE_LITE0_SIZE : 0U;
    mmio.CpasTopBase         = (volatile uke_u8 *)ctx->CpasTopBase;
    mmio.CpasTopSize         = (ctx->CpasTopBase != NULL) ? UKE_CAM_CPAS_TOP_SIZE : 0U;
    mmio.CamCestaBase        = (volatile uke_u8 *)ctx->CamCestaBase;
    mmio.CamCestaSize        = (ctx->CamCestaBase != NULL) ? UKE_CAM_CESTA_SIZE : 0U;

    UkeCamHwInit(&ctx->HwCtx, &mmio, &ops);

    /* Rear OV13B10 self-power readiness (strictly isolated from Front-only MMIOs) */
    if (!ctx->IsFront) {
        if (ctx->CciMapped && ctx->CmdDbBase != NULL && ctx->RscBase != NULL &&
            ctx->GccCamPageBase != NULL && ctx->CamCcBase != NULL && ctx->TlmmBase != NULL) {
            err = UkeCamHwResolveCmdDb(&ctx->HwCtx);
            if (err == UKE_CAM_HW_OK) {
                ctx->SelfPowerReady = TRUE;
            } else {
                ctx->LastRearRes.HwError  = err;
                ctx->LastRearRes.LastStep = 10U;
            }
        } else {
            ctx->LastRearRes.HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
            ctx->LastRearRes.LastStep = 1U;
        }
    }

    /* Front OV08D10 self-power readiness (enabled on BOTH ACPI\UKEC0001 and ACPI\UKEC0002) */
    if (ctx->CmdDbBase != NULL && ctx->RscBase != NULL &&
        ctx->GccCamPageBase != NULL && ctx->CamCcBase != NULL && ctx->TlmmBase != NULL &&
        ctx->GccQup1S0PageBase != NULL && ctx->GccQup1WrapPageBase != NULL &&
        ctx->GccVotePageBase != NULL && ctx->Qup1Se0Base != NULL && ctx->SmmuBase != NULL) {
        err = UkeCamHwResolveFrontCmdDb(&ctx->HwCtx);
        if (err == UKE_CAM_HW_OK) {
            ctx->FrontSelfPowerReady = TRUE;
            if (ctx->IsFront) {
                ctx->SelfPowerReady = TRUE;
            }
        } else {
            ctx->LastFrontRes.HwError  = err;
            ctx->LastFrontRes.LastStep = 10U;
        }
    } else {
        ctx->LastFrontRes.HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
        ctx->LastFrontRes.LastStep = 1U;
    }
}

static NTSTATUS UkeCamHwErrToNtStatus(uke_u32 err)
{
    switch (err) {
    case UKE_CAM_HW_OK:
        return STATUS_SUCCESS;
    case UKE_CAM_HW_ERR_INVALID_PARAM:
        return STATUS_INVALID_PARAMETER;
    case UKE_CAM_HW_ERR_DMA_ALLOC:
        return STATUS_INSUFFICIENT_RESOURCES;
    case UKE_CAM_HW_ERR_NOT_MAPPED:
    case UKE_CAM_HW_ERR_MMCX_NOT_PINNED:
    case UKE_CAM_HW_ERR_CCI_BAD_VERSION:
    case UKE_CAM_HW_ERR_GENI_BAD_PROTO:
        return STATUS_DEVICE_NOT_READY;
    case UKE_CAM_HW_ERR_RSC_BUSY:
        return STATUS_DEVICE_BUSY;
    case UKE_CAM_HW_ERR_RSC_TIMEOUT:
    case UKE_CAM_HW_ERR_CLK_TIMEOUT:
    case UKE_CAM_HW_ERR_GDSC_TIMEOUT:
    case UKE_CAM_HW_ERR_PLL_TIMEOUT:
    case UKE_CAM_HW_ERR_CCI_RESET_TIMEOUT:
    case UKE_CAM_HW_ERR_CCI_TIMEOUT:
    case UKE_CAM_HW_ERR_GENI_TIMEOUT:
        return STATUS_IO_TIMEOUT;
    case UKE_CAM_HW_ERR_CCI_NACK:
    case UKE_CAM_HW_ERR_CCI_BUS_ERROR:
    case UKE_CAM_HW_ERR_CCI_BAD_LEVEL:
    case UKE_CAM_HW_ERR_GENI_NACK:
    case UKE_CAM_HW_ERR_GENI_BUS_ERROR:
    case UKE_CAM_HW_ERR_GENI_DMA_ERROR:
        return STATUS_IO_DEVICE_ERROR;
    case UKE_CAM_HW_ERR_ID_MISMATCH:
    case UKE_CAM_HW_ERR_CMDDB_INVALID:
    case UKE_CAM_HW_ERR_CMDDB_MISSING_KEY:
    case UKE_CAM_HW_ERR_CMDDB_BAD_SLV:
    case UKE_CAM_HW_ERR_ARC_VLVL_NOT_FOUND:
    case UKE_CAM_HW_ERR_RSC_BAD_VERSION:
    case UKE_CAM_HW_ERR_SHARED_RAIL_OFF:
    case UKE_CAM_HW_ERR_TLMM_RESERVED:
    case UKE_CAM_HW_ERR_SMMU_CONFIG:
    default:
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
}

/* =========================================================================
 * Front Camera SPB I2C Helpers (Preserved)
 * ========================================================================= */

static VOID UkeCamFormatResHubPath(LARGE_INTEGER connId, WCHAR *outChars, UNICODE_STRING *outStr)
{
    static const WCHAR prefix[] = L"\\Device\\RESOURCE_HUB\\";
    static const WCHAR hexDigits[] = L"0123456789abcdef";
    UINT64 value = (UINT64)connId.QuadPart;
    ULONG prefixChars = (ULONG)(sizeof(prefix) / sizeof(WCHAR) - 1U);
    ULONG i;

    RtlCopyMemory(outChars, prefix, prefixChars * sizeof(WCHAR));
    for (i = 0; i < 16U; ++i) {
        ULONG shift = (15U - i) * 4U;
        outChars[prefixChars + i] = hexDigits[(value >> shift) & 0xFULL];
    }
    outChars[prefixChars + 16U] = L'\0';
    outStr->Buffer = outChars;
    outStr->Length = (USHORT)((prefixChars + 16U) * sizeof(WCHAR));
    outStr->MaximumLength = (USHORT)((prefixChars + 17U) * sizeof(WCHAR));
}

static NTSTATUS UkeCamOpenSpb(PUKE_CAM_CTX ctx)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    NTSTATUS status;

    if (ctx->SpbTarget != NULL) {
        return STATUS_SUCCESS;
    }
    UkeCamFormatResHubPath(ctx->SpbConnId, pathBuf, &pathStr);
    status = WdfIoTargetCreate(ctx->Device, WDF_NO_OBJECT_ATTRIBUTES, &ctx->SpbTarget);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr,
                                                GENERIC_READ | GENERIC_WRITE);
    openParams.ShareAccess = 0;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    status = WdfIoTargetOpen(ctx->SpbTarget, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
        return status;
    }
    ctx->SpbReady = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamSpbRead(PUKE_CAM_CTX ctx, UCHAR reg, PUCHAR out, ULONG bytes)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR regAddr = reg;
    ULONG_PTR done = 0;

    if (ctx->SpbTarget == NULL || bytes == 0U || bytes > 8U) {
        return STATUS_INVALID_PARAMETER;
    }
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &regAddr, sizeof(regAddr));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, out, bytes);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(1500));
    return WdfIoTargetSendIoctlSynchronously(ctx->SpbTarget, NULL,
                                             IOCTL_SPB_EXECUTE_SEQUENCE,
                                             &inDesc, NULL, &opts, &done);
}

static NTSTATUS UkeCamSpbWrite(PUKE_CAM_CTX ctx, UCHAR reg, UCHAR value)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR payload[2];
    ULONG_PTR done = 0;
    NTSTATUS status;

    if (ctx->SpbTarget == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    payload[0] = reg;
    payload[1] = value;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, payload, sizeof(payload));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(1500));
    status = WdfIoTargetSendWriteSynchronously(ctx->SpbTarget, NULL, &writeDesc,
                                               NULL, &opts, &done);
    if (NT_SUCCESS(status) && done != sizeof(payload)) {
        return STATUS_DEVICE_DATA_ERROR;
    }
    return status;
}

static NTSTATUS UkeCamReadRearId(PUKE_CAM_CTX ctx)
{
    UKE_CAM_REAR_PROBE_RESULT res;
    uke_u32 err;

    RtlZeroMemory(&res, sizeof(res));
    if (ctx->PreInit) {
        /* PlatformPreInit=1: UEFI/external pre-init already powered rails/clocks/pins */
        err = UkeCamHwCciResetAndReadOv13b10(&ctx->HwCtx, &res);
        res.UnwindOk = 1U;
    } else if (ctx->SelfPowerReady) {
        /* Default Windows path: full self-contained bring-up -> READ_ID -> clean reverse unwind */
        err = UkeCamHwProbeRearOv13b10(&ctx->HwCtx, &res);
    } else {
        return STATUS_DEVICE_NOT_READY;
    }

    ctx->LastRearRes = res;
    if (res.CciVersion != 0U) {
        ctx->CciVersion = res.CciVersion;
    }
    ctx->LastIdValue = res.SensId;
    ctx->IdMatch = (res.IdMatch != 0U) ? TRUE : FALSE;
    return UkeCamHwErrToNtStatus(err);
}

static NTSTATUS UkeCamReadFrontId(PUKE_CAM_CTX ctx)
{
    UKE_CAM_FRONT_PROBE_RESULT res;
    uke_u32 err;

    RtlZeroMemory(&res, sizeof(res));
    res.SmmuSlot = UKE_CAM_SMMU_INVALID_IDX;
    res.SmmuBank = UKE_CAM_SMMU_INVALID_IDX;

    if (ctx->PreInit) {
        if (ctx->IsFront && ctx->SpbConnId.QuadPart != 0) {
            UCHAR id[4] = {0};
            NTSTATUS status = UkeCamOpenSpb(ctx);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeCamSpbWrite(ctx, g_UkeCamFront.PageReg, g_UkeCamFront.PageValue);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeCamSpbRead(ctx, (UCHAR)g_UkeCamFront.IdReg, id, 4U);
            if (NT_SUCCESS(status)) {
                res.SensId   = UkeCamIdValue(id, 2U);
                res.Id4      = UkeCamIdValue(id, 4U);
                res.IdMatch  = UkeCamCheckChipId(&g_UkeCamFront, id, 2U) ? 1U : 0U;
                res.UnwindOk = 1U;
                ctx->LastFrontRes     = res;
                ctx->FrontLastIdValue = res.SensId;
                ctx->FrontIdMatch     = (res.IdMatch != 0U) ? TRUE : FALSE;
                if (!ctx->FrontIdMatch) {
                    status = STATUS_DEVICE_CONFIGURATION_ERROR;
                }
            }
            return status;
        }
        /* PlatformPreInit=1 without SPB: direct QUP1_SE0 GENI I2C read (skip self-power/unwind) */
        err = UkeCamHwQup1ReadOv08d10(&ctx->HwCtx, &res);
        res.UnwindOk = 1U;
    } else if (ctx->FrontSelfPowerReady) {
        /* Default Windows path: full self-contained Front OV08D10 bring-up -> READ_ID -> clean unwind */
        err = UkeCamHwProbeFrontOv08d10(&ctx->HwCtx, &res);
    } else {
        return STATUS_DEVICE_NOT_READY;
    }

    ctx->LastFrontRes     = res;
    ctx->FrontLastIdValue = res.SensId;
    ctx->FrontIdMatch     = (res.IdMatch != 0U) ? TRUE : FALSE;
    return UkeCamHwErrToNtStatus(err);
}

static NTSTATUS UkeCamEnsureFrontId(PUKE_CAM_CTX ctx)
{
    NTSTATUS status;

    if (ctx->Stopping) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!ctx->PreInit && !ctx->FrontSelfPowerReady) {
        return STATUS_DEVICE_NOT_READY;
    }

    ctx->FrontIdReadAttempts++;
    status = UkeCamReadFrontId(ctx);
    if (!NT_SUCCESS(status)) {
        ctx->FrontIdReadFailures++;
    }
    ctx->FrontLastNtStatus = (ULONG)status;

    if (ctx->IsFront) {
        ctx->IdReadAttempts = ctx->FrontIdReadAttempts;
        ctx->IdReadFailures = ctx->FrontIdReadFailures;
        ctx->LastNtStatus   = ctx->FrontLastNtStatus;
        ctx->LastIdValue    = ctx->FrontLastIdValue;
        ctx->IdMatch        = ctx->FrontIdMatch;
    }

    UkeCamWriteTelemetry(ctx);
    return status;
}

static NTSTATUS UkeCamEnsureId(PUKE_CAM_CTX ctx)
{
    NTSTATUS status;

    if (ctx->IsFront) {
        return UkeCamEnsureFrontId(ctx);
    }
    if (ctx->Stopping || ctx->BlockedPower) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (!ctx->PreInit && !ctx->SelfPowerReady) {
        return STATUS_DEVICE_NOT_READY;
    }

    ctx->IdReadAttempts++;
    status = UkeCamReadRearId(ctx);
    if (!NT_SUCCESS(status)) {
        ctx->IdReadFailures++;
    }
    ctx->LastNtStatus = (ULONG)status;
    UkeCamWriteTelemetry(ctx);
    return status;
}

static VOID UkeCamFillStatusCommon(
    PUKE_CAM_CTX ctx,
    BOOLEAN wantFront,
    size_t OutputLength,
    PUKE_CAM_STATUS full
)
{
    RtlZeroMemory(full, sizeof(*full));
    if (OutputLength >= sizeof(UKE_CAM_STATUS)) {
        full->Size    = (ULONG)sizeof(UKE_CAM_STATUS);
        full->Version = UKE_CAM_ABI_VERSION;
    } else if (OutputLength >= sizeof(UKE_CAM_STATUS_V2)) {
        full->Size    = (ULONG)sizeof(UKE_CAM_STATUS_V2);
        full->Version = UKE_CAM_ABI_VERSION_V2;
    } else {
        full->Size    = (ULONG)sizeof(UKE_CAM_STATUS_V1);
        full->Version = UKE_CAM_ABI_VERSION_V1;
    }

    full->PlatformPreInit     = ctx->PreInit ? 1U : 0U;
    full->SpbReady            = ctx->SpbReady ? 1U : 0U;
    full->MmCxHlvl            = ctx->HwCtx.MmCxNomHlvl;
    full->MxcHlvl             = ctx->HwCtx.MxcNomHlvl;
    full->MmCxPinned          = ctx->HwCtx.MmCxPinned;
    full->RscId               = ctx->HwCtx.RscId;
    full->FrontSelfPowerReady = ctx->FrontSelfPowerReady ? 1U : 0U;

    /* Always expose v3 Front telemetry so either Rear or Front status inspects Front state */
    full->FrontId4            = ctx->LastFrontRes.Id4;
    full->GeniFwRev           = ctx->LastFrontRes.GeniFwRev;
    full->GeniDmaIf           = ctx->LastFrontRes.GeniDmaIf;
    full->GeniIos             = ctx->LastFrontRes.GeniIos;
    full->GeniMStat           = ctx->LastFrontRes.GeniMStat;
    full->GeniDmaStat         = ctx->LastFrontRes.GeniDmaStat;
    full->FrontProbeStage     = ctx->LastFrontRes.ProbeStage;
    full->SmmuSlot            = ctx->LastFrontRes.SmmuSlot;
    full->SmmuBank            = ctx->LastFrontRes.SmmuBank;
    full->SmmuOwned           = ctx->LastFrontRes.SmmuOwned;
    full->QupVoteBefore       = ctx->LastFrontRes.QupVoteBefore;
    full->QupVoteAfterUnw     = ctx->LastFrontRes.QupVoteAfterUnw;

    if (wantFront) {
        full->IsFront        = 1U;
        full->CciVersion     = ctx->LastFrontRes.GeniFwRev;
        full->CciReady       = (ctx->LastFrontRes.GeniFwRev != 0U &&
                                ctx->LastFrontRes.GeniFwRev != 0xFFFFFFFFU) ? 1U : 0U;
        full->IdReadAttempts = ctx->FrontIdReadAttempts;
        full->IdReadFailures = ctx->FrontIdReadFailures;
        full->LastNtStatus   = ctx->FrontLastNtStatus;
        full->LastIdValue    = ctx->FrontLastIdValue;
        full->IdExpected     = g_UkeCamFront.IdExpected;
        full->IdMatch        = ctx->FrontIdMatch ? 1U : 0U;
        full->BlockedPower   = (!ctx->PreInit && !ctx->FrontSelfPowerReady) ? 1U : 0U;
        full->SelfPowerReady = ctx->FrontSelfPowerReady ? 1U : 0U;

        full->LastHwError    = ctx->LastFrontRes.HwError;
        full->LastHwStep     = ctx->LastFrontRes.LastStep;
        full->RawWord0       = ctx->LastFrontRes.Id4;
        full->SidUsed        = ctx->LastFrontRes.SidUsed;
        full->SidEcho        = 0U;
        full->CciIrqStatus   = ctx->LastFrontRes.GeniMStat;
        full->CciReadLevel   = ctx->LastFrontRes.GeniDmaStat;
        full->RailEnMask     = ctx->LastFrontRes.RailEnMask;
        full->ClkEnMask      = ctx->LastFrontRes.ClkEnMask;
        full->PinMask        = ctx->LastFrontRes.PinMask;
        full->UnwindOk       = ctx->LastFrontRes.UnwindOk;
        full->GdscStatus     = ctx->LastFrontRes.GdscStatus;
    } else {
        full->IsFront        = 0U;
        full->CciVersion     = ctx->CciVersion;
        full->CciReady       = (ctx->CciVersion != 0U && ctx->CciVersion != 0xFFFFFFFFU) ? 1U : 0U;
        full->IdReadAttempts = ctx->IdReadAttempts;
        full->IdReadFailures = ctx->IdReadFailures;
        full->LastNtStatus   = ctx->LastNtStatus;
        full->LastIdValue    = ctx->LastIdValue;
        full->IdExpected     = g_UkeCamRear.IdExpected;
        full->IdMatch        = ctx->IdMatch ? 1U : 0U;
        full->BlockedPower   = ctx->BlockedPower ? 1U : 0U;
        full->SelfPowerReady = ctx->SelfPowerReady ? 1U : 0U;

        full->LastHwError    = ctx->LastRearRes.HwError;
        full->LastHwStep     = ctx->LastRearRes.LastStep;
        full->RawWord0       = ctx->LastRearRes.RawWord0;
        full->SidUsed        = ctx->LastRearRes.SidUsed;
        full->SidEcho        = ctx->LastRearRes.SidEcho;
        full->CciIrqStatus   = ctx->LastRearRes.CciIrqStatus;
        full->CciReadLevel   = ctx->LastRearRes.CciReadLevel;
        full->RailEnMask     = ctx->LastRearRes.RailEnMask;
        full->ClkEnMask      = ctx->LastRearRes.ClkEnMask;
        full->PinMask        = ctx->LastRearRes.PinMask;
        full->UnwindOk       = ctx->LastRearRes.UnwindOk;
        full->GdscStatus     = ctx->LastRearRes.GdscStatus;
    }
}

static VOID EvtIoGetStatusEx(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                             BOOLEAN wantFront)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);
    PVOID outBuf = NULL;
    size_t size = 0;
    NTSTATUS status;
    UKE_CAM_STATUS full;

    if (OutputLength < sizeof(UKE_CAM_STATUS_V1)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }

    UkeCamFillStatusCommon(ctx, wantFront, OutputLength, &full);

    status = WdfRequestRetrieveOutputBuffer(Request, full.Size, &outBuf, &size);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    RtlCopyMemory(outBuf, &full, full.Size);
    UkeCamWriteTelemetry(ctx);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, full.Size);
}

static VOID EvtIoReadId(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                        size_t InputLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(OutputLength);
    UNREFERENCED_PARAMETER(InputLength);
    UNREFERENCED_PARAMETER(IoControlCode);
    status = UkeCamEnsureId(ctx);
    WdfRequestComplete(Request, status);
}

static VOID EvtIoReadFrontId(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                             size_t InputLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(OutputLength);
    UNREFERENCED_PARAMETER(InputLength);
    UNREFERENCED_PARAMETER(IoControlCode);
    status = UkeCamEnsureFrontId(ctx);
    WdfRequestComplete(Request, status);
}

static VOID EvtIoReset(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                       size_t InputLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(OutputLength);
    UNREFERENCED_PARAMETER(InputLength);
    UNREFERENCED_PARAMETER(IoControlCode);
    if (ctx->IsFront) {
        ctx->FrontIdMatch = FALSE;
        ctx->FrontLastIdValue = 0;
        ctx->FrontLastNtStatus = 0;
        RtlZeroMemory(&ctx->LastFrontRes, sizeof(ctx->LastFrontRes));
        ctx->LastFrontRes.SmmuSlot = UKE_CAM_SMMU_INVALID_IDX;
        ctx->LastFrontRes.SmmuBank = UKE_CAM_SMMU_INVALID_IDX;
        if (ctx->PreInit || ctx->FrontSelfPowerReady) {
            status = UkeCamReadFrontId(ctx);
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        ctx->FrontLastNtStatus = (ULONG)status;
        ctx->LastNtStatus = (ULONG)status;
        ctx->LastIdValue = ctx->FrontLastIdValue;
        ctx->IdMatch = ctx->FrontIdMatch;
    } else {
        ctx->IdMatch = FALSE;
        ctx->LastIdValue = 0;
        ctx->LastNtStatus = 0;
        RtlZeroMemory(&ctx->LastRearRes, sizeof(ctx->LastRearRes));
        if (ctx->PreInit || ctx->SelfPowerReady) {
            status = UkeCamReadRearId(ctx);
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        ctx->LastNtStatus = (ULONG)status;
    }
    UkeCamWriteTelemetry(ctx);
    WdfRequestComplete(Request, status);
}

static VOID EvtIoCaptureRaw(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                            size_t InputLength)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);
    UKE_CAM_CAPTURE_REQ req;
    UKE_CAM_CAPTURE_HDR hdr;
    UKE_CAM_STAGE1_RESULT s1;
    PVOID inBuf = NULL;
    PVOID outBuf = NULL;
    size_t inSz = 0, outSz = 0;
    NTSTATUS status;
    PHYSICAL_ADDRESS low = { 0 }, high, boundary = { 0 }, pa;
    PVOID dmaVa = NULL;
    ULONG allocBytes;
    ULONG frameW, frameH, frameStride, frameBytes;
    ULONG copyFrameBytes = 0;
    size_t totalOut = sizeof(UKE_CAM_CAPTURE_HDR);
    BOOLEAN wantFront;

    if (ctx->Stopping) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (OutputLength < sizeof(UKE_CAM_CAPTURE_HDR)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    RtlZeroMemory(&req, sizeof(req));
    req.Size      = sizeof(req);
    req.Flags     = UKE_CAM_CAP_FLAG_COLORBAR;
    req.SettleCnt = 0U;
    req.TimeoutMs = 500U;
    if (InputLength >= sizeof(UKE_CAM_CAPTURE_REQ)) {
        if (NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(UKE_CAM_CAPTURE_REQ), &inBuf, &inSz))) {
            RtlCopyMemory(&req, inBuf, sizeof(req));
        }
    }

    wantFront   = ((req.Flags & UKE_CAM_CAP_FLAG_FRONT) != 0U) ? TRUE : FALSE;
    frameW      = wantFront ? UKE_CAM_FRONT_WIDTH       : UKE_CAM_MODE2_WIDTH;
    frameH      = wantFront ? UKE_CAM_FRONT_HEIGHT      : UKE_CAM_MODE2_HEIGHT;
    frameStride = wantFront ? UKE_CAM_FRONT_STRIDE      : UKE_CAM_MODE2_STRIDE;
    frameBytes  = wantFront ? UKE_CAM_FRONT_FRAME_BYTES : UKE_CAM_MODE2_FRAME_BYTES;
    allocBytes  = wantFront ? 0x00987000UL              : 0x002FC000UL;

    status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_CAM_CAPTURE_HDR), &outBuf, &outSz);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    high.QuadPart = 0xFFFFFFFFLL;
    dmaVa = MmAllocateContiguousMemorySpecifyCache((SIZE_T)allocBytes, low, high, boundary, MmNonCached);
    if (dmaVa == NULL) {
        WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    pa = MmGetPhysicalAddress(dmaVa);
    if ((ULONGLONG)pa.QuadPart == 0ULL || (ULONGLONG)pa.QuadPart > 0xFFFFFFFFULL) {
        MmFreeContiguousMemorySpecifyCache(dmaVa, (SIZE_T)allocBytes, MmNonCached);
        WdfRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }

    RtlZeroMemory(&s1, sizeof(s1));
    if (wantFront) {
        (void)UkeCamHwCaptureFrontRaw10(&ctx->HwCtx,
                                        req.Flags,
                                        req.SettleCnt,
                                        req.TimeoutMs,
                                        (volatile uke_u8 *)dmaVa,
                                        (uke_u64)pa.QuadPart,
                                        frameBytes,
                                        &s1);
    } else {
        (void)UkeCamHwCaptureRearRaw10(&ctx->HwCtx,
                                       req.Flags,
                                       req.SettleCnt,
                                       req.TimeoutMs,
                                       (volatile uke_u8 *)dmaVa,
                                       (uke_u64)pa.QuadPart,
                                       frameBytes,
                                       &s1);
    }

    RtlZeroMemory(&hdr, sizeof(hdr));
    hdr.Size             = sizeof(hdr);
    hdr.HwError          = s1.HwError;
    hdr.LastStep         = s1.LastStep;
    hdr.FlagsUsed        = s1.FlagsUsed;
    hdr.Width            = frameW;
    hdr.Height           = frameH;
    hdr.Stride           = frameStride;
    hdr.SensId           = s1.SensId;
    hdr.SidUsed          = s1.SidUsed;
    hdr.RegsWritten      = s1.RegsWritten;
    hdr.StreamOnReadback = s1.StreamOnReadback;
    hdr.CsidHwVer        = s1.CsidHwVer;
    hdr.VfeTopHwVer      = s1.VfeTopHwVer;
    hdr.VfeBusHwVer      = s1.VfeBusHwVer;
    hdr.RxIrqStat        = s1.RxIrqStat;
    hdr.Rdi0IrqStat      = s1.Rdi0IrqStat;
    hdr.BufDoneIrqStat   = s1.BufDoneIrqStat;
    hdr.BusIrqStat       = s1.BusIrqStat;
    hdr.TotalPkts        = s1.TotalPkts;
    hdr.StatsEcc         = s1.StatsEcc;
    hdr.TotalCrcErr      = s1.TotalCrcErr;
    hdr.FormatMeasure0   = s1.FormatMeasure0;
    hdr.ByteCntrPing     = s1.ByteCntrPing;
    hdr.WmAddrStat0      = s1.WmAddrStat0;
    hdr.BusViolation     = s1.BusViolation;
    hdr.BusOverflow      = s1.BusOverflow;
    hdr.BusImgSizeViol   = s1.BusImgSizeViol;
    hdr.SmmuSlot         = s1.SmmuSlot;
    hdr.SmmuBank         = s1.SmmuBank;
    hdr.PollElapsedMs    = s1.PollElapsedMs;
    hdr.NonSentinelBytes = s1.NonSentinelBytes;
    hdr.FirstWords[0]    = s1.FirstWords[0];
    hdr.FirstWords[1]    = s1.FirstWords[1];
    hdr.FirstWords[2]    = s1.FirstWords[2];
    hdr.FirstWords[3]    = s1.FirstWords[3];
    hdr.Stage1ClkMask    = s1.Stage1ClkMask;
    hdr.UnwindOk         = s1.UnwindOk;
    hdr.QchStatus        = s1.QchStatus;
    hdr.CamnocRtCbcr     = s1.CamnocRtCbcr;
    hdr.CamnocNrtCbcr    = s1.CamnocNrtCbcr;
    hdr.GccHfAxiCbcr     = s1.GccHfAxiCbcr;
    hdr.GccSfAxiCbcr     = s1.GccSfAxiCbcr;
    hdr.CestaNd0Sts      = s1.CestaNd0Sts;

    if (outSz >= sizeof(UKE_CAM_CAPTURE_HDR) + frameBytes) {
        copyFrameBytes = frameBytes;
        hdr.FrameBytes = copyFrameBytes;
        RtlCopyMemory((PUCHAR)outBuf + sizeof(UKE_CAM_CAPTURE_HDR), dmaVa, copyFrameBytes);
        totalOut = sizeof(UKE_CAM_CAPTURE_HDR) + copyFrameBytes;
    }
    RtlCopyMemory(outBuf, &hdr, sizeof(hdr));
    MmFreeContiguousMemorySpecifyCache(dmaVa, (SIZE_T)allocBytes, MmNonCached);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, totalOut);
}

static VOID EvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutputLength,
                               size_t InputLength, ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_CAM_CTX ctx = UkeCamGetCtx(device);

    switch (IoControlCode) {
    case IOCTL_UKE_CAM_GET_STATUS:
        EvtIoGetStatusEx(Queue, Request, OutputLength, ctx->IsFront);
        break;
    case IOCTL_UKE_CAM_READ_ID:
        EvtIoReadId(Queue, Request, OutputLength, InputLength, IoControlCode);
        break;
    case IOCTL_UKE_CAM_RESET:
        EvtIoReset(Queue, Request, OutputLength, InputLength, IoControlCode);
        break;
    case IOCTL_UKE_CAM_GET_FRONT_STATUS:
        EvtIoGetStatusEx(Queue, Request, OutputLength, TRUE);
        break;
    case IOCTL_UKE_CAM_READ_FRONT_ID:
        EvtIoReadFrontId(Queue, Request, OutputLength, InputLength, IoControlCode);
        break;
    case IOCTL_UKE_CAM_CAPTURE_RAW:
        EvtIoCaptureRaw(Queue, Request, OutputLength, InputLength);
        break;
    default:
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        break;
    }
}

static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw,
                                         WDFCMRESLIST ResourcesTranslated)
{
    PUKE_CAM_CTX ctx = UkeCamGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    ctx->LastFrontRes.SmmuSlot = UKE_CAM_SMMU_INVALID_IDX;
    ctx->LastFrontRes.SmmuBank = UKE_CAM_SMMU_INVALID_IDX;

    for (i = 0; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }
        if (!ctx->IsFront && desc->Type == CmResourceTypeMemory && !ctx->CciMapped &&
            desc->u.Memory.Start.QuadPart == UKE_CAM_CCI0_BASE &&
            desc->u.Memory.Length >= UKE_CAM_CCI0_SIZE) {
            ctx->CciPhys = desc->u.Memory.Start;
            ctx->CciLength = desc->u.Memory.Length;
            ctx->CciBase = MmMapIoSpaceEx(ctx->CciPhys, ctx->CciLength,
                                          PAGE_NOCACHE | PAGE_READWRITE);
            if (ctx->CciBase != NULL) {
                ctx->CciMapped = TRUE;
            }
        } else if (desc->Type == CmResourceTypeConnection) {
            if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
                ctx->SpbConnId.LowPart = desc->u.Connection.IdLowPart;
                ctx->SpbConnId.HighPart = desc->u.Connection.IdHighPart;
            }
        }
    }

    ctx->PreInit          = UkeCamReadRegistryDword(Device, L"PlatformPreInit", 0U) != 0U;
    ctx->AutoProbeOnStart = UkeCamReadRegistryDword(Device, L"AutoProbeOnStart", 0U) != 0U;

    UkeCamInitSelfPower(ctx);
    if (!ctx->IsFront) {
        ctx->BlockedPower = (!ctx->PreInit && !ctx->SelfPowerReady);
        if (ctx->CciMapped && ctx->PreInit) {
            ctx->CciVersion = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)ctx->CciBase + UKE_CCI_HW_VERSION));
        } else if (ctx->AutoProbeOnStart && !ctx->BlockedPower) {
            (void)UkeCamEnsureId(ctx);
        }
    } else {
        ctx->BlockedPower = (!ctx->PreInit && !ctx->FrontSelfPowerReady);
        if (ctx->AutoProbeOnStart && !ctx->BlockedPower) {
            (void)UkeCamEnsureFrontId(ctx);
        }
    }

    UkeCamWriteTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PUKE_CAM_CTX ctx = UkeCamGetCtx(Device);

    UNREFERENCED_PARAMETER(Translated);
    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    ctx->SpbReady = FALSE;
    ctx->SpbConnId.QuadPart = 0;
    ctx->PreInit = FALSE;
    ctx->BlockedPower = TRUE;
    ctx->CciVersion = 0;
    UkeCamUnmapSelfPowerMmio(ctx);
    if (ctx->CciMapped && ctx->CciBase != NULL) {
        MmUnmapIoSpace(ctx->CciBase, ctx->CciLength);
        ctx->CciBase = NULL;
        ctx->CciMapped = FALSE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    PUKE_CAM_CTX ctx = UkeCamGetCtx(Device);
    UNREFERENCED_PARAMETER(Previous);
    ctx->Stopping = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PUKE_CAM_CTX ctx = UkeCamGetCtx(Device);
    UNREFERENCED_PARAMETER(Target);
    ctx->Stopping = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    PUKE_CAM_CTX ctx;
    UNICODE_STRING linkName;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnp.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnp.EvtDeviceD0Exit = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    WdfDeviceInitSetExclusive(DeviceInit, FALSE);
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, UKE_CAM_CTX);
    attributes.SynchronizationScope = WdfSynchronizationScopeNone;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    ctx = UkeCamGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;

    /* Select front/rear from the INF registry value. */
    ctx->IsFront = UkeCamReadRegistryDword(device, L"CameraFront", 0U) != 0U;
    ctx->Info    = ctx->IsFront ? &g_UkeCamFront : &g_UkeCamRear;

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_CAMERA, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlInitUnicodeString(&linkName, ctx->IsFront ? L"\\DosDevices\\UkeCameraFront"
                                                 : L"\\DosDevices\\UkeCameraRear");
    status = WdfDeviceCreateSymbolicLink(device, &linkName);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.PowerManaged = WdfTrue;
    queueConfig.EvtIoDeviceControl = EvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeCamWriteTelemetry(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}
