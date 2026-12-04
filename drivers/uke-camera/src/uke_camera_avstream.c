// SPDX-License-Identifier: MIT
/*
 * uke_camera_avstream.c - Pure Kernel AVStream (ks.sys) Dual-Camera Driver
 * for Xiaomi Pad 7 (SM7675 / uke) Windows 11 ARM64.
 *
 * Exposes TWO native Windows Camera interfaces (KSCATEGORY_VIDEO_CAMERA /
 * KSCATEGORY_CAPTURE / KSCATEGORY_VIDEO) from a single ACPI\UKEC0001 PDO
 * without requiring DSDT modifications:
 *   - Filter 0: Rear Camera  OV13B10 (1024x576  @ 30 fps NV12, 4-lane CSIPHY1)
 *   - Filter 1: Front Camera OV08D10 (1600x1200 @ 30 fps NV12, 2-lane CSIPHY4)
 *
 * Shared hardware (IFE-Lite0 / CSID-Lite0 / CAMCC / CAM_CESTA) is serialized
 * by a device-level KMUTEX so switching Rear <-> Front in Windows Camera app
 * cleanly stops one sensor and brings up the other with zero resource races.
 */

#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <windef.h>
#include <ks.h>
#include <ksmedia.h>
#ifdef _M_ARM64
#include <intrin.h>
#endif
#pragma warning(pop)

#include "uke_camera_model.h"
#include "uke_camera_hw.h"
#include "uke_camera_isp.h"

#define UKE_CAM_POOL_TAG            'maCU'
#define UKE_CAM_FRAME_DURATION_100N 333333LL /* 30.0 fps */
#define UKE_CAM_WARMUP_FRAMES       2U

/* KSDATAFORMAT_SUBTYPE_NV12 is absent from WDK ksmedia.h; define explicitly ('NV12') */
static const GUID UKE_SUBTYPE_NV12 = {
    0x3231564EU, 0x0000U, 0x0010U,
    { 0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U }
};

/* Distinct filter factory reference GUIDs (matched in uke_camera.inf AddInterface) */
/* {A1F2B3C4-5D6E-4789-9A0B-1C2D3E4F5A01} */
static const GUID UKE_CAM_FILTER_REAR_GUID = {
    0xA1F2B3C4U, 0x5D6EU, 0x4789U,
    { 0x9AU, 0x0BU, 0x1CU, 0x2DU, 0x3EU, 0x4FU, 0x5AU, 0x01U }
};

/* {A1F2B3C4-5D6E-4789-9A0B-1C2D3E4F5A02} */
static const GUID UKE_CAM_FILTER_FRONT_GUID = {
    0xA1F2B3C4U, 0x5D6EU, 0x4789U,
    { 0x9AU, 0x0BU, 0x1CU, 0x2DU, 0x3EU, 0x4FU, 0x5AU, 0x02U }
};

/* Per-sensor live user controls (indexed 0 = Rear, 1 = Front) */
typedef struct _UKE_CAM_CTRL_STATE {
    LONG  Brightness;       /* [-50..+50], default 0 */
    LONG  WhiteBalance;     /* [2800..6500], default 5000 */
    ULONG WhiteBalanceFlags;/* KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO / MANUAL */
    LONG  Exposure;         /* [-11..-1], default -5 */
    ULONG ExposureFlags;    /* KSPROPERTY_CAMERACONTROL_FLAGS_AUTO / MANUAL */
} UKE_CAM_CTRL_STATE;

typedef struct _UKE_CAM_PIN_CTX UKE_CAM_PIN_CTX, *PUKE_CAM_PIN_CTX;

typedef struct _UKE_CAM_DEV_EXT {
    PKSDEVICE            Device;
    KEVENT               HwLock; /* SynchronizationEvent (initially signaled): safe across threads & syscalls */
    UKE_CAM_HW_CTX       HwCtx;
    BOOLEAN              RearReady;
    BOOLEAN              FrontReady;

    /* Mapped MMIO regions */
    PVOID                CciBase;
    ULONG                CciLength;
    PVOID                CmdDbBase;
    PVOID                RscBase;
    PVOID                GccCamPageBase;
    PVOID                CamCcBase;
    PVOID                TlmmBase;
    PVOID                GccQup1S0PageBase;
    PVOID                GccQup1WrapPageBase;
    PVOID                GccVotePageBase;
    PVOID                Qup1Se0Base;
    PVOID                SmmuBase;
    PVOID                Csiphy1Base;
    PVOID                Csiphy4Base;
    PVOID                IfeLite0Base;
    PVOID                CpasTopBase;
    PVOID                CamCestaBase;

    UKE_CAM_CTRL_STATE   Ctrl[2];
    PUKE_CAM_PIN_CTX     ActivePin;

    /* Lightweight live diagnostics (flushed to Services\uke_camera\Parameters) */
    volatile LONG        DiagStartCalls;
    volatile LONG        DiagStartOk;
    volatile LONG        DiagStartLastErr;
    volatile LONG        DiagStartLastStep;
    volatile LONG        DiagWaitOk;
    volatile LONG        DiagWaitTimeout;
    volatile LONG        DiagFramesReady;
    volatile LONG        DiagProcessCalls;
    volatile LONG        DiagSpNull;
    volatile LONG        DiagSpShort;
    volatile LONG        DiagSpRemaining;
    volatile LONG        DiagHdrExtent;
    volatile LONG        DiagNotReady;
    volatile LONG        DiagDelivered;
    volatile LONG        DiagStopCalls;
} UKE_CAM_DEV_EXT, *PUKE_CAM_DEV_EXT;

struct _UKE_CAM_PIN_CTX {
    PUKE_CAM_DEV_EXT       DevExt;
    PKSPIN                 Pin;
    BOOLEAN                IsFront;
    BOOLEAN                DmaAllocated;
    BOOLEAN                Streaming;
    BOOLEAN                HwLockHeld;

    volatile uke_u8       *BufVa[2];
    uke_u64                BufPa[2];
    uke_u32                DmaBytes;
    uke_u8                *RowScratch;
    uke_u32                RowScratchBytes;
    uke_u8                *Nv12Buf[2];
    uke_u32                OutFrameBytes;

    FAST_MUTEX             FrameLock;
    uke_u32                ReadyNv12Idx;
    ULONGLONG              ReadySeq;
    ULONGLONG              DeliveredSeq;
    LONGLONG               ReadyPts100Ns;

    UKE_ISP_GEOM           IspGeom;
    UKE_ISP_STATE          IspState;
    UKE_CAM_STREAM_SESSION Session;

    volatile LONG          StopFlag;
    KEVENT                 StopEvent;
    PKTHREAD               WorkerThread;

    LONGLONG               StartTime100Ns;
    ULONGLONG              PictureNumber;
    ULONGLONG              DroppedFrames;
};

/* =========================================================================
 * Hardware Callbacks & MMIO Helpers (100% framework-agnostic)
 * ========================================================================= */

static VOID UkeCamHwDelayUsCb(void *UserCtx, uke_u32 Microseconds)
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

static uke_u64 UkeCamHwGetTimeUsCb(void *UserCtx)
{
    UNREFERENCED_PARAMETER(UserCtx);
    return (uke_u64)(KeQueryInterruptTime() / 10ULL);
}

static int UkeCamHwAllocDmaCb(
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

    UNREFERENCED_PARAMETER(UserCtx);
    if (OutVa == NULL || OutPa == NULL || Bytes == 0U) {
        return 0;
    }
    *OutVa = NULL;
    *OutPa = 0ULL;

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
    RtlZeroMemory(va, (SIZE_T)Bytes);
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
    *OutVa = (volatile uke_u8 *)va;
    *OutPa = (uke_u64)pa.QuadPart;
    return 1;
}

static void UkeCamHwFreeDmaCb(void *UserCtx, volatile uke_u8 *Va, uke_u32 Bytes)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Va != NULL && Bytes > 0U) {
        MmFreeContiguousMemorySpecifyCache((PVOID)(ULONG_PTR)Va, (SIZE_T)Bytes, MmNonCached);
    }
}

static PVOID UkeCamMapFixed(ULONGLONG physAddr, ULONG size)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)physAddr;
    return MmMapIoSpaceEx(pa, size, PAGE_NOCACHE | PAGE_READWRITE);
}

static VOID UkeCamUnmapAllMmio(PUKE_CAM_DEV_EXT devExt)
{
    if (devExt->CamCestaBase != NULL)        { MmUnmapIoSpace(devExt->CamCestaBase,        UKE_CAM_CESTA_SIZE);           devExt->CamCestaBase        = NULL; }
    if (devExt->CpasTopBase != NULL)         { MmUnmapIoSpace(devExt->CpasTopBase,         UKE_CAM_CPAS_TOP_SIZE);        devExt->CpasTopBase         = NULL; }
    if (devExt->IfeLite0Base != NULL)        { MmUnmapIoSpace(devExt->IfeLite0Base,        UKE_CAM_IFE_LITE0_SIZE);       devExt->IfeLite0Base        = NULL; }
    if (devExt->Csiphy4Base != NULL)         { MmUnmapIoSpace(devExt->Csiphy4Base,         UKE_CAM_CSIPHY4_SIZE);         devExt->Csiphy4Base         = NULL; }
    if (devExt->Csiphy1Base != NULL)         { MmUnmapIoSpace(devExt->Csiphy1Base,         UKE_CAM_CSIPHY1_SIZE);         devExt->Csiphy1Base         = NULL; }
    if (devExt->SmmuBase != NULL)            { MmUnmapIoSpace(devExt->SmmuBase,            UKE_CAM_APPS_SMMU_SIZE);       devExt->SmmuBase            = NULL; }
    if (devExt->Qup1Se0Base != NULL)         { MmUnmapIoSpace(devExt->Qup1Se0Base,         UKE_CAM_QUP1_SE0_SIZE);        devExt->Qup1Se0Base         = NULL; }
    if (devExt->GccVotePageBase != NULL)     { MmUnmapIoSpace(devExt->GccVotePageBase,     UKE_CAM_GCC_VOTE_PAGE_SIZE);   devExt->GccVotePageBase     = NULL; }
    if (devExt->GccQup1WrapPageBase != NULL) { MmUnmapIoSpace(devExt->GccQup1WrapPageBase, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);devExt->GccQup1WrapPageBase = NULL; }
    if (devExt->GccQup1S0PageBase != NULL)   { MmUnmapIoSpace(devExt->GccQup1S0PageBase,   UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);devExt->GccQup1S0PageBase   = NULL; }
    if (devExt->TlmmBase != NULL)            { MmUnmapIoSpace(devExt->TlmmBase,            UKE_CAM_TLMM_SIZE);            devExt->TlmmBase            = NULL; }
    if (devExt->CamCcBase != NULL)           { MmUnmapIoSpace(devExt->CamCcBase,           UKE_CAM_CAMCC_SIZE);           devExt->CamCcBase           = NULL; }
    if (devExt->GccCamPageBase != NULL)      { MmUnmapIoSpace(devExt->GccCamPageBase,      UKE_CAM_GCC_CAM_PAGE_SIZE);    devExt->GccCamPageBase      = NULL; }
    if (devExt->RscBase != NULL)             { MmUnmapIoSpace(devExt->RscBase,             UKE_CAM_APPS_RSC_SIZE);        devExt->RscBase             = NULL; }
    if (devExt->CmdDbBase != NULL)           { MmUnmapIoSpace(devExt->CmdDbBase,           UKE_CAM_CMDDB_SIZE);           devExt->CmdDbBase           = NULL; }
    if (devExt->CciBase != NULL)             { MmUnmapIoSpace(devExt->CciBase,             devExt->CciLength);            devExt->CciBase             = NULL; devExt->CciLength = 0U; }
    devExt->RearReady  = FALSE;
    devExt->FrontReady = FALSE;
}

static NTSTATUS UkeCamHwErrToStatus(uke_u32 err)
{
    switch (err) {
    case UKE_CAM_HW_OK:                 return STATUS_SUCCESS;
    case UKE_CAM_HW_ERR_INVALID_PARAM:  return STATUS_INVALID_PARAMETER;
    case UKE_CAM_HW_ERR_DMA_ALLOC:      return STATUS_INSUFFICIENT_RESOURCES;
    case UKE_CAM_HW_ERR_RSC_BUSY:       return STATUS_DEVICE_BUSY;
    case UKE_CAM_HW_ERR_NOT_MAPPED:     return STATUS_DEVICE_NOT_READY;
    case UKE_CAM_HW_ERR_CAPTURE_TO:
    case UKE_CAM_HW_ERR_RSC_TIMEOUT:
    case UKE_CAM_HW_ERR_CLK_TIMEOUT:
    case UKE_CAM_HW_ERR_GDSC_TIMEOUT:
    case UKE_CAM_HW_ERR_PLL_TIMEOUT:
    case UKE_CAM_HW_ERR_CCI_TIMEOUT:
    case UKE_CAM_HW_ERR_GENI_TIMEOUT:   return STATUS_IO_TIMEOUT;
    default:                            return STATUS_IO_DEVICE_ERROR;
    }
}

/* =========================================================================
 * Pin Streaming Worker & Lifecycle Helpers
 * ========================================================================= */

static VOID UkeCamWriteDiag(PUKE_CAM_DEV_EXT devExt)
{
    UNICODE_STRING keyPath;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0U;

    if (devExt == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\uke_camera\\Parameters");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        return;
    }
    {
        struct { PCWSTR name; LONG val; } items[] = {
            { L"StartCalls",    devExt->DiagStartCalls },
            { L"StartOk",       devExt->DiagStartOk },
            { L"StartLastErr",  devExt->DiagStartLastErr },
            { L"StartLastStep", devExt->DiagStartLastStep },
            { L"WaitOk",        devExt->DiagWaitOk },
            { L"WaitTimeout",   devExt->DiagWaitTimeout },
            { L"FramesReady",   devExt->DiagFramesReady },
            { L"ProcessCalls",  devExt->DiagProcessCalls },
            { L"SpNull",        devExt->DiagSpNull },
            { L"SpShort",       devExt->DiagSpShort },
            { L"SpRemaining",   devExt->DiagSpRemaining },
            { L"HdrExtent",     devExt->DiagHdrExtent },
            { L"NotReady",      devExt->DiagNotReady },
            { L"Delivered",     devExt->DiagDelivered },
            { L"StopCalls",     devExt->DiagStopCalls },
        };
        ULONG i;
        for (i = 0U; i < SIZEOF_ARRAY(items); ++i) {
            UNICODE_STRING vn;
            ULONG v = (ULONG)items[i].val;
            RtlInitUnicodeString(&vn, items[i].name);
            (void)ZwSetValueKey(hKey, &vn, 0, REG_DWORD, &v, sizeof(v));
        }
    }
    ZwClose(hKey);
}

static VOID UkeCamPinFreeBuffers(PUKE_CAM_PIN_CTX pinCtx)
{
    if (pinCtx->Nv12Buf[1] != NULL) {
        ExFreePoolWithTag(pinCtx->Nv12Buf[1], UKE_CAM_POOL_TAG);
        pinCtx->Nv12Buf[1] = NULL;
    }
    if (pinCtx->Nv12Buf[0] != NULL) {
        ExFreePoolWithTag(pinCtx->Nv12Buf[0], UKE_CAM_POOL_TAG);
        pinCtx->Nv12Buf[0] = NULL;
    }
    if (pinCtx->BufVa[1] != NULL) {
        UkeCamHwFreeDmaCb(pinCtx->DevExt, pinCtx->BufVa[1], pinCtx->DmaBytes);
        pinCtx->BufVa[1] = NULL;
        pinCtx->BufPa[1] = 0ULL;
    }
    if (pinCtx->BufVa[0] != NULL) {
        UkeCamHwFreeDmaCb(pinCtx->DevExt, pinCtx->BufVa[0], pinCtx->DmaBytes);
        pinCtx->BufVa[0] = NULL;
        pinCtx->BufPa[0] = 0ULL;
    }
    if (pinCtx->RowScratch != NULL) {
        ExFreePoolWithTag(pinCtx->RowScratch, UKE_CAM_POOL_TAG);
        pinCtx->RowScratch = NULL;
        pinCtx->RowScratchBytes = 0U;
    }
    pinCtx->DmaAllocated = FALSE;
}

static NTSTATUS UkeCamPinAllocBuffers(PUKE_CAM_PIN_CTX pinCtx)
{
    if (pinCtx->DmaAllocated) {
        return STATUS_SUCCESS;
    }
    pinCtx->DmaBytes        = pinCtx->IsFront ? UKE_ISP_FRONT_DMA_BYTES  : UKE_ISP_REAR_DMA_BYTES;
    pinCtx->OutFrameBytes   = pinCtx->IsFront ? UKE_ISP_FRONT_NV12_BYTES : UKE_ISP_REAR_NV12_BYTES;
    pinCtx->RowScratchBytes = 4U * pinCtx->IspGeom.SrcStride;

    pinCtx->RowScratch = (uke_u8 *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (SIZE_T)pinCtx->RowScratchBytes, UKE_CAM_POOL_TAG);
    if (pinCtx->RowScratch == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pinCtx->Nv12Buf[0] = (uke_u8 *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (SIZE_T)pinCtx->OutFrameBytes, UKE_CAM_POOL_TAG);
    pinCtx->Nv12Buf[1] = (uke_u8 *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (SIZE_T)pinCtx->OutFrameBytes, UKE_CAM_POOL_TAG);
    if (pinCtx->Nv12Buf[0] == NULL || pinCtx->Nv12Buf[1] == NULL) {
        UkeCamPinFreeBuffers(pinCtx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!UkeCamHwAllocDmaCb(pinCtx->DevExt, pinCtx->DmaBytes, &pinCtx->BufVa[0], &pinCtx->BufPa[0])) {
        UkeCamPinFreeBuffers(pinCtx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!UkeCamHwAllocDmaCb(pinCtx->DevExt, pinCtx->DmaBytes, &pinCtx->BufVa[1], &pinCtx->BufPa[1])) {
        UkeCamPinFreeBuffers(pinCtx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pinCtx->DmaAllocated = TRUE;
    return STATUS_SUCCESS;
}

static VOID UkeCamSyncControlsToIsp(PUKE_CAM_PIN_CTX pinCtx)
{
    const UKE_CAM_CTRL_STATE *ctrl = &pinCtx->DevExt->Ctrl[pinCtx->IsFront ? 1U : 0U];
    pinCtx->IspState.BrightnessOffset = (uke_i32)ctrl->Brightness;
    pinCtx->IspState.AwbAuto          = ((ctrl->WhiteBalanceFlags & KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO) != 0U) ? 1U : 0U;
    pinCtx->IspState.ManualWbKelvin   = (uke_u32)ctrl->WhiteBalance;
    pinCtx->IspState.AeAuto           = ((ctrl->ExposureFlags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U) ? 1U : 0U;
    pinCtx->IspState.ManualExpEv      = (uke_i32)ctrl->Exposure;
}

static VOID UkeCamStreamWorker(PVOID StartContext)
{
    PUKE_CAM_PIN_CTX pinCtx = (PUKE_CAM_PIN_CTX)StartContext;
    PUKE_CAM_DEV_EXT devExt = pinCtx->DevExt;
    uke_u32 warmupCount = 0U;
    uke_u32 writeIdx = 0U;

    while (InterlockedCompareExchange(&pinCtx->StopFlag, 0, 0) == 0) {
        uke_u32 bufIdx = 0U;
        uke_u32 hwErr;
        UKE_ISP_STATS stats;
        uke_u32 newExp = 0U, newGain = 0U;
        int aeChanged = 0;
        LONGLONG pts;

        hwErr = UkeCamHwStreamWaitFrame(
            &devExt->HwCtx,
            &pinCtx->Session,
            1000U,
            (const volatile uke_u32 *)&pinCtx->StopFlag,
            &bufIdx);

        if (InterlockedCompareExchange(&pinCtx->StopFlag, 0, 0) != 0) {
            break;
        }
        if (hwErr != UKE_CAM_HW_OK) {
            LONG tmo = InterlockedIncrement(&devExt->DiagWaitTimeout);
            if (tmo <= 3 || (tmo % 5) == 0) {
                UkeCamWriteDiag(devExt);
            }
            continue;
        }
        InterlockedIncrement(&devExt->DiagWaitOk);

        /* Skip initial dark startup frames out of sensor sleep */
        if (warmupCount < UKE_CAM_WARMUP_FRAMES) {
            warmupCount++;
            continue;
        }

        UkeCamSyncControlsToIsp(pinCtx);

        RtlZeroMemory(&stats, sizeof(stats));
        (void)UkeIspConvertRaw10ToNv12(
            &pinCtx->IspGeom,
            pinCtx->BufVa[bufIdx],
            pinCtx->RowScratch,
            pinCtx->Nv12Buf[writeIdx],
            &pinCtx->IspState,
            &stats);

        pts = (LONGLONG)KeQueryInterruptTime() - pinCtx->StartTime100Ns;

        /* Publish completed NV12 staging buffer cleanly; never hold KS locks here */
        ExAcquireFastMutex(&pinCtx->FrameLock);
        if (pinCtx->ReadySeq > pinCtx->DeliveredSeq) {
            pinCtx->DroppedFrames++;
        }
        pinCtx->ReadyNv12Idx  = writeIdx;
        pinCtx->ReadyPts100Ns = pts;
        pinCtx->ReadySeq++;
        ExReleaseFastMutex(&pinCtx->FrameLock);
        writeIdx ^= 1U;
        {
            LONG rdy = InterlockedIncrement(&devExt->DiagFramesReady);
            if (rdy <= 3 || (rdy % 15) == 0) {
                UkeCamWriteDiag(devExt);
            }
        }

        /* Non-blocking wakeup into AVStrMiniPinProcess (100% deadlock-free!) */
        KsPinAttemptProcessing(pinCtx->Pin, TRUE);

        /* 10 Hz damped AE + Gray-World AWB */
        UkeIspUpdateAeAwb(&pinCtx->IspState, &stats, &newExp, &newGain, &aeChanged);
        if (aeChanged && InterlockedCompareExchange(&pinCtx->StopFlag, 0, 0) == 0) {
            (void)UkeCamHwStreamSetExpGain(&devExt->HwCtx, &pinCtx->Session, newExp, newGain);
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID UkeCamPinStopStream(PUKE_CAM_PIN_CTX pinCtx)
{
    if (pinCtx == NULL) {
        return;
    }

    InterlockedExchange(&pinCtx->StopFlag, 1);
    KeSetEvent(&pinCtx->StopEvent, IO_NO_INCREMENT, FALSE);

    if (pinCtx->WorkerThread != NULL) {
        (void)KeWaitForSingleObject(pinCtx->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(pinCtx->WorkerThread);
        pinCtx->WorkerThread = NULL;
    }

    if (pinCtx->Streaming) {
        (void)UkeCamHwStreamStop(&pinCtx->DevExt->HwCtx, &pinCtx->Session);
        pinCtx->Streaming = FALSE;
    }

    if (pinCtx->DevExt->ActivePin == pinCtx) {
        pinCtx->DevExt->ActivePin = NULL;
    }
    if (pinCtx->HwLockHeld) {
        pinCtx->HwLockHeld = FALSE;
        KeSetEvent(&pinCtx->DevExt->HwLock, IO_NO_INCREMENT, FALSE);
    }
    InterlockedIncrement(&pinCtx->DevExt->DiagStopCalls);
    UkeCamWriteDiag(pinCtx->DevExt);
}

static NTSTATUS UkeCamPinStartStream(PUKE_CAM_PIN_CTX pinCtx)
{
    PUKE_CAM_DEV_EXT devExt = pinCtx->DevExt;
    LARGE_INTEGER lockTimeout;
    NTSTATUS status;
    uke_u32 hwErr;
    HANDLE threadHandle = NULL;

    InterlockedIncrement(&devExt->DiagStartCalls);
    if (pinCtx->Streaming) {
        return STATUS_SUCCESS;
    }
    if (!pinCtx->DmaAllocated) {
        status = UkeCamPinAllocBuffers(pinCtx);
        if (!NT_SUCCESS(status)) {
            devExt->DiagStartLastErr = (LONG)status;
            UkeCamWriteDiag(devExt);
            return status;
        }
    }
    if (pinCtx->IsFront ? !devExt->FrontReady : !devExt->RearReady) {
        devExt->DiagStartLastErr = (LONG)STATUS_DEVICE_NOT_READY;
        UkeCamWriteDiag(devExt);
        return STATUS_DEVICE_NOT_READY;
    }

    /* Serialize shared IFE-Lite0 / CSID-Lite0 / CAM_CESTA across Rear & Front filters */
    lockTimeout.QuadPart = -15000000LL; /* 1500 ms wait for seamless Rear <-> Front switch */
    status = KeWaitForSingleObject(&devExt->HwLock, Executive, KernelMode, FALSE, &lockTimeout);
    if (status != STATUS_SUCCESS) {
        devExt->DiagStartLastErr = (LONG)STATUS_DEVICE_BUSY;
        UkeCamWriteDiag(devExt);
        return STATUS_DEVICE_BUSY;
    }
    pinCtx->HwLockHeld = TRUE;

    UkeIspStateInit(&pinCtx->IspState, pinCtx->IsFront ? 1U : 0U);
    UkeCamSyncControlsToIsp(pinCtx);

    hwErr = UkeCamHwStreamStart(
        &devExt->HwCtx,
        pinCtx->IsFront ? 1U : 0U,
        pinCtx->BufPa[0],
        pinCtx->BufPa[1],
        pinCtx->DmaBytes,
        &pinCtx->Session);
    devExt->DiagStartLastErr  = (LONG)hwErr;
    devExt->DiagStartLastStep = (LONG)pinCtx->Session.LastStep;
    if (hwErr != UKE_CAM_HW_OK) {
        pinCtx->HwLockHeld = FALSE;
        KeSetEvent(&devExt->HwLock, IO_NO_INCREMENT, FALSE);
        UkeCamWriteDiag(devExt);
        return UkeCamHwErrToStatus(hwErr);
    }
    InterlockedIncrement(&devExt->DiagStartOk);
    UkeCamWriteDiag(devExt);

    pinCtx->Streaming      = TRUE;
    pinCtx->PictureNumber  = 0ULL;
    pinCtx->DroppedFrames  = 0ULL;
    pinCtx->ReadySeq       = 0ULL;
    pinCtx->DeliveredSeq   = 0ULL;
    pinCtx->ReadyNv12Idx   = 0U;
    pinCtx->StartTime100Ns = (LONGLONG)KeQueryInterruptTime();
    devExt->ActivePin      = pinCtx;

    InterlockedExchange(&pinCtx->StopFlag, 0);
    KeResetEvent(&pinCtx->StopEvent);

    status = PsCreateSystemThread(
        &threadHandle,
        THREAD_ALL_ACCESS,
        NULL,
        NULL,
        NULL,
        UkeCamStreamWorker,
        pinCtx);
    if (!NT_SUCCESS(status)) {
        UkeCamPinStopStream(pinCtx);
        return status;
    }

    status = ObReferenceObjectByHandle(
        threadHandle,
        THREAD_ALL_ACCESS,
        *PsThreadType,
        KernelMode,
        (PVOID *)&pinCtx->WorkerThread,
        NULL);
    ZwClose(threadHandle);
    if (!NT_SUCCESS(status)) {
        pinCtx->WorkerThread = NULL;
        UkeCamPinStopStream(pinCtx);
        return status;
    }

    return STATUS_SUCCESS;
}

/* =========================================================================
 * Pin Dispatch Callbacks & Format Intersection
 * ========================================================================= */

static BOOLEAN UkeCamIsFrontFilter(PKSFILTER Filter)
{
    if (Filter == NULL || Filter->Descriptor == NULL || Filter->Descriptor->ReferenceGuid == NULL) {
        return FALSE;
    }
    return IsEqualGUID(Filter->Descriptor->ReferenceGuid, &UKE_CAM_FILTER_FRONT_GUID) ? TRUE : FALSE;
}

static NTSTATUS UkeCamPinCreate(PKSPIN Pin, PIRP Irp)
{
    PKSFILTER filter = KsPinGetParentFilter(Pin);
    PKSDEVICE device = KsFilterGetDevice(filter);
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)device->Context;
    PUKE_CAM_PIN_CTX pinCtx;

    UNREFERENCED_PARAMETER(Irp);
    if (devExt == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    pinCtx = (PUKE_CAM_PIN_CTX)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pinCtx), UKE_CAM_POOL_TAG);
    if (pinCtx == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    pinCtx->DevExt  = devExt;
    pinCtx->Pin     = Pin;
    pinCtx->IsFront = UkeCamIsFrontFilter(filter);
    ExInitializeFastMutex(&pinCtx->FrameLock);
    KeInitializeEvent(&pinCtx->StopEvent, NotificationEvent, FALSE);

    if (pinCtx->IsFront) {
        UkeIspGetFrontGeom(&pinCtx->IspGeom);
    } else {
        UkeIspGetRearGeom(&pinCtx->IspGeom);
    }
    UkeIspStateInit(&pinCtx->IspState, pinCtx->IsFront ? 1U : 0U);

    Pin->Context = pinCtx;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamPinClose(PKSPIN Pin, PIRP Irp)
{
    PUKE_CAM_PIN_CTX pinCtx = (PUKE_CAM_PIN_CTX)Pin->Context;
    UNREFERENCED_PARAMETER(Irp);

    if (pinCtx != NULL) {
        UkeCamPinStopStream(pinCtx);
        UkeCamPinFreeBuffers(pinCtx);
        Pin->Context = NULL;
        ExFreePoolWithTag(pinCtx, UKE_CAM_POOL_TAG);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamPinProcess(PKSPIN Pin)
{
    PUKE_CAM_PIN_CTX pinCtx = (PUKE_CAM_PIN_CTX)Pin->Context;
    PUKE_CAM_DEV_EXT devExt;
    PKSSTREAM_POINTER sp;
    PKSSTREAM_HEADER hdr;
    LONGLONG pts = 0LL;
    BOOLEAN copied = FALSE;

    if (pinCtx == NULL || !pinCtx->Streaming) {
        return STATUS_PENDING;
    }
    devExt = pinCtx->DevExt;
    InterlockedIncrement(&devExt->DiagProcessCalls);

    sp = KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (sp == NULL) {
        InterlockedIncrement(&devExt->DiagSpNull);
        return STATUS_PENDING;
    }

    hdr = sp->StreamHeader;
    devExt->DiagSpRemaining = (LONG)sp->OffsetOut.Remaining;
    devExt->DiagHdrExtent   = (hdr != NULL) ? (LONG)hdr->FrameExtent : 0L;

    if (hdr == NULL || sp->OffsetOut.Data == NULL || sp->OffsetOut.Remaining < pinCtx->OutFrameBytes) {
        InterlockedIncrement(&devExt->DiagSpShort);
        KsStreamPointerUnlock(sp, FALSE);
        return STATUS_PENDING;
    }

    ExAcquireFastMutex(&pinCtx->FrameLock);
    if (pinCtx->ReadySeq > pinCtx->DeliveredSeq &&
        pinCtx->Nv12Buf[pinCtx->ReadyNv12Idx] != NULL) {
        RtlCopyMemory(sp->OffsetOut.Data, pinCtx->Nv12Buf[pinCtx->ReadyNv12Idx], pinCtx->OutFrameBytes);
        pinCtx->DeliveredSeq = pinCtx->ReadySeq;
        pts = pinCtx->ReadyPts100Ns;
        copied = TRUE;
    }
    ExReleaseFastMutex(&pinCtx->FrameLock);

    if (!copied) {
        InterlockedIncrement(&devExt->DiagNotReady);
        KsStreamPointerUnlock(sp, FALSE);
        return STATUS_PENDING;
    }

    /* Set exact DataUsed and eject via KsStreamPointerUnlock(sp, TRUE) - zero ambiguity.
     * Omit TIMEVALID when no IKsReferenceClock is bound so FrameServer stamps with its QPC clock. */
    hdr->DataUsed                     = pinCtx->OutFrameBytes;
    hdr->Duration                     = UKE_CAM_FRAME_DURATION_100N;
    hdr->PresentationTime.Time        = 0LL;
    hdr->PresentationTime.Numerator   = 1;
    hdr->PresentationTime.Denominator = 1;
    hdr->OptionsFlags                 = KSSTREAM_HEADER_OPTIONSF_DURATIONVALID |
                                        KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;

    if (hdr->Size >= (sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO))) {
        PKS_FRAME_INFO fi = (PKS_FRAME_INFO)(hdr + 1);
        fi->ExtendedHeaderSize = sizeof(KS_FRAME_INFO);
        fi->PictureNumber      = ++pinCtx->PictureNumber;
        fi->DropCount          = pinCtx->DroppedFrames;
        fi->dwFrameFlags       = KS_VIDEO_FLAG_FRAME;
    }

    (void)pts;
    KsStreamPointerUnlock(sp, TRUE);
    InterlockedIncrement(&devExt->DiagDelivered);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamPinSetDeviceState(PKSPIN Pin, KSSTATE ToState, KSSTATE FromState)
{
    PUKE_CAM_PIN_CTX pinCtx = (PUKE_CAM_PIN_CTX)Pin->Context;
    if (pinCtx == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (ToState == KSSTATE_ACQUIRE && FromState == KSSTATE_STOP) {
        return UkeCamPinAllocBuffers(pinCtx);
    }
    if (ToState == KSSTATE_RUN && FromState == KSSTATE_PAUSE) {
        return UkeCamPinStartStream(pinCtx);
    }
    if (FromState == KSSTATE_RUN && ToState != KSSTATE_RUN) {
        UkeCamPinStopStream(pinCtx);
        return STATUS_SUCCESS;
    }
    if (ToState == KSSTATE_STOP) {
        UkeCamPinStopStream(pinCtx);
        UkeCamPinFreeBuffers(pinCtx);
        return STATUS_SUCCESS;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamIntersectHandler(
    PVOID Filter,
    PIRP Irp,
    PKSP_PIN PinInstance,
    PKSDATARANGE CallerDataRange,
    PKSDATARANGE DescriptorDataRange,
    ULONG BufferSize,
    PVOID Data,
    PULONG DataSize
)
{
    const KS_DATARANGE_VIDEO *descRange = (const KS_DATARANGE_VIDEO *)DescriptorDataRange;
    KS_DATAFORMAT_VIDEOINFOHEADER *outFmt;

    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(PinInstance);

    if (CallerDataRange == NULL || DescriptorDataRange == NULL || DataSize == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (DescriptorDataRange->FormatSize < sizeof(KS_DATARANGE_VIDEO)) {
        return STATUS_NO_MATCH;
    }

    /* Match MajorFormat, SubFormat, and Specifier (wildcards allowed via GUID_NULL) */
    if (!IsEqualGUID(&CallerDataRange->MajorFormat, &descRange->DataRange.MajorFormat) &&
        !IsEqualGUID(&CallerDataRange->MajorFormat, &GUID_NULL)) {
        return STATUS_NO_MATCH;
    }
    if (!IsEqualGUID(&CallerDataRange->SubFormat, &descRange->DataRange.SubFormat) &&
        !IsEqualGUID(&CallerDataRange->SubFormat, &GUID_NULL)) {
        return STATUS_NO_MATCH;
    }
    if (!IsEqualGUID(&CallerDataRange->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO) &&
        !IsEqualGUID(&CallerDataRange->Specifier, &GUID_NULL)) {
        return STATUS_NO_MATCH;
    }

    *DataSize = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);
    if (BufferSize == 0U) {
        return STATUS_BUFFER_OVERFLOW;
    }
    if (BufferSize < sizeof(KS_DATAFORMAT_VIDEOINFOHEADER)) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (Data == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    outFmt = (KS_DATAFORMAT_VIDEOINFOHEADER *)Data;
    RtlZeroMemory(outFmt, sizeof(*outFmt));
    outFmt->DataFormat            = descRange->DataRange;
    outFmt->DataFormat.FormatSize = sizeof(KS_DATAFORMAT_VIDEOINFOHEADER);
    outFmt->VideoInfoHeader       = descRange->VideoInfoHeader;
    return STATUS_SUCCESS;
}

/* =========================================================================
 * Pin & Filter Property Handlers (DroppedFrames, VideoProcAmp, CameraControl)
 * ========================================================================= */

static NTSTATUS UkeCamGetDroppedFrames(
    PIRP Irp,
    PKSPROPERTY Property,
    PVOID Data
)
{
    PKSPIN pin = KsGetPinFromIrp(Irp);
    PUKE_CAM_PIN_CTX pinCtx = (pin != NULL) ? (PUKE_CAM_PIN_CTX)pin->Context : NULL;
    PKSPROPERTY_DROPPEDFRAMES_CURRENT_S out = (PKSPROPERTY_DROPPEDFRAMES_CURRENT_S)Data;

    UNREFERENCED_PARAMETER(Property);
    if (out == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    out->PictureNumber     = (pinCtx != NULL) ? (LONGLONG)pinCtx->PictureNumber : 0LL;
    out->DropCount         = (pinCtx != NULL) ? (LONGLONG)pinCtx->DroppedFrames : 0LL;
    out->AverageFrameSize  = (pinCtx != NULL) ? pinCtx->OutFrameBytes : UKE_ISP_REAR_NV12_BYTES;
    return STATUS_SUCCESS;
}

static UKE_CAM_CTRL_STATE *UkeCamGetCtrlFromIrp(PIRP Irp)
{
    PKSFILTER filter = KsGetFilterFromIrp(Irp);
    if (filter == NULL) {
        return NULL;
    }
    {
        PKSDEVICE dev = KsFilterGetDevice(filter);
        PUKE_CAM_DEV_EXT devExt = (dev != NULL) ? (PUKE_CAM_DEV_EXT)dev->Context : NULL;
        if (devExt == NULL) {
            return NULL;
        }
        return &devExt->Ctrl[UkeCamIsFrontFilter(filter) ? 1U : 0U];
    }
}

static NTSTATUS UkeCamVideoProcAmpGet(PIRP Irp, PKSPROPERTY Property, PVOID Data)
{
    UKE_CAM_CTRL_STATE *ctrl = UkeCamGetCtrlFromIrp(Irp);
    PKSPROPERTY_VIDEOPROCAMP_S prop = (PKSPROPERTY_VIDEOPROCAMP_S)Data;
    if (ctrl == NULL || prop == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    switch (Property->Id) {
    case KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS:
        prop->Value        = ctrl->Brightness;
        prop->Flags        = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
        prop->Capabilities = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
        return STATUS_SUCCESS;
    case KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE:
        prop->Value        = ctrl->WhiteBalance;
        prop->Flags        = ctrl->WhiteBalanceFlags;
        prop->Capabilities = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO | KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
        return STATUS_SUCCESS;
    default:
        return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS UkeCamVideoProcAmpSet(PIRP Irp, PKSPROPERTY Property, PVOID Data)
{
    UKE_CAM_CTRL_STATE *ctrl = UkeCamGetCtrlFromIrp(Irp);
    PKSPROPERTY_VIDEOPROCAMP_S prop = (PKSPROPERTY_VIDEOPROCAMP_S)Data;
    if (ctrl == NULL || prop == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    switch (Property->Id) {
    case KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS:
        if (prop->Value < -50 || prop->Value > 50) return STATUS_INVALID_PARAMETER;
        ctrl->Brightness = prop->Value;
        return STATUS_SUCCESS;
    case KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE:
        if ((prop->Flags & KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO) != 0U) {
            ctrl->WhiteBalanceFlags = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO;
        } else {
            if (prop->Value < 2800 || prop->Value > 6500) return STATUS_INVALID_PARAMETER;
            ctrl->WhiteBalance      = prop->Value;
            ctrl->WhiteBalanceFlags = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
        }
        return STATUS_SUCCESS;
    default:
        return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS UkeCamCameraControlGet(PIRP Irp, PKSPROPERTY Property, PVOID Data)
{
    UKE_CAM_CTRL_STATE *ctrl = UkeCamGetCtrlFromIrp(Irp);
    PKSPROPERTY_CAMERACONTROL_S prop = (PKSPROPERTY_CAMERACONTROL_S)Data;
    if (ctrl == NULL || prop == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Property->Id == KSPROPERTY_CAMERACONTROL_EXPOSURE) {
        prop->Value        = ctrl->Exposure;
        prop->Flags        = ctrl->ExposureFlags;
        prop->Capabilities = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO | KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS UkeCamCameraControlSet(PIRP Irp, PKSPROPERTY Property, PVOID Data)
{
    UKE_CAM_CTRL_STATE *ctrl = UkeCamGetCtrlFromIrp(Irp);
    PKSPROPERTY_CAMERACONTROL_S prop = (PKSPROPERTY_CAMERACONTROL_S)Data;
    if (ctrl == NULL || prop == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Property->Id == KSPROPERTY_CAMERACONTROL_EXPOSURE) {
        if ((prop->Flags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U) {
            ctrl->ExposureFlags = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
        } else {
            if (prop->Value < -11 || prop->Value > -1) return STATUS_INVALID_PARAMETER;
            ctrl->Exposure      = prop->Value;
            ctrl->ExposureFlags = KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        }
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}

/* =========================================================================
 * Static AVStream Property Tables, Format Descriptors & Filter Factories
 * ========================================================================= */

static const KSPROPERTY_STEPPING_LONG g_BrightnessRange[] = {
    { 1U, 0U, { -50, 50 } }
};
static const LONG g_BrightnessDefault = 0;
static const KSPROPERTY_MEMBERSLIST g_BrightnessMembers[] = {
    { { KSPROPERTY_MEMBER_STEPPEDRANGES, sizeof(g_BrightnessRange), 1U, 0U }, (PVOID)g_BrightnessRange },
    { { KSPROPERTY_MEMBER_VALUES, sizeof(g_BrightnessDefault), 1U, KSPROPERTY_MEMBER_FLAG_DEFAULT }, (PVOID)&g_BrightnessDefault }
};
static const KSPROPERTY_VALUES g_BrightnessValues = {
    { STATICGUIDOF(KSPROPTYPESETID_General), VT_I4, 0U },
    2U,
    g_BrightnessMembers
};

static const KSPROPERTY_STEPPING_LONG g_WbRange[] = {
    { 100U, 0U, { 2800, 6500 } }
};
static const LONG g_WbDefault = 5000;
static const KSPROPERTY_MEMBERSLIST g_WbMembers[] = {
    { { KSPROPERTY_MEMBER_STEPPEDRANGES, sizeof(g_WbRange), 1U, 0U }, (PVOID)g_WbRange },
    { { KSPROPERTY_MEMBER_VALUES, sizeof(g_WbDefault), 1U, KSPROPERTY_MEMBER_FLAG_DEFAULT }, (PVOID)&g_WbDefault }
};
static const KSPROPERTY_VALUES g_WbValues = {
    { STATICGUIDOF(KSPROPTYPESETID_General), VT_I4, 0U },
    2U,
    g_WbMembers
};

static const KSPROPERTY_STEPPING_LONG g_ExpRange[] = {
    { 1U, 0U, { -11, -1 } }
};
static const LONG g_ExpDefault = -5;
static const KSPROPERTY_MEMBERSLIST g_ExpMembers[] = {
    { { KSPROPERTY_MEMBER_STEPPEDRANGES, sizeof(g_ExpRange), 1U, 0U }, (PVOID)g_ExpRange },
    { { KSPROPERTY_MEMBER_VALUES, sizeof(g_ExpDefault), 1U, KSPROPERTY_MEMBER_FLAG_DEFAULT }, (PVOID)&g_ExpDefault }
};
static const KSPROPERTY_VALUES g_ExpValues = {
    { STATICGUIDOF(KSPROPTYPESETID_General), VT_I4, 0U },
    2U,
    g_ExpMembers
};

DEFINE_KSPROPERTY_TABLE(g_UkeCamVideoProcAmpTable) {
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS,
        UkeCamVideoProcAmpGet,
        sizeof(KSPROPERTY_VIDEOPROCAMP_S),
        sizeof(KSPROPERTY_VIDEOPROCAMP_S),
        UkeCamVideoProcAmpSet,
        &g_BrightnessValues,
        0, NULL, NULL, 0),
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE,
        UkeCamVideoProcAmpGet,
        sizeof(KSPROPERTY_VIDEOPROCAMP_S),
        sizeof(KSPROPERTY_VIDEOPROCAMP_S),
        UkeCamVideoProcAmpSet,
        &g_WbValues,
        0, NULL, NULL, 0)
};

DEFINE_KSPROPERTY_TABLE(g_UkeCamCameraControlTable) {
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_CAMERACONTROL_EXPOSURE,
        UkeCamCameraControlGet,
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        UkeCamCameraControlSet,
        &g_ExpValues,
        0, NULL, NULL, 0)
};

DEFINE_KSPROPERTY_SET_TABLE(g_UkeCamFilterPropSets) {
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_VIDEOPROCAMP,
        SIZEOF_ARRAY(g_UkeCamVideoProcAmpTable),
        g_UkeCamVideoProcAmpTable,
        0, NULL),
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_CAMERACONTROL,
        SIZEOF_ARRAY(g_UkeCamCameraControlTable),
        g_UkeCamCameraControlTable,
        0, NULL)
};

DEFINE_KSAUTOMATION_TABLE(g_UkeCamFilterAutomation) {
    DEFINE_KSAUTOMATION_PROPERTIES(g_UkeCamFilterPropSets),
    DEFINE_KSAUTOMATION_METHODS_NULL,
    DEFINE_KSAUTOMATION_EVENTS_NULL
};

DEFINE_KSPROPERTY_TABLE(g_UkeCamDroppedFramesTable) {
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_DROPPEDFRAMES_CURRENT,
        UkeCamGetDroppedFrames,
        sizeof(KSPROPERTY_DROPPEDFRAMES_CURRENT_S),
        sizeof(KSPROPERTY_DROPPEDFRAMES_CURRENT_S),
        NULL, NULL, 0, NULL, NULL, 0)
};

DEFINE_KSPROPERTY_SET_TABLE(g_UkeCamPinPropSets) {
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_DROPPEDFRAMES,
        SIZEOF_ARRAY(g_UkeCamDroppedFramesTable),
        g_UkeCamDroppedFramesTable,
        0, NULL)
};

DEFINE_KSAUTOMATION_TABLE(g_UkeCamPinAutomation) {
    DEFINE_KSAUTOMATION_PROPERTIES(g_UkeCamPinPropSets),
    DEFINE_KSAUTOMATION_METHODS_NULL,
    DEFINE_KSAUTOMATION_EVENTS_NULL
};

/* Rear OV13B10 Format: 1024x576 @ 30 fps NV12 */
static const KS_DATARANGE_VIDEO g_UkeCamRearFormatNv12 = {
    {
        sizeof(KS_DATARANGE_VIDEO),
        0,
        UKE_ISP_REAR_NV12_BYTES,
        0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_VIDEO),
        { 0x3231564EU, 0x0000U, 0x0010U, { 0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U } },
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO)
    },
    TRUE,
    TRUE,
    KS_VIDEOSTREAM_CAPTURE,
    0,
    {
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO),
        KS_AnalogVideo_None,
        { UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        { UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        { UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        1, 1, 1, 1,
        { UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        { UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        1, 1, 1, 1,
        UKE_CAM_FRAME_DURATION_100N,
        UKE_CAM_FRAME_DURATION_100N,
        UKE_ISP_REAR_NV12_BYTES * 8U * 30U,
        UKE_ISP_REAR_NV12_BYTES * 8U * 30U
    },
    {
        { 0, 0, UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        { 0, 0, UKE_ISP_REAR_OUT_W, UKE_ISP_REAR_OUT_H },
        UKE_ISP_REAR_NV12_BYTES * 8U * 30U,
        0,
        UKE_CAM_FRAME_DURATION_100N,
        {
            sizeof(KS_BITMAPINFOHEADER),
            (LONG)UKE_ISP_REAR_OUT_W,
            (LONG)UKE_ISP_REAR_OUT_H,
            1,
            12,
            0x3231564EU, /* 'NV12' */
            UKE_ISP_REAR_NV12_BYTES,
            0, 0, 0, 0
        }
    }
};

/* Front OV08D10 Format: 1600x1200 @ 30 fps NV12 */
static const KS_DATARANGE_VIDEO g_UkeCamFrontFormatNv12 = {
    {
        sizeof(KS_DATARANGE_VIDEO),
        0,
        UKE_ISP_FRONT_NV12_BYTES,
        0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_VIDEO),
        { 0x3231564EU, 0x0000U, 0x0010U, { 0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U } },
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO)
    },
    TRUE,
    TRUE,
    KS_VIDEOSTREAM_CAPTURE,
    0,
    {
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO),
        KS_AnalogVideo_None,
        { UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        { UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        { UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        1, 1, 1, 1,
        { UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        { UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        1, 1, 1, 1,
        UKE_CAM_FRAME_DURATION_100N,
        UKE_CAM_FRAME_DURATION_100N,
        UKE_ISP_FRONT_NV12_BYTES * 8U * 30U,
        UKE_ISP_FRONT_NV12_BYTES * 8U * 30U
    },
    {
        { 0, 0, UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        { 0, 0, UKE_ISP_FRONT_OUT_W, UKE_ISP_FRONT_OUT_H },
        UKE_ISP_FRONT_NV12_BYTES * 8U * 30U,
        0,
        UKE_CAM_FRAME_DURATION_100N,
        {
            sizeof(KS_BITMAPINFOHEADER),
            (LONG)UKE_ISP_FRONT_OUT_W,
            (LONG)UKE_ISP_FRONT_OUT_H,
            1,
            12,
            0x3231564EU, /* 'NV12' */
            UKE_ISP_FRONT_NV12_BYTES,
            0, 0, 0, 0
        }
    }
};

static const PKSDATARANGE g_UkeCamRearPinRanges[] = {
    (PKSDATARANGE)&g_UkeCamRearFormatNv12
};

static const PKSDATARANGE g_UkeCamFrontPinRanges[] = {
    (PKSDATARANGE)&g_UkeCamFrontFormatNv12
};

DECLARE_SIMPLE_FRAMING_EX(
    g_UkeCamRearFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    4,
    63,
    UKE_ISP_REAR_NV12_BYTES,
    UKE_ISP_REAR_NV12_BYTES
);

DECLARE_SIMPLE_FRAMING_EX(
    g_UkeCamFrontFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    4,
    63,
    UKE_ISP_FRONT_NV12_BYTES,
    UKE_ISP_FRONT_NV12_BYTES
);

static const KSPIN_DISPATCH g_UkeCamPinDispatch = {
    UkeCamPinCreate,
    UkeCamPinClose,
    UkeCamPinProcess,
    NULL, /* Reset */
    NULL, /* SetDataFormat */
    UkeCamPinSetDeviceState,
    NULL, /* Connect */
    NULL, /* Disconnect */
    NULL, /* Clock */
    NULL  /* Allocator */
};

static const KSPIN_DESCRIPTOR_EX g_UkeCamRearPins[] = {
    {
        &g_UkeCamPinDispatch,
        &g_UkeCamPinAutomation,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_UkeCamRearPinRanges),
            g_UkeCamRearPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_BOTH,
            &PINNAME_VIDEO_CAPTURE,
            &PINNAME_VIDEO_CAPTURE,
            0
        },
        KSPIN_FLAG_ASYNCHRONOUS_PROCESSING |
        KSPIN_FLAG_INITIATE_PROCESSING_ON_EVERY_ARRIVAL |
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY |
        KSPIN_FLAG_FIXED_FORMAT,
        1, /* InstancesPossible */
        0, /* InstancesNecessary */
        &g_UkeCamRearFraming,
        UkeCamIntersectHandler
    }
};

static const KSPIN_DESCRIPTOR_EX g_UkeCamFrontPins[] = {
    {
        &g_UkeCamPinDispatch,
        &g_UkeCamPinAutomation,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_UkeCamFrontPinRanges),
            g_UkeCamFrontPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_BOTH,
            &PINNAME_VIDEO_CAPTURE,
            &PINNAME_VIDEO_CAPTURE,
            0
        },
        KSPIN_FLAG_ASYNCHRONOUS_PROCESSING |
        KSPIN_FLAG_INITIATE_PROCESSING_ON_EVERY_ARRIVAL |
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY |
        KSPIN_FLAG_FIXED_FORMAT,
        1,
        0,
        &g_UkeCamFrontFraming,
        UkeCamIntersectHandler
    }
};

static const GUID g_UkeCamCategories[] = {
    STATICGUIDOF(KSCATEGORY_VIDEO_CAMERA),
    STATICGUIDOF(KSCATEGORY_VIDEO),
    STATICGUIDOF(KSCATEGORY_CAPTURE)
};

static const KSFILTER_DESCRIPTOR g_UkeCamRearFilterDesc = {
    NULL, /* Dispatch */
    &g_UkeCamFilterAutomation,
    KSFILTER_DESCRIPTOR_VERSION,
    KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID,
    &UKE_CAM_FILTER_REAR_GUID,
    DEFINE_KSFILTER_PIN_DESCRIPTORS(g_UkeCamRearPins),
    DEFINE_KSFILTER_CATEGORIES(g_UkeCamCategories),
    0, sizeof(KSNODE_DESCRIPTOR), NULL,
    0, NULL,
    NULL
};

static const KSFILTER_DESCRIPTOR g_UkeCamFrontFilterDesc = {
    NULL,
    &g_UkeCamFilterAutomation,
    KSFILTER_DESCRIPTOR_VERSION,
    KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID,
    &UKE_CAM_FILTER_FRONT_GUID,
    DEFINE_KSFILTER_PIN_DESCRIPTORS(g_UkeCamFrontPins),
    DEFINE_KSFILTER_CATEGORIES(g_UkeCamCategories),
    0, sizeof(KSNODE_DESCRIPTOR), NULL,
    0, NULL,
    NULL
};

static const KSFILTER_DESCRIPTOR *const g_UkeCamFilterDescriptors[] = {
    &g_UkeCamRearFilterDesc,
    &g_UkeCamFrontFilterDesc
};

/* =========================================================================
 * KSDEVICE_DISPATCH (PnP Add / Start / Stop / Remove / Power)
 * ========================================================================= */

static NTSTATUS UkeCamDeviceAdd(PKSDEVICE Device)
{
    PUKE_CAM_DEV_EXT devExt;
    ULONG i;

    devExt = (PUKE_CAM_DEV_EXT)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*devExt), UKE_CAM_POOL_TAG);
    if (devExt == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    devExt->Device = Device;
    KeInitializeEvent(&devExt->HwLock, SynchronizationEvent, TRUE);
    for (i = 0U; i < 2U; ++i) {
        devExt->Ctrl[i].Brightness        = 0;
        devExt->Ctrl[i].WhiteBalance      = 5000;
        devExt->Ctrl[i].WhiteBalanceFlags = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO;
        devExt->Ctrl[i].Exposure          = -5;
        devExt->Ctrl[i].ExposureFlags     = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
    }

    Device->Context = devExt;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamDeviceStart(
    PKSDEVICE Device,
    PIRP Irp,
    PCM_RESOURCE_LIST TranslatedResourceList,
    PCM_RESOURCE_LIST UntranslatedResourceList
)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UKE_CAM_HW_MMIO mmio;
    UKE_CAM_HW_OPS ops;
    PHYSICAL_ADDRESS cciPhys = { 0 };
    ULONG cciLen = 0U;

    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(UntranslatedResourceList);
    if (devExt == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    /* Extract CCI0 MMIO from ACPI _CRS if present */
    if (TranslatedResourceList != NULL) {
        ULONG listIdx;
        for (listIdx = 0U; listIdx < TranslatedResourceList->Count; ++listIdx) {
            PCM_PARTIAL_RESOURCE_LIST partial = &TranslatedResourceList->List[listIdx].PartialResourceList;
            ULONG descIdx;
            for (descIdx = 0U; descIdx < partial->Count; ++descIdx) {
                PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[descIdx];
                if (desc->Type == CmResourceTypeMemory && cciLen == 0U && desc->u.Memory.Length >= 0x1000U) {
                    cciPhys = desc->u.Memory.Start;
                    cciLen  = desc->u.Memory.Length;
                }
            }
        }
    }
    if (cciLen == 0U) {
        cciPhys.QuadPart = (LONGLONG)UKE_CAM_CCI0_BASE;
        cciLen           = UKE_CAM_CCI0_SIZE;
    }

    devExt->CciBase             = MmMapIoSpaceEx(cciPhys, cciLen, PAGE_NOCACHE | PAGE_READWRITE);
    devExt->CciLength           = (devExt->CciBase != NULL) ? cciLen : 0U;
    devExt->CmdDbBase           = UkeCamMapFixed(UKE_CAM_CMDDB_BASE,           UKE_CAM_CMDDB_SIZE);
    devExt->RscBase             = UkeCamMapFixed(UKE_CAM_APPS_RSC_BASE,        UKE_CAM_APPS_RSC_SIZE);
    devExt->GccCamPageBase      = UkeCamMapFixed(UKE_CAM_GCC_CAM_PAGE_BASE,    UKE_CAM_GCC_CAM_PAGE_SIZE);
    devExt->CamCcBase           = UkeCamMapFixed(UKE_CAM_CAMCC_BASE,           UKE_CAM_CAMCC_SIZE);
    devExt->TlmmBase            = UkeCamMapFixed(UKE_CAM_TLMM_BASE,            UKE_CAM_TLMM_SIZE);
    devExt->GccQup1S0PageBase   = UkeCamMapFixed(UKE_CAM_GCC_QUP1_S0_PAGE_BASE,UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);
    devExt->GccQup1WrapPageBase = UkeCamMapFixed(UKE_CAM_GCC_QUP1_WR_PAGE_BASE,UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);
    devExt->GccVotePageBase     = UkeCamMapFixed(UKE_CAM_GCC_VOTE_PAGE_BASE,   UKE_CAM_GCC_VOTE_PAGE_SIZE);
    devExt->Qup1Se0Base         = UkeCamMapFixed(UKE_CAM_QUP1_SE0_BASE,        UKE_CAM_QUP1_SE0_SIZE);
    devExt->SmmuBase            = UkeCamMapFixed(UKE_CAM_APPS_SMMU_BASE,       UKE_CAM_APPS_SMMU_SIZE);
    devExt->Csiphy1Base         = UkeCamMapFixed(UKE_CAM_CSIPHY1_BASE,         UKE_CAM_CSIPHY1_SIZE);
    devExt->Csiphy4Base         = UkeCamMapFixed(UKE_CAM_CSIPHY4_BASE,         UKE_CAM_CSIPHY4_SIZE);
    devExt->IfeLite0Base        = UkeCamMapFixed(UKE_CAM_IFE_LITE0_BASE,       UKE_CAM_IFE_LITE0_SIZE);
    devExt->CpasTopBase         = UkeCamMapFixed(UKE_CAM_CPAS_TOP_BASE,        UKE_CAM_CPAS_TOP_SIZE);
    devExt->CamCestaBase        = UkeCamMapFixed(UKE_CAM_CESTA_BASE,           UKE_CAM_CESTA_SIZE);

    RtlZeroMemory(&mmio, sizeof(mmio));
    RtlZeroMemory(&ops, sizeof(ops));
    ops.DelayUs      = UkeCamHwDelayUsCb;
    ops.GetTimeUs    = UkeCamHwGetTimeUsCb;
    ops.AllocDmaPage = UkeCamHwAllocDmaCb;
    ops.FreeDmaPage  = UkeCamHwFreeDmaCb;
    ops.UserCtx      = devExt;

    mmio.CmdDbBase           = (const volatile uke_u8 *)devExt->CmdDbBase;
    mmio.CmdDbSize           = (devExt->CmdDbBase != NULL)           ? UKE_CAM_CMDDB_SIZE            : 0U;
    mmio.RscBase             = (volatile uke_u8 *)devExt->RscBase;
    mmio.RscSize             = (devExt->RscBase != NULL)             ? UKE_CAM_APPS_RSC_SIZE         : 0U;
    mmio.GccCamPageBase      = (volatile uke_u8 *)devExt->GccCamPageBase;
    mmio.GccCamPageSize      = (devExt->GccCamPageBase != NULL)      ? UKE_CAM_GCC_CAM_PAGE_SIZE     : 0U;
    mmio.CamCcBase           = (volatile uke_u8 *)devExt->CamCcBase;
    mmio.CamCcSize           = (devExt->CamCcBase != NULL)           ? UKE_CAM_CAMCC_SIZE            : 0U;
    mmio.TlmmBase            = (volatile uke_u8 *)devExt->TlmmBase;
    mmio.TlmmSize            = (devExt->TlmmBase != NULL)            ? UKE_CAM_TLMM_SIZE             : 0U;
    mmio.CciBase             = (volatile uke_u8 *)devExt->CciBase;
    mmio.CciSize             = devExt->CciLength;
    mmio.GccQup1S0PageBase   = (volatile uke_u8 *)devExt->GccQup1S0PageBase;
    mmio.GccQup1S0PageSize   = (devExt->GccQup1S0PageBase != NULL)   ? UKE_CAM_GCC_QUP1_S0_PAGE_SIZE : 0U;
    mmio.GccQup1WrapPageBase = (volatile uke_u8 *)devExt->GccQup1WrapPageBase;
    mmio.GccQup1WrapPageSize = (devExt->GccQup1WrapPageBase != NULL) ? UKE_CAM_GCC_QUP1_WR_PAGE_SIZE : 0U;
    mmio.GccVotePageBase     = (volatile uke_u8 *)devExt->GccVotePageBase;
    mmio.GccVotePageSize     = (devExt->GccVotePageBase != NULL)     ? UKE_CAM_GCC_VOTE_PAGE_SIZE    : 0U;
    mmio.Qup1Se0Base         = (volatile uke_u8 *)devExt->Qup1Se0Base;
    mmio.Qup1Se0Size         = (devExt->Qup1Se0Base != NULL)         ? UKE_CAM_QUP1_SE0_SIZE         : 0U;
    mmio.SmmuBase            = (volatile uke_u8 *)devExt->SmmuBase;
    mmio.SmmuSize            = (devExt->SmmuBase != NULL)            ? UKE_CAM_APPS_SMMU_SIZE        : 0U;
    mmio.Csiphy1Base         = (volatile uke_u8 *)devExt->Csiphy1Base;
    mmio.Csiphy1Size         = (devExt->Csiphy1Base != NULL)         ? UKE_CAM_CSIPHY1_SIZE          : 0U;
    mmio.Csiphy4Base         = (volatile uke_u8 *)devExt->Csiphy4Base;
    mmio.Csiphy4Size         = (devExt->Csiphy4Base != NULL)         ? UKE_CAM_CSIPHY4_SIZE          : 0U;
    mmio.IfeLite0Base        = (volatile uke_u8 *)devExt->IfeLite0Base;
    mmio.IfeLite0Size        = (devExt->IfeLite0Base != NULL)        ? UKE_CAM_IFE_LITE0_SIZE        : 0U;
    mmio.CpasTopBase         = (volatile uke_u8 *)devExt->CpasTopBase;
    mmio.CpasTopSize         = (devExt->CpasTopBase != NULL)         ? UKE_CAM_CPAS_TOP_SIZE         : 0U;
    mmio.CamCestaBase        = (volatile uke_u8 *)devExt->CamCestaBase;
    mmio.CamCestaSize        = (devExt->CamCestaBase != NULL)        ? UKE_CAM_CESTA_SIZE            : 0U;

    UkeCamHwInit(&devExt->HwCtx, &mmio, &ops);

    if (devExt->CciBase != NULL && devExt->CmdDbBase != NULL && devExt->RscBase != NULL &&
        devExt->GccCamPageBase != NULL && devExt->CamCcBase != NULL && devExt->TlmmBase != NULL &&
        devExt->SmmuBase != NULL && devExt->Csiphy1Base != NULL && devExt->IfeLite0Base != NULL) {
        if (UkeCamHwResolveCmdDb(&devExt->HwCtx) == UKE_CAM_HW_OK) {
            devExt->RearReady = TRUE;
        }
    }
    if (devExt->CmdDbBase != NULL && devExt->RscBase != NULL && devExt->GccCamPageBase != NULL &&
        devExt->CamCcBase != NULL && devExt->TlmmBase != NULL && devExt->GccQup1S0PageBase != NULL &&
        devExt->GccQup1WrapPageBase != NULL && devExt->GccVotePageBase != NULL &&
        devExt->Qup1Se0Base != NULL && devExt->SmmuBase != NULL &&
        devExt->Csiphy4Base != NULL && devExt->IfeLite0Base != NULL) {
        if (UkeCamHwResolveFrontCmdDb(&devExt->HwCtx) == UKE_CAM_HW_OK) {
            devExt->FrontReady = TRUE;
        }
    }

    return STATUS_SUCCESS;
}

static VOID UkeCamDeviceStop(PKSDEVICE Device, PIRP Irp)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UNREFERENCED_PARAMETER(Irp);
    if (devExt != NULL) {
        if (devExt->ActivePin != NULL) {
            UkeCamPinStopStream(devExt->ActivePin);
        }
        UkeCamUnmapAllMmio(devExt);
    }
}

static VOID UkeCamDeviceRemove(PKSDEVICE Device, PIRP Irp)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UNREFERENCED_PARAMETER(Irp);
    if (devExt != NULL) {
        if (devExt->ActivePin != NULL) {
            UkeCamPinStopStream(devExt->ActivePin);
        }
        UkeCamUnmapAllMmio(devExt);
        Device->Context = NULL;
        ExFreePoolWithTag(devExt, UKE_CAM_POOL_TAG);
    }
}

static VOID UkeCamDeviceSetPower(
    PKSDEVICE Device,
    PIRP Irp,
    DEVICE_POWER_STATE To,
    DEVICE_POWER_STATE From
)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(From);
    if (devExt != NULL && To != PowerDeviceD0 && devExt->ActivePin != NULL) {
        UkeCamPinStopStream(devExt->ActivePin);
    }
}

static const KSDEVICE_DISPATCH g_UkeCamDeviceDispatch = {
    UkeCamDeviceAdd,
    UkeCamDeviceStart,
    NULL, /* PostStart */
    NULL, /* QueryStop */
    NULL, /* CancelStop */
    UkeCamDeviceStop,
    NULL, /* QueryRemove */
    NULL, /* CancelRemove */
    UkeCamDeviceRemove,
    NULL, /* QueryCapabilities */
    NULL, /* SurpriseRemoval */
    NULL, /* QueryPower */
    UkeCamDeviceSetPower,
    NULL  /* QueryInterface */
};

static const KSDEVICE_DESCRIPTOR g_UkeCamDeviceDescriptor = {
    &g_UkeCamDeviceDispatch,
    SIZEOF_ARRAY(g_UkeCamFilterDescriptors),
    g_UkeCamFilterDescriptors,
    KSDEVICE_DESCRIPTOR_VERSION
};

NTSTATUS DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
)
{
    UNREFERENCED_PARAMETER(UKE_SUBTYPE_NV12);
    return KsInitializeDriver(DriverObject, RegistryPath, &g_UkeCamDeviceDescriptor);
}
