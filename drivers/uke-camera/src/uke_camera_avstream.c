/* SPDX-License-Identifier: MIT */
/*
 * uke_camera_avstream.c - Pure Kernel AVStream (ks.sys) Dual-Camera Driver
 * for Xiaomi Pad 7 (SM7675 / uke) Windows 11 ARM64.
 *
 * Exposes TWO native Windows Camera interfaces (KSCATEGORY_VIDEO_CAMERA /
 * KSCATEGORY_CAPTURE / KSCATEGORY_VIDEO) from a single ACPI\UKEC0001 PDO
 * using the camera PDO's firmware resources:
 *   - Filter 0: Rear Camera  OV13B10 (1024x576  @ 30 fps NV12, 4-lane CSIPHY1)
 *   - Filter 1: Front Camera OV08D10 (1600x1200 @ 30 fps NV12, 2-lane CSIPHY4)
 *
 * Shared hardware (IFE-Lite0 / CSID-Lite0 / CAMCC / CAM_CESTA) is serialized
 * by a device-level mutex for stream and device power transitions.
 */

#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntifs.h>
#include <windef.h>
#include <ks.h>
#include <ksmedia.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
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
    KSPIN_LOCK ExposureLock;
    LONG  Exposure;         /* log2(seconds), retained across auto/manual changes */
    ULONG ExposureFlags;    /* KSPROPERTY_CAMERACONTROL_FLAGS_AUTO / MANUAL */
    LONG  Focus;            /* [0..1023] CN3927V DAC code (Rear only) */
    ULONG FocusFlags;       /* KSPROPERTY_CAMERACONTROL_FLAGS_AUTO / MANUAL */
} UKE_CAM_CTRL_STATE;

typedef struct _UKE_CAM_PIN_CTX UKE_CAM_PIN_CTX, *PUKE_CAM_PIN_CTX;

typedef struct _UKE_CAM_DEV_EXT {
    PKSDEVICE            Device;
    KMUTEX               StreamLock;
    BOOLEAN              DeviceD0;
    UKE_CAM_HW_CTX       HwCtx;
    PDMA_ADAPTER         DmaAdapter;
    NTSTATUS             DmaStatus;
    NTSTATUS             DmaMappingStatus;
    ULONG                DmaMappingBytes;
    ULONG                DmaMappingSid[2];
    BOOLEAN              DmaQuarantined;
    HANDLE               FrontSpb;
    NTSTATUS             FrontSpbStatus;
    ULONG                FrontSpbResourceCount;
    HANDLE               Gpio[UKE_CAM_GPIO_OUTPUT_COUNT];
    NTSTATUS             GpioStatus[2];
    NTSTATUS             GpioPropertyStatus;
    ULONG                GpioResourceCount;
    ULONG                GpioResourceMask;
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
    PVOID                Csiphy1Base;
    PVOID                Csiphy4Base;
    PVOID                IfeLite0Base;
    PVOID                CpasTopBase;
    PVOID                CamCestaBase;
    PVOID                SmmuBase;
    PVOID                Qup1Se0Base;
    PVOID                GccQup1S0PageBase;
    PVOID                GccQup1WrapPageBase;
    PVOID                GccVotePageBase;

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
    volatile LONG        DiagSmmuFallback;
    volatile LONG        DiagActiveMode;
    volatile LONG        DiagActiveW;
    volatile LONG        DiagActiveH;
    volatile LONG        DiagAfEepromOk;
    volatile LONG        DiagAfEepromRaw;
    volatile LONG        DiagAfMacro;
    volatile LONG        DiagAfInf;
    volatile LONG        DiagAfActive;
    volatile LONG        DiagAfCode;
    volatile LONG        DiagAfSharpness;
} UKE_CAM_DEV_EXT, *PUKE_CAM_DEV_EXT;

struct _UKE_CAM_PIN_CTX {
    PUKE_CAM_DEV_EXT       DevExt;
    PKSPIN                 Pin;
    BOOLEAN                IsFront;
    BOOLEAN                DmaAllocated;
    BOOLEAN                UsedContigDma;
    BOOLEAN                Streaming;
    uke_u32                SensorMode;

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
    UKE_AF_STATE           AfState;
    UKE_CAM_STREAM_SESSION Session;

    volatile LONG          StopFlag;
    HANDLE                 WorkerHandle;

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

static NTSTATUS UkeCamAcquireDma(PUKE_CAM_DEV_EXT devExt)
{
    PDEVICE_OBJECT pdo = devExt->Device->PhysicalDeviceObject;
    DMA_IOMMU_INTERFACE_EX iommu = { 0 };
    INPUT_MAPPING_ELEMENT mappings[2] = { 0 };
    DEVICE_DESCRIPTION desc = { 0 };
    ULONG mapBytes = 0U, mapRegisters = 0U;
    NTSTATUS status = IoGetIommuInterfaceEx(DMA_IOMMU_INTERFACE_EX_VERSION_2, 0, &iommu);

    if (!NT_SUCCESS(status)) {
        devExt->DmaMappingStatus = status;
        return status;
    }
    if (iommu.V2.QueryInputMappings == NULL) {
        devExt->DmaMappingStatus = STATUS_NOT_SUPPORTED;
        return STATUS_NOT_SUPPORTED;
    }
    status = iommu.V2.QueryInputMappings(pdo, mappings, sizeof(mappings), &mapBytes);
    devExt->DmaMappingStatus = status;
    devExt->DmaMappingBytes = mapBytes;
    if (NT_SUCCESS(status) && mapBytes == sizeof(mappings)) {
        devExt->DmaMappingSid[0] = mappings[0].InputMappingId;
        devExt->DmaMappingSid[1] = mappings[1].InputMappingId;
    }
    if (!NT_SUCCESS(status) || mapBytes != sizeof(mappings) ||
        !((mappings[0].InputMappingId == UKE_CAM_IFE_SMMU_SID &&
           mappings[1].InputMappingId == (UKE_CAM_IFE_SMMU_SID | UKE_CAM_IFE_SMMU_SID_MASK)) ||
          (mappings[1].InputMappingId == UKE_CAM_IFE_SMMU_SID &&
           mappings[0].InputMappingId == (UKE_CAM_IFE_SMMU_SID | UKE_CAM_IFE_SMMU_SID_MASK)))) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    desc.Version = DEVICE_DESCRIPTION_VERSION3;
    desc.Master = TRUE;
    desc.InterfaceType = Internal;
    desc.DmaAddressWidth = 32U;
    desc.MaximumLength = UKE_ISP_FRONT_DMA_BYTES;
    devExt->DmaAdapter = IoGetDmaAdapter(pdo, &desc, &mapRegisters);
    return devExt->DmaAdapter != NULL ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

static VOID UkeCamReleaseDma(PUKE_CAM_DEV_EXT devExt)
{
    if (devExt->DmaAdapter != NULL && !devExt->DmaQuarantined) {
        devExt->DmaAdapter->DmaOperations->PutDmaAdapter(devExt->DmaAdapter);
        devExt->DmaAdapter = NULL;
    }
}

static NTSTATUS UkeCamOpenResource(PUNICODE_STRING path, ACCESS_MASK access, HANDLE *handle)
{
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;

    InitializeObjectAttributes(&attributes, path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwCreateFile(handle, access | SYNCHRONIZE, &attributes, &io, NULL,
                        FILE_ATTRIBUTE_NORMAL, 0, FILE_OPEN,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
}

static NTSTATUS UkeCamOpenConnection(LARGE_INTEGER connection, ACCESS_MASK access, HANDLE *handle)
{
    WCHAR buffer[RESOURCE_HUB_PATH_SIZE / sizeof(WCHAR)];
    UNICODE_STRING path;
    NTSTATUS status;

    RtlInitEmptyUnicodeString(&path, buffer, sizeof(buffer));
    status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, connection.LowPart, (ULONG)connection.HighPart);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return UkeCamOpenResource(&path, access, handle);
}

static NTSTATUS UkeCamGetGpioOutput(HANDLE hub, LARGE_INTEGER connection, UKE_CAM_GPIO_OUTPUT *output)
{
    RH_QUERY_CONNECTION_PROPERTIES_INPUT_BUFFER input = { 0 };
    union {
        RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER Header;
        UCHAR Bytes[128];
    } reply = { 0 };
    IO_STATUS_BLOCK io = { 0 };
    const ULONG headerBytes = FIELD_OFFSET(RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER, ConnectionProperties);
    NTSTATUS status;

    input.Version = RH_QUERY_CONNECTION_PROPERTIES_INPUT_VERSION;
    input.QueryType = ConnectionIdType;
    input.u.ConnectionId = connection;
    status = ZwDeviceIoControlFile(hub, NULL, NULL, NULL, &io,
                                  IOCTL_RH_QUERY_CONNECTION_PROPERTIES, &input, sizeof(input),
                                  &reply, sizeof(reply));
    if (!NT_SUCCESS(status)) return status;
    if (io.Information < headerBytes || io.Information > sizeof(reply) ||
        reply.Header.Version != RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_VERSION ||
        reply.Header.PropertiesLength > io.Information - headerBytes) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    *output = UkeCamDecodeGpioOutput(reply.Bytes + headerBytes, reply.Header.PropertiesLength);
    return *output != UKE_CAM_GPIO_OUTPUT_COUNT ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS UkeCamSetGpioLevel(HANDLE gpio, uke_u8 level)
{
    IO_STATUS_BLOCK io = { 0 };
    return ZwDeviceIoControlFile(gpio, NULL, NULL, NULL, &io,
                                 IOCTL_GPIO_WRITE_PINS, &level, sizeof(level), NULL, 0U);
}

static NTSTATUS UkeCamOpenGpioLow(LARGE_INTEGER connection, HANDLE *gpio)
{
    NTSTATUS status = UkeCamOpenConnection(connection, GENERIC_WRITE, gpio);
    if (NT_SUCCESS(status)) {
        status = UkeCamSetGpioLevel(*gpio, 0U);
        if (!NT_SUCCESS(status)) {
            ZwClose(*gpio);
            *gpio = NULL;
        }
    }
    return status;
}

static NTSTATUS UkeCamResolveGpioConnections(const LARGE_INTEGER *connections, ULONG count,
                                             LARGE_INTEGER *ids, ULONG *mask)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(RESOURCE_HUB_DEVICE_NAME);
    HANDLE hub = NULL;
    NTSTATUS status;

    *mask = 0U;
    if (count == 0U || count > UKE_CAM_GPIO_OUTPUT_COUNT) return STATUS_DEVICE_CONFIGURATION_ERROR;
    status = UkeCamOpenResource(&path, GENERIC_READ | GENERIC_WRITE, &hub);
    if (!NT_SUCCESS(status)) return status;
    for (ULONG i = 0U; i < count; ++i) {
        UKE_CAM_GPIO_OUTPUT output;
        status = UkeCamGetGpioOutput(hub, connections[i], &output);
        if (!NT_SUCCESS(status)) break;
        if ((*mask & (1U << output)) != 0U) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            break;
        }
        ids[output] = connections[i];
        *mask |= 1U << output;
    }
    ZwClose(hub);
    return status;
}

static VOID UkeCamSetUpGpio(PUKE_CAM_DEV_EXT devExt, const LARGE_INTEGER *ids)
{
    for (ULONG sensor = 0U; sensor < 2U; ++sensor) {
        ULONG reset = sensor == 0U ? UKE_CAM_GPIO_WIDE_RESET : UKE_CAM_GPIO_FRONT_RESET;
        ULONG avdd = sensor == 0U ? UKE_CAM_GPIO_WIDE_AVDD : UKE_CAM_GPIO_FRONT_AVDD;
        ULONG required = (1U << reset) | (1U << avdd);
        NTSTATUS pair = devExt->GpioPropertyStatus;
        if (NT_SUCCESS(pair)) {
            pair = (devExt->GpioResourceMask & required) == required
                ? UkeCamOpenGpioLow(ids[reset], &devExt->Gpio[reset])
                : STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        if (NT_SUCCESS(pair)) {
            pair = UkeCamOpenGpioLow(ids[avdd], &devExt->Gpio[avdd]);
            if (!NT_SUCCESS(pair)) {
                ZwClose(devExt->Gpio[reset]);
                devExt->Gpio[reset] = NULL;
            }
        }
        devExt->GpioStatus[sensor] = pair;
    }
}

static uke_u32 UkeCamGpioWrite(void *context, UKE_CAM_GPIO_OUTPUT output, uke_u8 level)
{
    PUKE_CAM_DEV_EXT devExt = context;

    if ((ULONG)output >= UKE_CAM_GPIO_OUTPUT_COUNT || devExt->Gpio[output] == NULL) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }
    return NT_SUCCESS(UkeCamSetGpioLevel(devExt->Gpio[output], level))
        ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_NOT_MAPPED;
}

static uke_u32 UkeCamFrontSpbWrite(void *context, uke_u8 reg, uke_u8 value)
{
    PUKE_CAM_DEV_EXT devExt = context;
    UCHAR bytes[] = {reg, value};
    IO_STATUS_BLOCK io = { 0 };
    NTSTATUS status = ZwWriteFile(devExt->FrontSpb, NULL, NULL, NULL, &io,
                                  bytes, sizeof(bytes), NULL, NULL);
    return NT_SUCCESS(status) && io.Information == sizeof(bytes)
        ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_SENSOR_WR;
}

static uke_u32 UkeCamFrontSpbRead(void *context, uke_u8 reg, uke_u8 *out, uke_u32 bytes)
{
    PUKE_CAM_DEV_EXT devExt = context;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    IO_STATUS_BLOCK io = { 0 };
    NTSTATUS status;

    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &reg, sizeof(reg));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, out, bytes);
    status = ZwDeviceIoControlFile(devExt->FrontSpb, NULL, NULL, NULL, &io,
                                  IOCTL_SPB_EXECUTE_SEQUENCE, &seq, sizeof(seq), NULL, 0);
    return NT_SUCCESS(status) && io.Information == sizeof(reg) + bytes
        ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_GENI_BUS_ERROR;
}

static PVOID UkeCamMapFixed(ULONGLONG physAddr, ULONG size)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)physAddr;
    return MmMapIoSpaceEx(pa, size, PAGE_NOCACHE | PAGE_READWRITE);
}

static VOID UkeCamUnmapAllMmio(PUKE_CAM_DEV_EXT devExt)
{
    if (devExt->Qup1Se0Base != NULL)         { MmUnmapIoSpace(devExt->Qup1Se0Base,         UKE_CAM_QUP1_SE0_SIZE);         devExt->Qup1Se0Base         = NULL; }
    if (devExt->GccVotePageBase != NULL)     { MmUnmapIoSpace(devExt->GccVotePageBase,     UKE_CAM_GCC_VOTE_PAGE_SIZE);    devExt->GccVotePageBase     = NULL; }
    if (devExt->GccQup1WrapPageBase != NULL) { MmUnmapIoSpace(devExt->GccQup1WrapPageBase, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE); devExt->GccQup1WrapPageBase = NULL; }
    if (devExt->GccQup1S0PageBase != NULL)   { MmUnmapIoSpace(devExt->GccQup1S0PageBase,   UKE_CAM_GCC_QUP1_S0_PAGE_SIZE); devExt->GccQup1S0PageBase   = NULL; }
    if (devExt->SmmuBase != NULL)            { MmUnmapIoSpace(devExt->SmmuBase,            UKE_CAM_APPS_SMMU_SIZE);        devExt->SmmuBase            = NULL; }
    if (devExt->CamCestaBase != NULL)        { MmUnmapIoSpace(devExt->CamCestaBase,        UKE_CAM_CESTA_SIZE);            devExt->CamCestaBase        = NULL; }
    if (devExt->CpasTopBase != NULL)         { MmUnmapIoSpace(devExt->CpasTopBase,         UKE_CAM_CPAS_TOP_SIZE);        devExt->CpasTopBase         = NULL; }
    if (devExt->IfeLite0Base != NULL)        { MmUnmapIoSpace(devExt->IfeLite0Base,        UKE_CAM_IFE_LITE0_SIZE);       devExt->IfeLite0Base        = NULL; }
    if (devExt->Csiphy4Base != NULL)         { MmUnmapIoSpace(devExt->Csiphy4Base,         UKE_CAM_CSIPHY4_SIZE);         devExt->Csiphy4Base         = NULL; }
    if (devExt->Csiphy1Base != NULL)         { MmUnmapIoSpace(devExt->Csiphy1Base,         UKE_CAM_CSIPHY1_SIZE);         devExt->Csiphy1Base         = NULL; }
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
            { L"DmaStatus",      devExt->DmaStatus },
            { L"DmaMappingStatus", devExt->DmaMappingStatus },
            { L"DmaMappingBytes",  (LONG)devExt->DmaMappingBytes },
            { L"DmaMappingSid0",   (LONG)devExt->DmaMappingSid[0] },
            { L"DmaMappingSid1",   (LONG)devExt->DmaMappingSid[1] },
            { L"FrontSpbStatus",   devExt->FrontSpbStatus },
            { L"FrontSpbResources", (LONG)devExt->FrontSpbResourceCount },
            { L"GpioResources",   (LONG)devExt->GpioResourceCount },
            { L"GpioResourceMask", (LONG)devExt->GpioResourceMask },
            { L"GpioPropertyStatus", devExt->GpioPropertyStatus },
            { L"RearGpioStatus",  devExt->GpioStatus[0] },
            { L"FrontGpioStatus", devExt->GpioStatus[1] },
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
            { L"SmmuFallback",  devExt->DiagSmmuFallback },
            { L"ActiveMode",    devExt->DiagActiveMode },
            { L"ActiveWidth",   devExt->DiagActiveW },
            { L"ActiveHeight",  devExt->DiagActiveH },
            { L"AfEepromOk",    devExt->DiagAfEepromOk },
            { L"AfEepromRaw",   devExt->DiagAfEepromRaw },
            { L"AfMacroDac",    devExt->DiagAfMacro },
            { L"AfInfDac",      devExt->DiagAfInf },
            { L"AfActive",      devExt->DiagAfActive },
            { L"AfCurrentCode", devExt->DiagAfCode },
            { L"AfSharpness",   devExt->DiagAfSharpness },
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

static int UkeCamAllocContigDma32(uke_u32 bytes, volatile uke_u8 **outVa, uke_u64 *outPa)
{
    PHYSICAL_ADDRESS low = { 0 };
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary = { 0 };
    PHYSICAL_ADDRESS pa;
    PVOID va;

    if (outVa == NULL || outPa == NULL || bytes == 0U) {
        return 0;
    }
    *outVa = NULL;
    *outPa = 0ULL;
    high.QuadPart = 0xFFFFFFFFLL;
    va = MmAllocateContiguousMemorySpecifyCache((SIZE_T)bytes, low, high, boundary, MmNonCached);
    if (va == NULL) {
        return 0;
    }
    pa = MmGetPhysicalAddress(va);
    if ((uke_u64)pa.QuadPart == 0ULL || (uke_u64)pa.QuadPart > 0xFFFFFFFFULL) {
        MmFreeContiguousMemorySpecifyCache(va, (SIZE_T)bytes, MmNonCached);
        return 0;
    }
    RtlZeroMemory(va, (SIZE_T)bytes);
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
    *outVa = (volatile uke_u8 *)va;
    *outPa = (uke_u64)pa.QuadPart;
    return 1;
}

static int UkeCamHwAllocDmaCb(void *UserCtx, uke_u32 Bytes, volatile uke_u8 **OutVa, uke_u64 *OutPa)
{
    UNREFERENCED_PARAMETER(UserCtx);
    return UkeCamAllocContigDma32(Bytes, OutVa, OutPa);
}

static void UkeCamHwFreeDmaCb(void *UserCtx, volatile uke_u8 *Va, uke_u32 Bytes)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Va != NULL && Bytes > 0U) {
        MmFreeContiguousMemorySpecifyCache((PVOID)(ULONG_PTR)Va, (SIZE_T)Bytes, MmNonCached);
    }
}

static VOID UkeCamPinFreeBuffers(PUKE_CAM_PIN_CTX pinCtx)
{
    PDMA_ADAPTER adapter = pinCtx->DevExt->DmaAdapter;
    uke_u8 *nv12[2];
    volatile uke_u8 *bufVa[2];
    uke_u64 bufPa[2];
    uke_u8 *rowScratch;
    ULONG dmaBytes;
    BOOLEAN usedContig;
    BOOLEAN unquiesced;

    ExAcquireFastMutex(&pinCtx->FrameLock);
    nv12[0] = pinCtx->Nv12Buf[0];
    nv12[1] = pinCtx->Nv12Buf[1];
    pinCtx->Nv12Buf[0] = NULL;
    pinCtx->Nv12Buf[1] = NULL;
    bufVa[0] = pinCtx->BufVa[0];
    bufVa[1] = pinCtx->BufVa[1];
    bufPa[0] = pinCtx->BufPa[0];
    bufPa[1] = pinCtx->BufPa[1];
    pinCtx->BufVa[0] = NULL;
    pinCtx->BufVa[1] = NULL;
    pinCtx->BufPa[0] = 0ULL;
    pinCtx->BufPa[1] = 0ULL;
    rowScratch = pinCtx->RowScratch;
    pinCtx->RowScratch = NULL;
    pinCtx->RowScratchBytes = 0U;
    dmaBytes = pinCtx->DmaBytes;
    usedContig = pinCtx->UsedContigDma;
    unquiesced = (pinCtx->Session.DmaUnquiesced != 0U) ? TRUE : FALSE;
    pinCtx->DmaAllocated = FALSE;
    pinCtx->UsedContigDma = FALSE;
    ExReleaseFastMutex(&pinCtx->FrameLock);

    /* FreeCommonBuffer / MmFreeContiguousMemorySpecifyCache must run at PASSIVE_LEVEL
     * after releasing FrameLock (FAST_MUTEX raises IRQL to APC_LEVEL). */
    if (nv12[1] != NULL) {
        ExFreePoolWithTag(nv12[1], UKE_CAM_POOL_TAG);
    }
    if (nv12[0] != NULL) {
        ExFreePoolWithTag(nv12[0], UKE_CAM_POOL_TAG);
    }
    for (ULONG i = 0U; i < 2U; ++i) {
        if (bufVa[i] != NULL && !unquiesced) {
            if (usedContig) {
                MmFreeContiguousMemorySpecifyCache((PVOID)(ULONG_PTR)bufVa[i],
                                                   (SIZE_T)dmaBytes, MmNonCached);
            } else if (adapter != NULL) {
                PHYSICAL_ADDRESS logical;
                logical.QuadPart = (LONGLONG)bufPa[i];
                adapter->DmaOperations->FreeCommonBuffer(adapter, dmaBytes, logical,
                    (PVOID)bufVa[i], FALSE);
            }
        }
    }
    if (rowScratch != NULL) {
        ExFreePoolWithTag(rowScratch, UKE_CAM_POOL_TAG);
    }
}

static NTSTATUS UkeCamPinAllocBuffers(PUKE_CAM_PIN_CTX pinCtx)
{
    PDMA_ADAPTER adapter = pinCtx->DevExt->DmaAdapter;
    const BOOLEAN useContig = (adapter == NULL && pinCtx->DevExt->SmmuBase != NULL) ? TRUE : FALSE;

    if ((adapter == NULL && !useContig) || pinCtx->DevExt->DmaQuarantined) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (pinCtx->DmaAllocated) {
        return STATUS_SUCCESS;
    }
    pinCtx->DmaBytes        = pinCtx->IspGeom.SrcStride * pinCtx->IspGeom.SrcHeight;
    pinCtx->OutFrameBytes   = (pinCtx->IspGeom.OutWidth * pinCtx->IspGeom.OutHeight * 3U) / 2U;
    pinCtx->RowScratchBytes = 4U * pinCtx->IspGeom.SrcStride;
    pinCtx->UsedContigDma   = useContig;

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
    for (ULONG i = 0U; i < 2U; ++i) {
        if (useContig) {
            if (!UkeCamAllocContigDma32(pinCtx->DmaBytes, &pinCtx->BufVa[i], &pinCtx->BufPa[i])) {
                UkeCamPinFreeBuffers(pinCtx);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        } else {
            PHYSICAL_ADDRESS logical = { 0 };
            PVOID buffer = adapter->DmaOperations->AllocateCommonBuffer(adapter, pinCtx->DmaBytes, &logical, FALSE);
            if (buffer == NULL) {
                UkeCamPinFreeBuffers(pinCtx);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            pinCtx->BufVa[i] = (volatile uke_u8 *)buffer;
            pinCtx->BufPa[i] = (uke_u64)logical.QuadPart;
            RtlZeroMemory(buffer, pinCtx->DmaBytes);
        }
    }
    if (!UkeCamIsDmaBufferPairValid(pinCtx->BufPa[0], pinCtx->BufPa[1], pinCtx->DmaBytes)) {
        UkeCamPinFreeBuffers(pinCtx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    pinCtx->DmaAllocated = TRUE;
    return STATUS_SUCCESS;
}

static VOID UkeCamSyncControlsToIsp(PUKE_CAM_PIN_CTX pinCtx)
{
    UKE_CAM_CTRL_STATE *ctrl = &pinCtx->DevExt->Ctrl[pinCtx->IsFront ? 1U : 0U];
    KIRQL irql;
    pinCtx->IspState.BrightnessOffset = (uke_i32)ctrl->Brightness;
    pinCtx->IspState.AwbAuto          = ((ctrl->WhiteBalanceFlags & KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO) != 0U) ? 1U : 0U;
    pinCtx->IspState.ManualWbKelvin   = (uke_u32)ctrl->WhiteBalance;
    KeAcquireSpinLock(&ctrl->ExposureLock, &irql);
    pinCtx->IspState.AeAuto           = ((ctrl->ExposureFlags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U) ? 1U : 0U;
    pinCtx->IspState.ManualExpEv      = (uke_i32)ctrl->Exposure;
    if (!pinCtx->IsFront) {
        pinCtx->AfState.AutoEnabled = ((ctrl->FocusFlags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U) ? 1U : 0U;
        pinCtx->AfState.ManualCode  = (uke_u16)((ctrl->Focus < 0) ? 0 : ((ctrl->Focus > 1023) ? 1023 : ctrl->Focus));
    }
    KeReleaseSpinLock(&ctrl->ExposureLock, irql);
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
        {
            const uke_u32 oldExp = pinCtx->IspState.ExpLines;
            const uke_u32 oldGainQ8 = pinCtx->IspState.GainQ8;
            UkeIspUpdateAeAwb(&pinCtx->IspState, &stats, &newExp, &newGain, &aeChanged);
            if (aeChanged && InterlockedCompareExchange(&pinCtx->StopFlag, 0, 0) == 0 &&
                UkeCamHwStreamSetExpGain(&devExt->HwCtx, &pinCtx->Session, newExp, newGain) != UKE_CAM_HW_OK) {
                pinCtx->IspState.ExpLines = oldExp;
                pinCtx->IspState.GainQ8 = oldGainQ8;
            }
        }

        /* Rear CN3927V Contrast Auto-Focus / Manual Focus */
        if (!pinCtx->IsFront && pinCtx->Session.AfActive != 0U &&
            InterlockedCompareExchange(&pinCtx->StopFlag, 0, 0) == 0) {
            uke_u16 newCode = 0U;
            devExt->DiagAfSharpness = (LONG)(stats.Sharpness > 0x7FFFFFFFULL ? 0x7FFFFFFFULL : stats.Sharpness);
            if (UkeAfStep(&pinCtx->AfState, stats.Sharpness, &newCode)) {
                if (UkeCamHwRearActuatorSetCode(&devExt->HwCtx, &pinCtx->Session, newCode) == UKE_CAM_HW_OK) {
                    devExt->DiagAfCode = (LONG)newCode;
                }
            }
        }
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* The caller owns the device StreamLock. The worker never takes it. */
static VOID UkeCamPinStopStream(PUKE_CAM_PIN_CTX pinCtx)
{
    if (pinCtx == NULL) {
        return;
    }

    InterlockedExchange(&pinCtx->StopFlag, 1);

    if (pinCtx->WorkerHandle != NULL) {
        (void)ZwWaitForSingleObject(pinCtx->WorkerHandle, FALSE, NULL);
        ZwClose(pinCtx->WorkerHandle);
        pinCtx->WorkerHandle = NULL;
    }

    if (pinCtx->Streaming) {
        (void)UkeCamHwStreamStop(&pinCtx->DevExt->HwCtx, &pinCtx->Session);
        pinCtx->Streaming = FALSE;
    }
    if (pinCtx->Session.DmaUnquiesced) {
        pinCtx->DevExt->DmaQuarantined = TRUE;
    }
    UkeCamPinFreeBuffers(pinCtx);

    if (pinCtx->DevExt->ActivePin == pinCtx) {
        pinCtx->DevExt->ActivePin = NULL;
    }
    InterlockedIncrement(&pinCtx->DevExt->DiagStopCalls);
    UkeCamWriteDiag(pinCtx->DevExt);
}

static NTSTATUS UkeCamPinStartStream(PUKE_CAM_PIN_CTX pinCtx)
{
    PUKE_CAM_DEV_EXT devExt = pinCtx->DevExt;
    NTSTATUS status;
    uke_u32 hwErr;
    OBJECT_ATTRIBUTES threadAttributes;

    InterlockedIncrement(&devExt->DiagStartCalls);
    if (pinCtx->Streaming) {
        return STATUS_SUCCESS;
    }
    if (!devExt->DeviceD0 || (pinCtx->IsFront ? !devExt->FrontReady : !devExt->RearReady)) {
        devExt->DiagStartLastErr = (LONG)STATUS_DEVICE_NOT_READY;
        UkeCamWriteDiag(devExt);
        return STATUS_DEVICE_NOT_READY;
    }

    /* Both filters use the same IFE-Lite and sensor power resources. */
    if (devExt->ActivePin != NULL) {
        devExt->DiagStartLastErr = (LONG)STATUS_DEVICE_BUSY;
        UkeCamWriteDiag(devExt);
        return STATUS_DEVICE_BUSY;
    }
    status = UkeCamPinAllocBuffers(pinCtx);
    if (!NT_SUCCESS(status)) {
        devExt->DiagStartLastErr = (LONG)status;
        UkeCamPinStopStream(pinCtx);
        return status;
    }

    UkeIspStateInit(&pinCtx->IspState, pinCtx->IsFront ? 1U : 0U);
    UkeCamSyncControlsToIsp(pinCtx);

    hwErr = UkeCamHwStreamStartMode(
        &devExt->HwCtx,
        pinCtx->IsFront ? 1U : 0U,
        pinCtx->SensorMode,
        pinCtx->BufPa[0],
        pinCtx->BufPa[1],
        pinCtx->DmaBytes,
        &pinCtx->Session);
    devExt->DiagStartLastErr  = (LONG)hwErr;
    devExt->DiagStartLastStep = (LONG)pinCtx->Session.LastStep;
    devExt->DiagActiveMode    = (LONG)pinCtx->SensorMode;
    devExt->DiagActiveW       = (LONG)pinCtx->IspGeom.OutWidth;
    devExt->DiagActiveH       = (LONG)pinCtx->IspGeom.OutHeight;
    if (hwErr != UKE_CAM_HW_OK) {
        UkeCamPinStopStream(pinCtx);
        return UkeCamHwErrToStatus(hwErr);
    }
    if (!pinCtx->IsFront) {
        UkeAfInit(&pinCtx->AfState, pinCtx->Session.AfInfDac, pinCtx->Session.AfMacroDac);
        UkeCamSyncControlsToIsp(pinCtx);
        devExt->DiagAfEepromOk  = (LONG)pinCtx->Session.AfEepromOk;
        devExt->DiagAfEepromRaw = (LONG)pinCtx->Session.AfEepromRaw;
        devExt->DiagAfMacro     = (LONG)pinCtx->Session.AfMacroDac;
        devExt->DiagAfInf       = (LONG)pinCtx->Session.AfInfDac;
        devExt->DiagAfActive    = (LONG)pinCtx->Session.AfActive;
        devExt->DiagAfCode      = (LONG)pinCtx->Session.AfCurrentCode;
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

    InitializeObjectAttributes(&threadAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(
        &pinCtx->WorkerHandle,
        SYNCHRONIZE,
        &threadAttributes,
        NULL,
        NULL,
        UkeCamStreamWorker,
        pinCtx);
    if (!NT_SUCCESS(status)) {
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

static NTSTATUS UkeCamApplyPinFormat(PUKE_CAM_PIN_CTX pinCtx, PKSDATAFORMAT fmt)
{
    if (fmt != NULL && fmt->FormatSize >= sizeof(KS_DATAFORMAT_VIDEOINFOHEADER) &&
        IsEqualGUID(&fmt->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        const KS_DATAFORMAT_VIDEOINFOHEADER *vf = (const KS_DATAFORMAT_VIDEOINFOHEADER *)fmt;
        LONG w = vf->VideoInfoHeader.bmiHeader.biWidth;
        LONG h = vf->VideoInfoHeader.bmiHeader.biHeight;
        if (h < 0) h = -h;
        if (w > 0 && h > 0 &&
            UkeIspGetGeomForFormat(pinCtx->IsFront ? 1U : 0U, (uke_u32)w, (uke_u32)h,
                                   &pinCtx->IspGeom, &pinCtx->SensorMode)) {
            return STATUS_SUCCESS;
        }
        return STATUS_NO_MATCH;
    }
    if (pinCtx->IsFront) {
        UkeIspGetFrontGeom(&pinCtx->IspGeom);
        pinCtx->SensorMode = 0U;
    } else {
        (void)UkeIspGetGeomForFormat(0U, UKE_ISP_REAR_1080P_OUT_W, UKE_ISP_REAR_1080P_OUT_H,
                                     &pinCtx->IspGeom, &pinCtx->SensorMode);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeCamPinSetDataFormat(
    PKSPIN Pin,
    PKSDATAFORMAT OldFormat,
    PKSMULTIPLE_ITEM OldAttributeList,
    const KSDATARANGE *DataRange,
    const KSATTRIBUTE_LIST *AttributeRange
)
{
    PUKE_CAM_PIN_CTX pinCtx = (PUKE_CAM_PIN_CTX)Pin->Context;
    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributeList);
    UNREFERENCED_PARAMETER(DataRange);
    UNREFERENCED_PARAMETER(AttributeRange);
    if (pinCtx == NULL) {
        return STATUS_SUCCESS;
    }
    if (pinCtx->Streaming) {
        return STATUS_DEVICE_BUSY;
    }
    return UkeCamApplyPinFormat(pinCtx, Pin->ConnectionFormat);
}

static NTSTATUS UkeCamPinCreate(PKSPIN Pin, PIRP Irp)
{
    PKSFILTER filter = KsPinGetParentFilter(Pin);
    PKSDEVICE device = KsFilterGetDevice(filter);
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)device->Context;
    PUKE_CAM_PIN_CTX pinCtx;
    NTSTATUS status;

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

    status = UkeCamApplyPinFormat(pinCtx, Pin->ConnectionFormat);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(pinCtx, UKE_CAM_POOL_TAG);
        return status;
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
        PUKE_CAM_DEV_EXT devExt = pinCtx->DevExt;
        (void)KeWaitForSingleObject(&devExt->StreamLock, Executive, KernelMode, FALSE, NULL);
        UkeCamPinStopStream(pinCtx);
        Pin->Context = NULL;
        KeReleaseMutex(&devExt->StreamLock, FALSE);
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
    PUKE_CAM_DEV_EXT devExt;
    NTSTATUS status = STATUS_SUCCESS;
    if (pinCtx == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    devExt = pinCtx->DevExt;
    (void)KeWaitForSingleObject(&devExt->StreamLock, Executive, KernelMode, FALSE, NULL);
    if (ToState == KSSTATE_RUN && FromState == KSSTATE_PAUSE) {
        status = UkeCamPinStartStream(pinCtx);
    } else if (ToState == KSSTATE_STOP || (FromState == KSSTATE_RUN && ToState != KSSTATE_RUN)) {
        UkeCamPinStopStream(pinCtx);
    }
    KeReleaseMutex(&devExt->StreamLock, FALSE);
    return status;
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
    if (CallerDataRange->FormatSize >= sizeof(KS_DATARANGE_VIDEO) &&
        IsEqualGUID(&CallerDataRange->Specifier, &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        const KS_DATARANGE_VIDEO *callerVid = (const KS_DATARANGE_VIDEO *)CallerDataRange;
        LONG cw = callerVid->VideoInfoHeader.bmiHeader.biWidth;
        LONG ch = callerVid->VideoInfoHeader.bmiHeader.biHeight;
        if (ch < 0) ch = -ch;
        if (cw > 0 && ch > 0 &&
            (cw != descRange->VideoInfoHeader.bmiHeader.biWidth ||
             ch != descRange->VideoInfoHeader.bmiHeader.biHeight)) {
            return STATUS_NO_MATCH;
        }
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
        KIRQL irql;
        KeAcquireSpinLock(&ctrl->ExposureLock, &irql);
        prop->Value        = ctrl->Exposure;
        prop->Flags        = ctrl->ExposureFlags;
        KeReleaseSpinLock(&ctrl->ExposureLock, irql);
        prop->Capabilities = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO | KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        return STATUS_SUCCESS;
    }
    if (Property->Id == KSPROPERTY_CAMERACONTROL_FOCUS) {
        PKSFILTER filter = KsGetFilterFromIrp(Irp);
        KIRQL irql;
        if (filter == NULL || UkeCamIsFrontFilter(filter)) {
            return STATUS_NOT_SUPPORTED;
        }
        KeAcquireSpinLock(&ctrl->ExposureLock, &irql);
        prop->Value        = ctrl->Focus;
        prop->Flags        = ctrl->FocusFlags;
        KeReleaseSpinLock(&ctrl->ExposureLock, irql);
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
        const BOOLEAN automatic = (prop->Flags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U;
        KIRQL irql;
        if (!automatic && (prop->Value < UKE_ISP_EXPOSURE_LOG2_MIN || prop->Value > UKE_ISP_EXPOSURE_LOG2_MAX)) {
            return STATUS_INVALID_PARAMETER;
        }
        KeAcquireSpinLock(&ctrl->ExposureLock, &irql);
        if (automatic) {
            ctrl->ExposureFlags = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
        } else {
            ctrl->Exposure      = prop->Value;
            ctrl->ExposureFlags = KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        }
        KeReleaseSpinLock(&ctrl->ExposureLock, irql);
        return STATUS_SUCCESS;
    }
    if (Property->Id == KSPROPERTY_CAMERACONTROL_FOCUS) {
        PKSFILTER filter = KsGetFilterFromIrp(Irp);
        const BOOLEAN automatic = (prop->Flags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0U;
        KIRQL irql;
        if (filter == NULL || UkeCamIsFrontFilter(filter)) {
            return STATUS_NOT_SUPPORTED;
        }
        if (!automatic && (prop->Value < 0 || prop->Value > 1023)) {
            return STATUS_INVALID_PARAMETER;
        }
        KeAcquireSpinLock(&ctrl->ExposureLock, &irql);
        if (automatic) {
            ctrl->FocusFlags = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
        } else {
            ctrl->Focus      = prop->Value;
            ctrl->FocusFlags = KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        }
        KeReleaseSpinLock(&ctrl->ExposureLock, irql);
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
    { 1U, 0U, { UKE_ISP_EXPOSURE_LOG2_MIN, UKE_ISP_EXPOSURE_LOG2_MAX } }
};
static const LONG g_ExpDefault = UKE_ISP_EXPOSURE_LOG2_MAX;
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

static const KSPROPERTY_STEPPING_LONG g_FocusRange[] = {
    { 1U, 0U, { 0, 1023 } }
};
static const LONG g_FocusDefault = 200;
static const KSPROPERTY_MEMBERSLIST g_FocusMembers[] = {
    { { KSPROPERTY_MEMBER_STEPPEDRANGES, sizeof(g_FocusRange), 1U, 0U }, (PVOID)g_FocusRange },
    { { KSPROPERTY_MEMBER_VALUES, sizeof(g_FocusDefault), 1U, KSPROPERTY_MEMBER_FLAG_DEFAULT }, (PVOID)&g_FocusDefault }
};
static const KSPROPERTY_VALUES g_FocusValues = {
    { STATICGUIDOF(KSPROPTYPESETID_General), VT_I4, 0U },
    2U,
    g_FocusMembers
};

DEFINE_KSPROPERTY_TABLE(g_UkeCamRearCameraControlTable) {
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_CAMERACONTROL_EXPOSURE,
        UkeCamCameraControlGet,
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        UkeCamCameraControlSet,
        &g_ExpValues,
        0, NULL, NULL, 0),
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_CAMERACONTROL_FOCUS,
        UkeCamCameraControlGet,
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        UkeCamCameraControlSet,
        &g_FocusValues,
        0, NULL, NULL, 0)
};

DEFINE_KSPROPERTY_TABLE(g_UkeCamFrontCameraControlTable) {
    DEFINE_KSPROPERTY_ITEM(
        KSPROPERTY_CAMERACONTROL_EXPOSURE,
        UkeCamCameraControlGet,
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        sizeof(KSPROPERTY_CAMERACONTROL_S),
        UkeCamCameraControlSet,
        &g_ExpValues,
        0, NULL, NULL, 0)
};

DEFINE_KSPROPERTY_SET_TABLE(g_UkeCamRearFilterPropSets) {
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_VIDEOPROCAMP,
        SIZEOF_ARRAY(g_UkeCamVideoProcAmpTable),
        g_UkeCamVideoProcAmpTable,
        0, NULL),
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_CAMERACONTROL,
        SIZEOF_ARRAY(g_UkeCamRearCameraControlTable),
        g_UkeCamRearCameraControlTable,
        0, NULL)
};

DEFINE_KSPROPERTY_SET_TABLE(g_UkeCamFrontFilterPropSets) {
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_VIDEOPROCAMP,
        SIZEOF_ARRAY(g_UkeCamVideoProcAmpTable),
        g_UkeCamVideoProcAmpTable,
        0, NULL),
    DEFINE_KSPROPERTY_SET(
        &PROPSETID_VIDCAP_CAMERACONTROL,
        SIZEOF_ARRAY(g_UkeCamFrontCameraControlTable),
        g_UkeCamFrontCameraControlTable,
        0, NULL)
};

DEFINE_KSAUTOMATION_TABLE(g_UkeCamRearFilterAutomation) {
    DEFINE_KSAUTOMATION_PROPERTIES(g_UkeCamRearFilterPropSets),
    DEFINE_KSAUTOMATION_METHODS_NULL,
    DEFINE_KSAUTOMATION_EVENTS_NULL
};

DEFINE_KSAUTOMATION_TABLE(g_UkeCamFrontFilterAutomation) {
    DEFINE_KSAUTOMATION_PROPERTIES(g_UkeCamFrontFilterPropSets),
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

#define UKE_DEFINE_NV12_FORMAT(NAME, W, H, BYTES) \
static const KS_DATARANGE_VIDEO NAME = { \
    { \
        sizeof(KS_DATARANGE_VIDEO), \
        0, \
        (BYTES), \
        0, \
        STATICGUIDOF(KSDATAFORMAT_TYPE_VIDEO), \
        { 0x3231564EU, 0x0000U, 0x0010U, { 0x80U, 0x00U, 0x00U, 0xAAU, 0x00U, 0x38U, 0x9BU, 0x71U } }, \
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO) \
    }, \
    TRUE, \
    TRUE, \
    KS_VIDEOSTREAM_CAPTURE, \
    0, \
    { \
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO), \
        KS_AnalogVideo_None, \
        { (W), (H) }, \
        { (W), (H) }, \
        { (W), (H) }, \
        1, 1, 1, 1, \
        { (W), (H) }, \
        { (W), (H) }, \
        1, 1, 1, 1, \
        UKE_CAM_FRAME_DURATION_100N, \
        UKE_CAM_FRAME_DURATION_100N, \
        (BYTES) * 8U * 30U, \
        (BYTES) * 8U * 30U \
    }, \
    { \
        { 0, 0, (W), (H) }, \
        { 0, 0, (W), (H) }, \
        (BYTES) * 8U * 30U, \
        0, \
        UKE_CAM_FRAME_DURATION_100N, \
        { \
            sizeof(KS_BITMAPINFOHEADER), \
            (LONG)(W), \
            (LONG)(H), \
            1, \
            12, \
            0x3231564EU, \
            (BYTES), \
            0, 0, 0, 0 \
        } \
    } \
}

/* Stock ODM-backed Rear OV13B10 formats (1080p, 2048x1536, 720p, 576p @ 30fps NV12) */
UKE_DEFINE_NV12_FORMAT(g_UkeCamRearFmt1080p, UKE_ISP_REAR_1080P_OUT_W, UKE_ISP_REAR_1080P_OUT_H, UKE_ISP_REAR_1080P_NV12_BYTES);
UKE_DEFINE_NV12_FORMAT(g_UkeCamRearFmt2048,  UKE_ISP_REAR_2048_OUT_W,  UKE_ISP_REAR_2048_OUT_H,  UKE_ISP_REAR_2048_NV12_BYTES);
UKE_DEFINE_NV12_FORMAT(g_UkeCamRearFmt720p,  UKE_ISP_REAR_720P_OUT_W,  UKE_ISP_REAR_720P_OUT_H,  UKE_ISP_REAR_720P_NV12_BYTES);
UKE_DEFINE_NV12_FORMAT(g_UkeCamRearFmt576p,  UKE_ISP_REAR_OUT_W,       UKE_ISP_REAR_OUT_H,       UKE_ISP_REAR_NV12_BYTES);

/* Stock ODM-backed Front OV08D10 formats (1600x1200, 1600x900, 720p @ 30fps NV12) */
UKE_DEFINE_NV12_FORMAT(g_UkeCamFrontFmt1200, UKE_ISP_FRONT_OUT_W,      UKE_ISP_FRONT_OUT_H,      UKE_ISP_FRONT_NV12_BYTES);
UKE_DEFINE_NV12_FORMAT(g_UkeCamFrontFmt900p, UKE_ISP_FRONT_900P_OUT_W, UKE_ISP_FRONT_900P_OUT_H, UKE_ISP_FRONT_900P_NV12_BYTES);
UKE_DEFINE_NV12_FORMAT(g_UkeCamFrontFmt720p, UKE_ISP_FRONT_720P_OUT_W, UKE_ISP_FRONT_720P_OUT_H, UKE_ISP_FRONT_720P_NV12_BYTES);

static const PKSDATARANGE g_UkeCamRearPinRanges[] = {
    (PKSDATARANGE)&g_UkeCamRearFmt1080p,
    (PKSDATARANGE)&g_UkeCamRearFmt2048,
    (PKSDATARANGE)&g_UkeCamRearFmt720p,
    (PKSDATARANGE)&g_UkeCamRearFmt576p
};

static const PKSDATARANGE g_UkeCamFrontPinRanges[] = {
    (PKSDATARANGE)&g_UkeCamFrontFmt1200,
    (PKSDATARANGE)&g_UkeCamFrontFmt900p,
    (PKSDATARANGE)&g_UkeCamFrontFmt720p
};

DECLARE_SIMPLE_FRAMING_EX(
    g_UkeCamRearFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    4,
    63,
    UKE_ISP_REAR_NV12_BYTES,
    UKE_ISP_REAR_2048_NV12_BYTES
);

DECLARE_SIMPLE_FRAMING_EX(
    g_UkeCamFrontFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY | KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    4,
    63,
    UKE_ISP_FRONT_720P_NV12_BYTES,
    UKE_ISP_FRONT_NV12_BYTES
);

static const KSPIN_DISPATCH g_UkeCamPinDispatch = {
    UkeCamPinCreate,
    UkeCamPinClose,
    UkeCamPinProcess,
    NULL, /* Reset */
    UkeCamPinSetDataFormat,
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
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY,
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
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY,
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
    &g_UkeCamRearFilterAutomation,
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
    &g_UkeCamFrontFilterAutomation,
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
    RtlZeroMemory(devExt, sizeof(*devExt));

    devExt->Device = Device;
    KeInitializeMutex(&devExt->StreamLock, 0);
    for (i = 0U; i < 2U; ++i) {
        devExt->Ctrl[i].Brightness        = 0;
        devExt->Ctrl[i].WhiteBalance      = 5000;
        devExt->Ctrl[i].WhiteBalanceFlags = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO;
        KeInitializeSpinLock(&devExt->Ctrl[i].ExposureLock);
        devExt->Ctrl[i].Exposure          = UKE_ISP_EXPOSURE_LOG2_MAX;
        devExt->Ctrl[i].ExposureFlags     = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
        devExt->Ctrl[i].Focus             = 200;
        devExt->Ctrl[i].FocusFlags        = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
    }

    Device->Context = devExt;
    return STATUS_SUCCESS;
}

static VOID UkeCamDeviceStop(PKSDEVICE Device, PIRP Irp);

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
    LARGE_INTEGER frontConnection = { 0 };
    LARGE_INTEGER gpioConnections[UKE_CAM_GPIO_OUTPUT_COUNT] = { 0 };
    LARGE_INTEGER gpioIds[UKE_CAM_GPIO_OUTPUT_COUNT] = { 0 };
    ULONG cciLen = 0U;
    ULONG frontConnectionCount = 0U;
    ULONG gpioCount = 0U;

    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(UntranslatedResourceList);
    if (devExt == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    devExt->RearReady = FALSE;
    devExt->FrontReady = FALSE;
    devExt->DeviceD0 = TRUE;
    devExt->DmaMappingStatus = STATUS_DEVICE_NOT_READY;
    devExt->DmaMappingBytes = 0U;
    devExt->DmaMappingSid[0] = 0U;
    devExt->DmaMappingSid[1] = 0U;

    /* The camera ACPI PDO has one full resource descriptor. */
    if (TranslatedResourceList != NULL && TranslatedResourceList->Count == 1U) {
        PCM_PARTIAL_RESOURCE_LIST partial = &TranslatedResourceList->List[0].PartialResourceList;
        for (ULONG i = 0U; i < partial->Count; ++i) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = &partial->PartialDescriptors[i];
            if (desc->Type == CmResourceTypeMemory &&
                (ULONGLONG)desc->u.Memory.Start.QuadPart == UKE_CAM_CCI0_BASE &&
                desc->u.Memory.Length >= UKE_CAM_CCI0_SIZE) {
                cciPhys = desc->u.Memory.Start;
                cciLen = UKE_CAM_CCI0_SIZE;
            } else if (desc->Type == CmResourceTypeConnection &&
                       desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
                       desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
                frontConnection.LowPart = desc->u.Connection.IdLowPart;
                frontConnection.HighPart = (LONG)desc->u.Connection.IdHighPart;
                ++frontConnectionCount;
            } else if (desc->Type == CmResourceTypeConnection &&
                       desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                       desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
                if (gpioCount < SIZEOF_ARRAY(gpioConnections)) {
                    gpioConnections[gpioCount].LowPart = desc->u.Connection.IdLowPart;
                    gpioConnections[gpioCount].HighPart = (LONG)desc->u.Connection.IdHighPart;
                }
                ++gpioCount;
            }
        }
    }
    /* Opening the resource does not issue register I/O. Record it even if
       DMA is unavailable so an ACPI-only boot can validate the front bus. */
    devExt->FrontSpbResourceCount = frontConnectionCount;
    devExt->FrontSpbStatus = STATUS_DEVICE_CONFIGURATION_ERROR;
    devExt->GpioResourceCount = gpioCount;
    devExt->GpioStatus[0] = STATUS_DEVICE_NOT_READY;
    devExt->GpioStatus[1] = STATUS_DEVICE_NOT_READY;
    devExt->GpioPropertyStatus = UkeCamResolveGpioConnections(gpioConnections, gpioCount, gpioIds,
                                                              &devExt->GpioResourceMask);
    if (!devExt->DmaQuarantined && frontConnectionCount == 1U) {
        devExt->FrontSpbStatus = UkeCamOpenConnection(frontConnection, GENERIC_READ | GENERIC_WRITE,
                                                    &devExt->FrontSpb);
    }
    devExt->DmaStatus = devExt->DmaQuarantined ? STATUS_DEVICE_HARDWARE_ERROR : UkeCamAcquireDma(devExt);
    devExt->DiagSmmuFallback = 0;
    if (!NT_SUCCESS(devExt->DmaStatus)) {
        /* Windows 11 ARM64 (26100.9974) QueryInputMappings returns STATUS_NOT_IMPLEMENTED.
         * Fall back to Stage-1 proven apps_smmu (0x15000000) bypass + 32-bit contiguous DMA
         * while retaining managed SPB (I2C8) and managed GPIO outputs. */
        if (!devExt->DmaQuarantined) {
            devExt->SmmuBase = UkeCamMapFixed(UKE_CAM_APPS_SMMU_BASE, UKE_CAM_APPS_SMMU_SIZE);
        }
        if (devExt->SmmuBase == NULL) {
            if (devExt->FrontSpb != NULL) {
                ZwClose(devExt->FrontSpb);
                devExt->FrontSpb = NULL;
            }
            devExt->DiagStartLastErr = (LONG)devExt->DmaStatus;
            UkeCamWriteDiag(devExt);
            return STATUS_SUCCESS;
        }
        devExt->DiagSmmuFallback = 1;
    }
    UkeCamSetUpGpio(devExt, gpioIds);

    if (cciLen != 0U) {
        devExt->CciBase = MmMapIoSpaceEx(cciPhys, cciLen, PAGE_NOCACHE | PAGE_READWRITE);
    }
    devExt->CciLength           = (devExt->CciBase != NULL) ? cciLen : 0U;
    devExt->CmdDbBase           = UkeCamMapFixed(UKE_CAM_CMDDB_BASE,           UKE_CAM_CMDDB_SIZE);
    devExt->RscBase             = UkeCamMapFixed(UKE_CAM_APPS_RSC_BASE,        UKE_CAM_APPS_RSC_SIZE);
    devExt->GccCamPageBase      = UkeCamMapFixed(UKE_CAM_GCC_CAM_PAGE_BASE,    UKE_CAM_GCC_CAM_PAGE_SIZE);
    devExt->CamCcBase           = UkeCamMapFixed(UKE_CAM_CAMCC_BASE,           UKE_CAM_CAMCC_SIZE);
    devExt->TlmmBase            = UkeCamMapFixed(UKE_CAM_TLMM_BASE,            UKE_CAM_TLMM_SIZE);
    devExt->Csiphy1Base         = UkeCamMapFixed(UKE_CAM_CSIPHY1_BASE,         UKE_CAM_CSIPHY1_SIZE);
    devExt->Csiphy4Base         = UkeCamMapFixed(UKE_CAM_CSIPHY4_BASE,         UKE_CAM_CSIPHY4_SIZE);
    devExt->IfeLite0Base        = UkeCamMapFixed(UKE_CAM_IFE_LITE0_BASE,       UKE_CAM_IFE_LITE0_SIZE);
    devExt->CpasTopBase         = UkeCamMapFixed(UKE_CAM_CPAS_TOP_BASE,        UKE_CAM_CPAS_TOP_SIZE);
    devExt->CamCestaBase        = UkeCamMapFixed(UKE_CAM_CESTA_BASE,           UKE_CAM_CESTA_SIZE);
    if (devExt->SmmuBase != NULL) {
        /* QUPv3_1 SE0 (I2C8) is SE_DMA-only (GENI_DMA_IF_EN_RO=1, SMMU SID 0x423);
         * uke_qup_i2c marks it EngineUsable=FALSE, so map QUP1 SE0 cleanly in fallback mode. */
        devExt->Qup1Se0Base         = UkeCamMapFixed(UKE_CAM_QUP1_SE0_BASE,         UKE_CAM_QUP1_SE0_SIZE);
        devExt->GccQup1S0PageBase   = UkeCamMapFixed(UKE_CAM_GCC_QUP1_S0_PAGE_BASE, UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);
        devExt->GccQup1WrapPageBase = UkeCamMapFixed(UKE_CAM_GCC_QUP1_WR_PAGE_BASE, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);
        devExt->GccVotePageBase     = UkeCamMapFixed(UKE_CAM_GCC_VOTE_PAGE_BASE,    UKE_CAM_GCC_VOTE_PAGE_SIZE);
    }

    RtlZeroMemory(&mmio, sizeof(mmio));
    RtlZeroMemory(&ops, sizeof(ops));
    ops.DelayUs      = UkeCamHwDelayUsCb;
    ops.GetTimeUs    = UkeCamHwGetTimeUsCb;
    ops.AllocDmaPage = UkeCamHwAllocDmaCb;
    ops.FreeDmaPage  = UkeCamHwFreeDmaCb;
    ops.UserCtx      = devExt;
    ops.OsMappedCapture = (devExt->DmaAdapter != NULL) ? 1U : 0U;
    ops.WriteGpio    = UkeCamGpioWrite;
    if (devExt->FrontSpb != NULL && devExt->SmmuBase == NULL) {
        ops.FrontWrite8 = UkeCamFrontSpbWrite;
        ops.FrontRead8 = UkeCamFrontSpbRead;
    }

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
    mmio.SmmuBase            = (volatile uke_u8 *)devExt->SmmuBase;
    mmio.SmmuSize            = (devExt->SmmuBase != NULL)            ? UKE_CAM_APPS_SMMU_SIZE        : 0U;
    mmio.Qup1Se0Base         = (volatile uke_u8 *)devExt->Qup1Se0Base;
    mmio.Qup1Se0Size         = (devExt->Qup1Se0Base != NULL)         ? UKE_CAM_QUP1_SE0_SIZE         : 0U;
    mmio.GccQup1S0PageBase   = (volatile uke_u8 *)devExt->GccQup1S0PageBase;
    mmio.GccQup1S0PageSize   = (devExt->GccQup1S0PageBase != NULL)   ? UKE_CAM_GCC_QUP1_S0_PAGE_SIZE : 0U;
    mmio.GccQup1WrapPageBase = (volatile uke_u8 *)devExt->GccQup1WrapPageBase;
    mmio.GccQup1WrapPageSize = (devExt->GccQup1WrapPageBase != NULL) ? UKE_CAM_GCC_QUP1_WR_PAGE_SIZE : 0U;
    mmio.GccVotePageBase     = (volatile uke_u8 *)devExt->GccVotePageBase;
    mmio.GccVotePageSize     = (devExt->GccVotePageBase != NULL)     ? UKE_CAM_GCC_VOTE_PAGE_SIZE    : 0U;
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

    if (NT_SUCCESS(devExt->GpioStatus[0]) && devExt->CciBase != NULL &&
        devExt->CmdDbBase != NULL && devExt->RscBase != NULL &&
        devExt->GccCamPageBase != NULL && devExt->CamCcBase != NULL && devExt->TlmmBase != NULL &&
        devExt->Csiphy1Base != NULL && devExt->IfeLite0Base != NULL) {
        if (UkeCamHwResolveCmdDb(&devExt->HwCtx) == UKE_CAM_HW_OK) {
            devExt->RearReady = TRUE;
        }
    }
    if (NT_SUCCESS(devExt->GpioStatus[1]) &&
        ((ops.FrontWrite8 != NULL && ops.FrontRead8 != NULL) ||
         (devExt->Qup1Se0Base != NULL && devExt->GccQup1S0PageBase != NULL &&
          devExt->GccQup1WrapPageBase != NULL && devExt->GccVotePageBase != NULL)) &&
        devExt->CmdDbBase != NULL && devExt->RscBase != NULL &&
        devExt->GccCamPageBase != NULL && devExt->CamCcBase != NULL && devExt->TlmmBase != NULL &&
        devExt->Csiphy4Base != NULL && devExt->IfeLite0Base != NULL) {
        devExt->FrontReady = UkeCamHwResolveFrontCmdDb(&devExt->HwCtx) == UKE_CAM_HW_OK;
    }
    if (devExt->DmaAdapter == NULL && devExt->SmmuBase == NULL) {
        UkeCamWriteDiag(devExt);
        UkeCamDeviceStop(Device, Irp);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    UkeCamWriteDiag(devExt);
    return STATUS_SUCCESS;
}

static VOID UkeCamDeviceStop(PKSDEVICE Device, PIRP Irp)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UNREFERENCED_PARAMETER(Irp);
    if (devExt != NULL) {
        (void)KeWaitForSingleObject(&devExt->StreamLock, Executive, KernelMode, FALSE, NULL);
        devExt->DeviceD0 = FALSE;
        devExt->RearReady = FALSE;
        devExt->FrontReady = FALSE;
        if (devExt->ActivePin != NULL) {
            UkeCamPinStopStream(devExt->ActivePin);
        }
        if (devExt->FrontSpb != NULL) {
            ZwClose(devExt->FrontSpb);
            devExt->FrontSpb = NULL;
        }
        for (ULONG i = 0U; i < SIZEOF_ARRAY(devExt->Gpio); ++i) {
            if (devExt->Gpio[i] != NULL) {
                ZwClose(devExt->Gpio[i]);
                devExt->Gpio[i] = NULL;
            }
        }
        UkeCamUnmapAllMmio(devExt);
        UkeCamReleaseDma(devExt);
        KeReleaseMutex(&devExt->StreamLock, FALSE);
    }
}

static VOID UkeCamDeviceRemove(PKSDEVICE Device, PIRP Irp)
{
    PUKE_CAM_DEV_EXT devExt = (PUKE_CAM_DEV_EXT)Device->Context;
    UNREFERENCED_PARAMETER(Irp);
    if (devExt != NULL) {
        UkeCamDeviceStop(Device, Irp);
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
    if (devExt != NULL) {
        (void)KeWaitForSingleObject(&devExt->StreamLock, Executive, KernelMode, FALSE, NULL);
        devExt->DeviceD0 = To == PowerDeviceD0;
        if (!devExt->DeviceD0 && devExt->ActivePin != NULL) {
            UkeCamPinStopStream(devExt->ActivePin);
        }
        KeReleaseMutex(&devExt->StreamLock, FALSE);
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

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
)
{
    UNREFERENCED_PARAMETER(UKE_SUBTYPE_NV12);
    return KsInitializeDriver(DriverObject, RegistryPath, &g_UkeCamDeviceDescriptor);
}
