// SPDX-License-Identifier: MIT
/*
 * uke_qtee.c — Standalone Qualcomm QTEE / Mink SMCInvoke Transport Driver (KMDF 1.33)
 * for Xiaomi Pad 7 (SM7675 / xiaomi-uke).
 *
 * Provides a shared, serialized TrustZone SMCInvoke + QSEECom-compat TA service
 * via both WDF Device Interface IOCTLs (GUID_DEVINTERFACE_UKE_QTEE) and direct
 * kernel QUERY_INTERFACE (GUID_UKE_QTEE_INTERFACE), reusable by uke_kbd and any
 * future TA client driver.
 */

#include <ntddk.h>
#include <ntddscsi.h>
#include <wdf.h>
#include <initguid.h>

#include "../../common/tier0_hdr/uke_qtee_if.h"
#include "../../common/tier0_hdr/uke_ufs_rpmb_if.h"
#include "../../common/tier2_arch/uke_arm64_smc.h"
#include "uke_qtee_proto.h"

#define UKE_QTEE_POOL_TAG            'ETQU'
#define UKE_QTEE_WIRE_IN_BYTES       0x10000U /* 64 KB contiguous in-place invoke buffer */
#define UKE_QTEE_WIRE_OUT_BYTES      0x04000U /* 16 KB contiguous TZ callback request buffer */
#define UKE_QTEE_TA_ELF_MAX          0x40000U /* 256 KB contiguous SHMBridge TA ELF region */
#define UKE_QTEE_RPMB_BUF_BYTES      0x08000U /* 32 KB contiguous SHMBridge RPMB listener buffer */
#define UKE_QTEE_FS_BUF_BYTES        0x06000U /* 24 KB contiguous SHMBridge FS listener buffer */
#define UKE_QTEE_MAX_LOADED_TAS      8U
#define UKE_QTEE_MEM_OBJ_HANDLE      0x80010001U /* MemObj id=1: TA ELF */
#define UKE_QTEE_MEM_REG_HANDLE      0x80010002U /* Mapped MemRegion id=1: TA ELF */
#define UKE_QTEE_MEM_OBJ_RPMB        0x80010003U /* MemObj id=2: RPMB listener shared buf */
#define UKE_QTEE_MEM_REG_RPMB        0x80010004U /* Mapped MemRegion id=2: RPMB listener */
#define UKE_QTEE_MEM_OBJ_FS          0x80010005U /* MemObj id=3: FS listener shared buf */
#define UKE_QTEE_MEM_REG_FS          0x80010006U /* Mapped MemRegion id=3: FS listener */
#define UKE_QTEE_CBO_RPMB            0x80020001U /* CListenerCBO callback handle for RPMB (0x2000) */
#define UKE_QTEE_CBO_FS              0x80020002U /* CListenerCBO callback handle for FS (0x000A) */
#define UKE_QTEE_FW_DIR_W            L"\\SystemRoot\\System32\\drivers\\uke_qtee\\"

typedef struct _UKE_QTEE_TA_SLOT {
    BOOLEAN Active;
    BOOLEAN Is64Bit;
    UCHAR   Reserved[2];
    INT32   TzHandle;
    INT32   ControllerHandle; /* Optional IAppController handle keeping TA alive in QTEE */
    char    Name[UKE_QTEE_TA_NAME_MAX];
} UKE_QTEE_TA_SLOT, *PUKE_QTEE_TA_SLOT;

typedef struct _UKE_QTEE_DEV_CTX {
    WDFDEVICE        Device;
    KMUTEX           SmcLock;
    EX_RUNDOWN_REF   HwRundown;

    /* Physically contiguous DMA buffers for SMCInvoke wire & TA loading */
    UINT8           *WireInVa;
    UINT64           WireInPa;
    UINT64           WireInShmHandle;

    UINT8           *WireOutVa;
    UINT64           WireOutPa;
    UINT64           WireOutShmHandle;

    UINT8           *TaElfVa;
    UINT64           TaElfPa;
    UINT64           TaElfShmHandle;
    UINT64           TaElfActiveBytes;

    UINT8           *RpmbBufVa;
    UINT64           RpmbBufPa;
    UINT64           RpmbBufShmHandle;

    UINT8           *FsBufVa;
    UINT64           FsBufPa;
    UINT64           FsBufShmHandle;
    UKE_QTEE_MEMFS  *MemFs;

    ULONG            CallbackCount;
    ULONG            RpmbCbCount;
    ULONG            FsCbCount;
    ULONG            RpmbRelWrCount;
    ULONG            RpmbScsiPortIndex;
    BOOLEAN          RpmbInfoValid;

    BOOLEAN          UseShmBridge;
    BOOLEAN          UseSmc32Fallback;
    BOOLEAN          ClientEnvReady;
    BOOLEAN          AppLoaderReady;
    BOOLEAN          ListenersReady;

    INT32            ClientEnvHandle;
    INT32            AppLoaderHandle;
    INT32            RegRpmbHandle;
    INT32            RegFsHandle;
    INT32            GenericLoaderHandle;
    INT32            LastTzResult;
    INT64            LastSmcR0;
    UINT64           LastSmcR1;
    UINT64           LastSmcR2;
    UINT32           SmcCallCount;
    UINT32           DevAuthKeyVersion;

    UKE_QTEE_TA_SLOT TaSlots[UKE_QTEE_MAX_LOADED_TAS];
} UKE_QTEE_DEV_CTX, *PUKE_QTEE_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_QTEE_DEV_CTX, UkeQteeGetCtx)

static VOID UkeQteeWriteDiagDword(_In_z_ PCWSTR Name, _In_ ULONG Val)
{
    UNICODE_STRING keyPath;
    UNICODE_STRING valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\uke_qtee\\Parameters\\Diag");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_SET_VALUE, &oa, 0U, NULL, REG_OPTION_VOLATILE, NULL))) {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0U, REG_DWORD, &Val, sizeof(Val));
        ZwClose(hKey);
    }
}

static UINT8 *UkeQteeAllocContiguous(_In_ SIZE_T Bytes, _Out_ UINT64 *OutPa)
{
    PHYSICAL_ADDRESS low, high, boundary;
    PVOID va;

    *OutPa = 0ULL;
    low.QuadPart = 0LL;
    high.QuadPart = 0xFFFFFFFFULL; /* <4 GB for broad QTEE/SHMBridge compatibility */
    boundary.QuadPart = 0LL;

    va = MmAllocateContiguousMemorySpecifyCache(Bytes, low, high, boundary, MmCached);
    if (va == NULL) {
        return NULL;
    }
    RtlZeroMemory(va, Bytes);
    *OutPa = (UINT64)MmGetPhysicalAddress(va).QuadPart;
    UkeArmDcCivacRange(va, Bytes);
    return (UINT8 *)va;
}

static BOOLEAN UkeQteeCreateShmBridge(
    _Inout_ PUKE_QTEE_DEV_CTX Ctx,
    _In_ UINT64 Pa,
    _In_ UINT64 Size,
    _Out_ UINT64 *OutHandle
)
{
    UKE_ARM_SMC_RESULT res;
    UINT64 pfnAndNsPerm;
    UINT64 ipfnAndSPerm;
    UINT64 sizeAndFlags;
    UINT64 nsvmids;

    *OutHandle = 0ULL;
    /*
     * SM7675 qcom-scm.ko::qtee_shmbridge_register (0x8b40..0x8b6c):
     *   pfn_and_ns_perm = (Pa & ~0xFFF) | ns_perm (RW = 0x6)
     *   ipfn_and_s_perm = (Pa & ~0xFFF) | tz_perm (RW = 0x6)
     *   size_and_flags  = (Size & ~0xFFF) | (num_ns_vmids << 9)
     *   nsvmids         = 3 (VMID_HLOS)
     */
    pfnAndNsPerm = (Pa & ~0xFFFULL) | 0x6ULL;
    ipfnAndSPerm = (Pa & ~0xFFFULL) | 0x6ULL;
    sizeAndFlags = (Size & ~0xFFFULL) | (1ULL << 9U);
    nsvmids      = 3ULL; /* VMID_HLOS = 3 */

    RtlZeroMemory(&res, sizeof(res));
    UkeArmSmcccSmc(
        UKE_QTEE_SMC64_SHMBRIDGE_CREATE,
        UKE_QTEE_SMC_PARAM_SHM_CREATE,
        pfnAndNsPerm,
        ipfnAndSPerm,
        sizeAndFlags,
        nsvmids,
        &res
    );
    if (res.R0 != 0ULL || res.R1 != 0ULL || res.R2 == 0ULL) {
        /* Fallback for hyp/VM mode: 0 explicit NS VMIDs + hyp flag 0x1A */
        RtlZeroMemory(&res, sizeof(res));
        UkeArmSmcccSmc(
            UKE_QTEE_SMC64_SHMBRIDGE_CREATE,
            UKE_QTEE_SMC_PARAM_SHM_CREATE,
            (Pa & ~0xFFFULL),
            ipfnAndSPerm,
            (Size & ~0xFFFULL) | 0x1AULL,
            0ULL,
            &res
        );
    }
    Ctx->LastSmcR0 = (INT64)res.R0;
    Ctx->LastSmcR1 = res.R1;
    Ctx->LastSmcR2 = res.R2;
    UkeQteeWriteDiagDword(L"ShmCreateR0", (ULONG)res.R0);
    UkeQteeWriteDiagDword(L"ShmCreateR1", (ULONG)res.R1);
    UkeQteeWriteDiagDword(L"ShmCreateR2", (ULONG)res.R2);
    if (res.R0 == 0ULL && res.R1 == 0ULL && res.R2 != 0ULL) {
        *OutHandle = res.R2;
        return TRUE;
    }
    return FALSE;
}

static VOID UkeQteeDeleteShmBridge(_In_ UINT64 Handle)
{
    UKE_ARM_SMC_RESULT res;
    if (Handle == 0ULL) {
        return;
    }
    RtlZeroMemory(&res, sizeof(res));
    UkeArmSmcccSmc(
        UKE_QTEE_SMC64_SHMBRIDGE_DELETE,
        UKE_QTEE_SMC_PARAM_SHM_DELETE,
        Handle, 0ULL, 0ULL, 0ULL,
        &res
    );
}

/* ==================== Read-Only UFS RPMB Bridge (uke_ufs IOCTL_SCSI_MINIPORT) ==================== */

static NTSTATUS UkeQteeSendScsiMiniportIoctl(
    _In_ ULONG PortIndex,
    _Inout_updates_bytes_(BufLen) PVOID Buf,
    _In_ ULONG BufLen
)
{
    WCHAR pathBuf[32];
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hPort = NULL;
    NTSTATUS st;

    if (PortIndex > 9U) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(pathBuf, L"\\Device\\ScsiPort0", sizeof(L"\\Device\\ScsiPort0"));
    pathBuf[16] = (WCHAR)(L'0' + PortIndex);
    RtlInitUnicodeString(&uPath, pathBuf);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);

    st = ZwCreateFile(
        &hPort,
        GENERIC_READ | GENERIC_WRITE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0U
    );
    if (!NT_SUCCESS(st)) {
        return st;
    }

    RtlZeroMemory(&iosb, sizeof(iosb));
    st = ZwDeviceIoControlFile(
        hPort,
        NULL,
        NULL,
        NULL,
        &iosb,
        IOCTL_SCSI_MINIPORT,
        Buf,
        BufLen,
        Buf,
        BufLen
    );
    ZwClose(hPort);
    return st;
}

static BOOLEAN UkeQteeQueryUfsRpmbInfo(
    _Inout_ PUKE_QTEE_DEV_CTX Ctx,
    _Out_ UKE_UFS_RPMB_INFO_DATA *OutInfo
)
{
    struct {
        SRB_IO_CONTROL Header;
        UKE_UFS_RPMB_INFO_DATA Data;
    } req;
    ULONG portIdx;

    RtlZeroMemory(OutInfo, sizeof(*OutInfo));
    for (portIdx = 0U; portIdx < 4U; ++portIdx) {
        NTSTATUS st;
        RtlZeroMemory(&req, sizeof(req));
        req.Header.HeaderLength = (ULONG)sizeof(SRB_IO_CONTROL);
        RtlCopyMemory(req.Header.Signature, UKE_UFS_RPMB_SIGNATURE, UKE_UFS_RPMB_SIGNATURE_LEN);
        req.Header.Timeout      = 10U;
        req.Header.ControlCode  = UKE_UFS_RPMB_CTL_GET_INFO;
        req.Header.Length       = (ULONG)sizeof(UKE_UFS_RPMB_INFO_DATA);

        st = UkeQteeSendScsiMiniportIoctl(portIdx, &req, (ULONG)sizeof(req));
        if (NT_SUCCESS(st) && req.Header.ReturnCode == UKE_UFS_RPMB_OK && req.Data.RpmbNumSectors != 0U) {
            *OutInfo = req.Data;
            Ctx->RpmbScsiPortIndex = portIdx;
            Ctx->RpmbRelWrCount    = (req.Data.RelWrCount != 0U) ? req.Data.RelWrCount : 1U;
            Ctx->RpmbInfoValid     = TRUE;
            UkeQteeWriteDiagDword(L"RpmbScsiPort", portIdx);
            UkeQteeWriteDiagDword(L"RpmbNumSectors", req.Data.RpmbNumSectors);
            UkeQteeWriteDiagDword(L"RpmbRelWrCount", req.Data.RelWrCount);
            UkeQteeWriteDiagDword(L"RpmbSpecVerHi", req.Data.SpecVersionHi);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN UkeQteeReadUfsRpmbChunk(
    _In_ PUKE_QTEE_DEV_CTX Ctx,
    _In_reads_bytes_(UKE_UFS_RPMB_FRAME_BYTES) const UINT8 *ReqFrame,
    _In_ ULONG FrameCount,
    _Out_writes_bytes_(FrameCount * UKE_UFS_RPMB_FRAME_BYTES) UINT8 *OutRspFrames
)
{
    ULONG rspBytes;
    ULONG totalBytes;
    PUCHAR rawBuf;
    PSRB_IO_CONTROL sic;
    UKE_UFS_RPMB_READ_HDR *rh;
    NTSTATUS st;
    BOOLEAN ok = FALSE;

    if (FrameCount == 0U || FrameCount > UKE_UFS_RPMB_MAX_RSP_FRAMES) {
        return FALSE;
    }
    rspBytes = FrameCount * UKE_UFS_RPMB_FRAME_BYTES;
    totalBytes = (ULONG)sizeof(SRB_IO_CONTROL) + (ULONG)sizeof(UKE_UFS_RPMB_READ_HDR) + rspBytes;
    rawBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, totalBytes, UKE_QTEE_POOL_TAG);
    if (rawBuf == NULL) {
        return FALSE;
    }
    RtlZeroMemory(rawBuf, totalBytes);
    sic = (PSRB_IO_CONTROL)rawBuf;
    sic->HeaderLength = (ULONG)sizeof(SRB_IO_CONTROL);
    RtlCopyMemory(sic->Signature, UKE_UFS_RPMB_SIGNATURE, UKE_UFS_RPMB_SIGNATURE_LEN);
    sic->Timeout      = 10U;
    sic->ControlCode  = UKE_UFS_RPMB_CTL_READ_FRAMES;
    sic->Length       = (ULONG)sizeof(UKE_UFS_RPMB_READ_HDR) + rspBytes;

    rh = (UKE_UFS_RPMB_READ_HDR *)(rawBuf + sizeof(SRB_IO_CONTROL));
    rh->RspFrameCount = FrameCount;
    RtlCopyMemory(rh->ReqFrame, ReqFrame, UKE_UFS_RPMB_FRAME_BYTES);

    st = UkeQteeSendScsiMiniportIoctl(Ctx->RpmbScsiPortIndex, rawBuf, totalBytes);
    if (NT_SUCCESS(st) && sic->ReturnCode == UKE_UFS_RPMB_OK && rh->OutRspBytes == rspBytes) {
        RtlCopyMemory(
            OutRspFrames,
            rawBuf + sizeof(SRB_IO_CONTROL) + sizeof(UKE_UFS_RPMB_READ_HDR),
            rspBytes
        );
        ok = TRUE;
    } else {
        UkeQteeWriteDiagDword(L"RpmbReadIoctlSt", (ULONG)st);
        UkeQteeWriteDiagDword(L"RpmbReadRetCode", sic->ReturnCode);
        UkeQteeWriteDiagDword(L"RpmbReadStage", rh->OutStage);
        UkeQteeWriteDiagDword(L"RpmbReadScsiSt", rh->OutScsiStatus);
    }

    ExFreePoolWithTag(rawBuf, UKE_QTEE_POOL_TAG);
    return ok;
}

static VOID UkeQteeHandleRpmbListener(_Inout_ PUKE_QTEE_DEV_CTX Ctx)
{
    UINT8 *buf = Ctx->RpmbBufVa;
    UINT32 cmdId;

    if (buf == NULL) {
        return;
    }
    Ctx->RpmbCbCount++;
    cmdId = *(const UINT32 *)(buf + 0U);
    UkeQteeWriteDiagDword(L"RpmbCbCount", Ctx->RpmbCbCount);
    UkeQteeWriteDiagDword(L"RpmbLastCmd", cmdId);

    if (cmdId == UKE_RPMB_LISTENER_CMD_INIT) {
        UINT32 reqVer = *(const UINT32 *)(buf + 4U);
        UKE_UFS_RPMB_INFO_DATA info;
        if (UkeQteeQueryUfsRpmbInfo(Ctx, &info)) {
            (VOID)UkeQteeRpmbFormatInitRsp(
                buf, UKE_QTEE_RPMB_BUF_BYTES, reqVer, 0,
                info.RpmbNumSectors, info.RelWrCount, info.DevType
            );
            UkeQteeWriteDiagDword(L"RpmbLastStatus", 0U);
        } else {
            (VOID)UkeQteeRpmbFormatInitRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, reqVer, -1, 0U, 0U, 0U);
            UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFFFU);
        }
        return;
    }

    if (cmdId == UKE_RPMB_LISTENER_CMD_READ) {
        UINT32 numHalfSec = *(const UINT32 *)(buf + 4U);
        UINT32 reqOff     = *(const UINT32 *)(buf + 12U);
        ULONG maxChunk;
        ULONG numChunks;
        ULONG reqBytes;
        ULONG totalRspBytes;
        UINT8 *reqSnap = NULL;
        ULONG remaining;
        ULONG chunkIdx;
        ULONG rspCursor = UKE_RPMB_LISTENER_RSP_OFFSET;
        INT32 status = -1;

        if (!Ctx->RpmbInfoValid) {
            UKE_UFS_RPMB_INFO_DATA info;
            (VOID)UkeQteeQueryUfsRpmbInfo(Ctx, &info);
        }
        maxChunk = (Ctx->RpmbRelWrCount != 0U) ? Ctx->RpmbRelWrCount : 1U;
        if (maxChunk > UKE_UFS_RPMB_MAX_RSP_FRAMES) {
            maxChunk = UKE_UFS_RPMB_MAX_RSP_FRAMES;
        }
        if (numHalfSec == 0U || numHalfSec > 60U) {
            (VOID)UkeQteeRpmbFormatRwRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, -1, 0U);
            UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFFEU);
            return;
        }
        numChunks = (numHalfSec + maxChunk - 1U) / maxChunk;
        reqBytes = numChunks * UKE_UFS_RPMB_FRAME_BYTES;
        totalRspBytes = numHalfSec * UKE_UFS_RPMB_FRAME_BYTES;
        if (reqOff > UKE_QTEE_RPMB_BUF_BYTES || reqBytes > (UKE_QTEE_RPMB_BUF_BYTES - reqOff) ||
            (UKE_RPMB_LISTENER_RSP_OFFSET + totalRspBytes) > UKE_QTEE_RPMB_BUF_BYTES) {
            (VOID)UkeQteeRpmbFormatRwRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, -1, 0U);
            UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFFDU);
            return;
        }

        /* Snapshot request frames before writing response frames at buf + 0x14 (alias-safe). */
        reqSnap = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, reqBytes, UKE_QTEE_POOL_TAG);
        if (reqSnap == NULL) {
            (VOID)UkeQteeRpmbFormatRwRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, -12, 0U);
            return;
        }
        RtlCopyMemory(reqSnap, buf + reqOff, reqBytes);

        status = 0;
        remaining = numHalfSec;
        for (chunkIdx = 0U; chunkIdx < numChunks; ++chunkIdx) {
            ULONG take = (remaining < maxChunk) ? remaining : maxChunk;
            if (!UkeQteeReadUfsRpmbChunk(
                    Ctx,
                    reqSnap + (chunkIdx * UKE_UFS_RPMB_FRAME_BYTES),
                    take,
                    buf + rspCursor)) {
                status = -1;
                break;
            }
            rspCursor += take * UKE_UFS_RPMB_FRAME_BYTES;
            remaining -= take;
        }
        ExFreePoolWithTag(reqSnap, UKE_QTEE_POOL_TAG);
        (VOID)UkeQteeRpmbFormatRwRsp(
            buf, UKE_QTEE_RPMB_BUF_BYTES, status, (status == 0) ? totalRspBytes : 0U
        );
        UkeQteeWriteDiagDword(L"RpmbLastStatus", (ULONG)status);
        return;
    }

    if (cmdId == UKE_RPMB_LISTENER_CMD_WRITE) {
        /* Hardware safety: permanently reject RPMB writes. */
        (VOID)UkeQteeRpmbFormatRwRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, -1, 0U);
        UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFFCU);
        return;
    }

    if (cmdId == UKE_RPMB_LISTENER_CMD_PART_CFG) {
        (VOID)UkeQteeRpmbFormatPartCfgRsp(buf, UKE_QTEE_RPMB_BUF_BYTES);
        UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFFBU);
        return;
    }

    (VOID)UkeQteeRpmbFormatRwRsp(buf, UKE_QTEE_RPMB_BUF_BYTES, -7, 0U);
    UkeQteeWriteDiagDword(L"RpmbLastStatus", 0xFFFFFFF9U);
}

static VOID UkeQteeHandleFsListener(_Inout_ PUKE_QTEE_DEV_CTX Ctx)
{
    uke_u32 cmdId = 0U;
    if (Ctx->FsBufVa == NULL || Ctx->MemFs == NULL) {
        return;
    }
    Ctx->FsCbCount++;
    (VOID)UkeQteeMemFsDispatch(Ctx->MemFs, Ctx->FsBufVa, UKE_QTEE_FS_BUF_BYTES, &cmdId);
    UkeQteeWriteDiagDword(L"FsCbCount", Ctx->FsCbCount);
    UkeQteeWriteDiagDword(L"FsLastCmd", cmdId);
}

static NTSTATUS UkeQteeMinkInvokeLocked(
    _Inout_ PUKE_QTEE_DEV_CTX Ctx,
    _In_ UINT32 Handle,
    _In_ UINT32 Op,
    _In_ UINT32 Counts,
    _Inout_updates_opt_(UKE_MINK_MAX_ARGS) UKE_MINK_ARG *Args,
    _Out_ INT32 *OutTzResult
)
{
    UINT32 wireLen;
    UINT32 inLenAligned;
    UKE_ARM_SMC_RESULT res;
    UINT64 fnId;
    UINT64 rspType;
    INT32 tzRes = -1;

    *OutTzResult = -1;
    if (Ctx->WireInVa == NULL || Ctx->WireOutVa == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    wireLen = UkeMinkMarshalRequest(Handle, Op, Counts, Args, Ctx->WireInVa, UKE_QTEE_WIRE_IN_BYTES);
    if (wireLen == 0U) {
        return STATUS_INVALID_PARAMETER;
    }
    inLenAligned = (wireLen + 0xFFFU) & ~0xFFFU;
    if (inLenAligned > UKE_QTEE_WIRE_IN_BYTES) {
        return STATUS_BUFFER_OVERFLOW;
    }
    if (inLenAligned > wireLen) {
        RtlZeroMemory(Ctx->WireInVa + wireLen, (SIZE_T)(inLenAligned - wireLen));
    }
    RtlZeroMemory(Ctx->WireOutVa, 0x1000U);
    UkeArmDcCivacRange(Ctx->WireInVa, inLenAligned);
    UkeArmDcCivacRange(Ctx->WireOutVa, UKE_QTEE_WIRE_OUT_BYTES);

    if (Ctx->UseShmBridge) {
        fnId = Ctx->UseSmc32Fallback ? UKE_QTEE_SMC32_INVOKE : UKE_QTEE_SMC64_INVOKE;
    } else {
        fnId = Ctx->UseSmc32Fallback ? UKE_QTEE_SMC32_INVOKE_LEGACY : UKE_QTEE_SMC64_INVOKE_LEGACY;
    }

    RtlZeroMemory(&res, sizeof(res));
    UkeArmSmcccSmc(
        fnId,
        UKE_QTEE_SMC_PARAM_INVOKE,
        Ctx->WireInPa,
        (UINT64)inLenAligned,
        Ctx->WireOutPa,
        (UINT64)UKE_QTEE_WIRE_OUT_BYTES,
        &res
    );
    Ctx->SmcCallCount++;
    Ctx->LastSmcR0 = (INT64)res.R0;
    Ctx->LastSmcR1 = res.R1;
    Ctx->LastSmcR2 = res.R2;

    /* If SMC64 returned -1 (NOT_SUPPORTED), retry once with SMC32 or legacy fnId */
    if ((INT64)res.R0 == -1LL && !Ctx->UseSmc32Fallback) {
        UINT64 altFn = Ctx->UseShmBridge ? UKE_QTEE_SMC64_INVOKE_LEGACY : UKE_QTEE_SMC32_INVOKE_LEGACY;
        RtlZeroMemory(&res, sizeof(res));
        UkeArmSmcccSmc(
            altFn,
            UKE_QTEE_SMC_PARAM_INVOKE,
            Ctx->WireInPa,
            (UINT64)inLenAligned,
            Ctx->WireOutPa,
            (UINT64)UKE_QTEE_WIRE_OUT_BYTES,
            &res
        );
        Ctx->SmcCallCount++;
        Ctx->LastSmcR0 = (INT64)res.R0;
        Ctx->LastSmcR1 = res.R1;
        Ctx->LastSmcR2 = res.R2;
        if (res.R0 == 0ULL) {
            if (altFn == UKE_QTEE_SMC64_INVOKE_LEGACY) {
                Ctx->UseShmBridge = FALSE;
            } else {
                Ctx->UseShmBridge = FALSE;
                Ctx->UseSmc32Fallback = TRUE;
            }
        }
    }

    UkeArmDcCivacRange(Ctx->WireInVa, inLenAligned);
    UkeArmDcCivacRange(Ctx->WireOutVa, 0x1000U);

    /* Handle TZ -> HLOS kernel callbacks (ONLY response_type == 3 per prepare_send_scm_msg:0xb08c) */
    {
        ULONG cbIter;
        for (cbIter = 0U; cbIter < 256U && res.R0 == 0ULL && res.R1 == 3ULL; ++cbIter) {
            UINT32 cbHandle;
            UINT32 cbOp;
            UINT32 cbCounts;
            UINT32 cbResult = (UINT32)-1;

            Ctx->CallbackCount++;
            UkeArmDcCivacRange(Ctx->WireOutVa, UKE_QTEE_WIRE_OUT_BYTES);
            cbHandle = *(const UINT32 *)(Ctx->WireOutVa + 4U);
            cbOp     = *(const UINT32 *)(Ctx->WireOutVa + 8U);
            cbCounts = *(const UINT32 *)(Ctx->WireOutVa + 12U);
            UkeQteeWriteDiagDword(L"LastCbHandle", cbHandle);
            UkeQteeWriteDiagDword(L"LastCbOp", cbOp);
            UkeQteeWriteDiagDword(L"LastCbCounts", cbCounts);

            if ((cbHandle & 0x8000FFFFU) == 0x80000000U && cbOp == 0U && cbCounts == 0x1110U) {
                /* OP_MAP_MEM_REGION: BO[0] = { u64 paddr, u64 size, u32 perm(6) }, OI[0]=MemObj, OO[0]=MemReg */
                UINT32 boOff  = *(const UINT32 *)(Ctx->WireOutVa + 16U);
                UINT32 boSz   = *(const UINT32 *)(Ctx->WireOutVa + 20U);
                UINT32 memObj = *(const UINT32 *)(Ctx->WireOutVa + 24U);
                UINT64 mapPa  = 0ULL;
                UINT64 mapSz  = 0ULL;
                UINT32 regH   = 0U;

                if (memObj == UKE_QTEE_MEM_OBJ_RPMB && Ctx->RpmbBufPa != 0ULL) {
                    mapPa = Ctx->RpmbBufPa;
                    mapSz = (UINT64)UKE_QTEE_RPMB_BUF_BYTES;
                    regH  = UKE_QTEE_MEM_REG_RPMB;
                } else if (memObj == UKE_QTEE_MEM_OBJ_FS && Ctx->FsBufPa != 0ULL) {
                    mapPa = Ctx->FsBufPa;
                    mapSz = (UINT64)UKE_QTEE_FS_BUF_BYTES;
                    regH  = UKE_QTEE_MEM_REG_FS;
                } else if (Ctx->TaElfPa != 0ULL) {
                    mapPa = Ctx->TaElfPa;
                    mapSz = (Ctx->TaElfActiveBytes != 0ULL) ? Ctx->TaElfActiveBytes : (UINT64)UKE_QTEE_TA_ELF_MAX;
                    regH  = UKE_QTEE_MEM_REG_HANDLE;
                }

                if (boOff <= UKE_QTEE_WIRE_OUT_BYTES - 20U && boSz >= 20U && mapPa != 0ULL) {
                    *(UINT64 *)(Ctx->WireOutVa + boOff + 0U)  = mapPa;
                    *(UINT64 *)(Ctx->WireOutVa + boOff + 8U)  = mapSz;
                    *(UINT32 *)(Ctx->WireOutVa + boOff + 16U) = 6U; /* RW perm */
                    *(UINT32 *)(Ctx->WireOutVa + 32U)         = regH;
                    cbResult = 0U;
                }
            } else if ((cbHandle == UKE_QTEE_CBO_RPMB || cbHandle == UKE_QTEE_CBO_FS) &&
                       cbOp == 0U && cbCounts == 0x4020U) {
                /* IListenerCBO_OP_request: BO[0]=embeddedBufOffsets[4], BO[1]=status(4B), OO[0..3]=0 */
                UINT32 bo0Off = *(const UINT32 *)(Ctx->WireOutVa + 16U);
                UINT32 bo0Sz  = *(const UINT32 *)(Ctx->WireOutVa + 20U);
                UINT32 bo1Off = *(const UINT32 *)(Ctx->WireOutVa + 24U);
                UINT32 bo1Sz  = *(const UINT32 *)(Ctx->WireOutVa + 28U);

                if (cbHandle == UKE_QTEE_CBO_RPMB && Ctx->RpmbBufVa != NULL) {
                    UkeArmDcCivacRange(Ctx->RpmbBufVa, UKE_QTEE_RPMB_BUF_BYTES);
                    UkeQteeHandleRpmbListener(Ctx);
                    UkeArmDcCivacRange(Ctx->RpmbBufVa, UKE_QTEE_RPMB_BUF_BYTES);
                } else if (cbHandle == UKE_QTEE_CBO_FS && Ctx->FsBufVa != NULL) {
                    UkeArmDcCivacRange(Ctx->FsBufVa, UKE_QTEE_FS_BUF_BYTES);
                    UkeQteeHandleFsListener(Ctx);
                    UkeArmDcCivacRange(Ctx->FsBufVa, UKE_QTEE_FS_BUF_BYTES);
                }

                if (bo0Off <= UKE_QTEE_WIRE_OUT_BYTES && bo0Sz <= (UKE_QTEE_WIRE_OUT_BYTES - bo0Off)) {
                    RtlZeroMemory(Ctx->WireOutVa + bo0Off, bo0Sz);
                }
                *(UINT32 *)(Ctx->WireOutVa + 20U) = bo0Sz & ~3U;
                if (bo1Off <= UKE_QTEE_WIRE_OUT_BYTES - 4U && bo1Sz >= 4U) {
                    *(UINT32 *)(Ctx->WireOutVa + bo1Off) = 0U; /* listener status OK */
                }
                RtlZeroMemory(Ctx->WireOutVa + 32U, 32U); /* OO[0..3] = NULL */
                cbResult = 0U;
            } else if (cbOp == UKE_MINK_OP_RELEASE || cbOp == 0xFFFEU) {
                cbResult = 0U;
            }

            *(UINT32 *)(Ctx->WireOutVa + 0U) = cbResult;
            UkeArmDcCivacRange(Ctx->WireOutVa, UKE_QTEE_WIRE_OUT_BYTES);

            RtlZeroMemory(&res, sizeof(res));
            UkeArmSmcccSmc(
                UKE_QTEE_SMC64_INVOKE_CB_RSP,
                UKE_QTEE_SMC_PARAM_CB_RSP,
                Ctx->WireOutPa,
                (UINT64)UKE_QTEE_WIRE_OUT_BYTES,
                0ULL,
                0ULL,
                &res
            );
            Ctx->SmcCallCount++;
            Ctx->LastSmcR0 = (INT64)res.R0;
            Ctx->LastSmcR1 = res.R1;
            Ctx->LastSmcR2 = res.R2;
        }
    }

    UkeArmDcCivacRange(Ctx->WireInVa, inLenAligned);
    UkeQteeWriteDiagDword(L"LastInvokeR0", (ULONG)res.R0);
    UkeQteeWriteDiagDword(L"LastInvokeR1", (ULONG)res.R1);
    UkeQteeWriteDiagDword(L"LastInvokeR2", (ULONG)res.R2);

    if (res.R0 != 0ULL) {
        Ctx->LastTzResult = (INT32)res.R0;
        *OutTzResult = (INT32)res.R0;
        return STATUS_UNSUCCESSFUL;
    }

    /* qcom_scm_invoke_smc ABI: R1 in {0,1,2} = invoke complete, R1 == 3 = callback; R2 = Mink result (0=OK) */
    rspType = res.R1;
    tzRes   = (INT32)res.R2;
    Ctx->LastTzResult = tzRes;
    *OutTzResult = tzRes;

    if (rspType > 2ULL || tzRes != 0) {
        return STATUS_UNSUCCESSFUL;
    }

    if (!UkeMinkUnmarshalResponse(Ctx->WireInVa, wireLen, Counts, Args)) {
        /* Local validation failed; keep the actual Mink result for diagnostics. */
        return STATUS_DATA_ERROR;
    }

    return STATUS_SUCCESS;
}

static VOID UkeQteeReleaseObjectLocked(_Inout_ PUKE_QTEE_DEV_CTX Ctx, _In_ INT32 TzHandle)
{
    INT32 tzRes = 0;
    if (TzHandle > 0) {
        (VOID)UkeQteeMinkInvokeLocked(Ctx, (UINT32)TzHandle, UKE_MINK_OP_RELEASE, 0U, NULL, &tzRes);
    }
}

static NTSTATUS UkeQteeEnsureSessionLocked(_Inout_ PUKE_QTEE_DEV_CTX Ctx)
{
    NTSTATUS st;
    INT32 tzRes = 0;

    if (!Ctx->UseShmBridge && Ctx->WireInShmHandle == 0ULL && Ctx->WireInPa != 0ULL) {
        UKE_ARM_SMC_RESULT res;
        RtlZeroMemory(&res, sizeof(res));
        UkeArmSmcccSmc(UKE_QTEE_SMC64_SHMBRIDGE_ENABLE, UKE_QTEE_SMC_PARAM_SHM_ENABLE, 0ULL, 0ULL, 0ULL, 0ULL, &res);
        UkeQteeWriteDiagDword(L"ShmEnableR0", (ULONG)res.R0);
        UkeQteeWriteDiagDword(L"ShmEnableR1", (ULONG)res.R1);

        if (UkeQteeCreateShmBridge(Ctx, Ctx->WireInPa, UKE_QTEE_WIRE_IN_BYTES, &Ctx->WireInShmHandle) &&
            UkeQteeCreateShmBridge(Ctx, Ctx->WireOutPa, UKE_QTEE_WIRE_OUT_BYTES, &Ctx->WireOutShmHandle)) {
            Ctx->UseShmBridge = TRUE;
            (VOID)UkeQteeCreateShmBridge(Ctx, Ctx->TaElfPa, UKE_QTEE_TA_ELF_MAX, &Ctx->TaElfShmHandle);
            if (Ctx->RpmbBufPa != 0ULL) {
                (VOID)UkeQteeCreateShmBridge(Ctx, Ctx->RpmbBufPa, UKE_QTEE_RPMB_BUF_BYTES, &Ctx->RpmbBufShmHandle);
            }
            if (Ctx->FsBufPa != 0ULL) {
                (VOID)UkeQteeCreateShmBridge(Ctx, Ctx->FsBufPa, UKE_QTEE_FS_BUF_BYTES, &Ctx->FsBufShmHandle);
            }
        } else {
            Ctx->UseShmBridge = FALSE;
        }
        UkeQteeWriteDiagDword(L"UseShmBridge", Ctx->UseShmBridge ? 1U : 0U);
    }

    if (!Ctx->ClientEnvReady) {
        UINT8 cbor[32];
        UINT32 cborLen;
        LARGE_INTEGER sysTime;
        UINT64 epochMs = 1796475290000ULL;
        UKE_MINK_ARG args[2];

        KeQuerySystemTimePrecise(&sysTime);
        if (sysTime.QuadPart > 116444736000000000LL) {
            epochMs = (UINT64)((sysTime.QuadPart - 116444736000000000LL) / 10000LL);
        }
        cborLen = UkeMinkBuildClientCredsCbor(epochMs, cbor, sizeof(cbor));
        RtlZeroMemory(args, sizeof(args));
        args[0].Ptr  = cbor;
        args[0].Size = cborLen;
        args[1].IsObj = 1U;

        st = UkeQteeMinkInvokeLocked(
            Ctx,
            UKE_MINK_ROOT_ENV_HANDLE,
            UKE_MINK_CLIENT_ENV_OP_REG_CLIENT,
            UKE_MINK_COUNTS(1, 0, 0, 1),
            args,
            &tzRes
        );
        UkeQteeWriteDiagDword(L"RegClientTzRes", (ULONG)tzRes);
        if (!NT_SUCCESS(st) || args[1].Handle <= 0) {
            return STATUS_UNSUCCESSFUL;
        }
        Ctx->ClientEnvHandle = args[1].Handle;
        Ctx->ClientEnvReady = TRUE;
        UkeQteeWriteDiagDword(L"ClientEnvHandle", (ULONG)Ctx->ClientEnvHandle);
    }

    if (!Ctx->AppLoaderReady) {
        UINT32 uid = UKE_MINK_UID_QSEECOM_COMPAT_LDR;
        UKE_MINK_ARG args[2];

        RtlZeroMemory(args, sizeof(args));
        args[0].Ptr  = &uid;
        args[0].Size = sizeof(uid);
        args[1].IsObj = 1U;

        st = UkeQteeMinkInvokeLocked(
            Ctx,
            (UINT32)Ctx->ClientEnvHandle,
            UKE_MINK_CLIENT_ENV_OP_OPEN,
            UKE_MINK_COUNTS(1, 0, 0, 1),
            args,
            &tzRes
        );
        UkeQteeWriteDiagDword(L"OpenAppLoaderTzRes", (ULONG)tzRes);
        if (!NT_SUCCESS(st) || args[1].Handle <= 0) {
            return STATUS_UNSUCCESSFUL;
        }
        Ctx->AppLoaderHandle = args[1].Handle;
        Ctx->AppLoaderReady = TRUE;
        UkeQteeWriteDiagDword(L"AppLoaderHandle", (ULONG)Ctx->AppLoaderHandle);
    }

    if (!Ctx->ListenersReady) {
        UINT32 uid = UKE_MINK_UID_REG_LISTENER_CBO;
        UKE_MINK_ARG openArgs[2];
        UKE_MINK_ARG regArgs[3];
        INT32 regTz = -1;
        UINT32 lid;

        /* 1. Open dedicated CRegisterListenerCBO (UID 0x57) for RPMB_SERVICE (0x2000) */
        if (Ctx->RpmbBufVa != NULL) {
            RtlZeroMemory(openArgs, sizeof(openArgs));
            openArgs[0].Ptr   = &uid;
            openArgs[0].Size  = sizeof(uid);
            openArgs[1].IsObj = 1U;
            st = UkeQteeMinkInvokeLocked(
                Ctx,
                (UINT32)Ctx->ClientEnvHandle,
                UKE_MINK_CLIENT_ENV_OP_OPEN,
                UKE_MINK_COUNTS(1, 0, 0, 1),
                openArgs,
                &regTz
            );
            UkeQteeWriteDiagDword(L"OpenRegListenerTzRes", (ULONG)regTz);
            if (NT_SUCCESS(st) && openArgs[1].Handle > 0) {
                Ctx->RegRpmbHandle = openArgs[1].Handle;
                UkeQteeWriteDiagDword(L"RegRpmbHandle", (ULONG)Ctx->RegRpmbHandle);

                lid = UKE_QTEE_LISTENER_RPMB;
                RtlZeroMemory(regArgs, sizeof(regArgs));
                regArgs[0].Ptr    = &lid;
                regArgs[0].Size   = sizeof(lid);
                regArgs[1].IsObj  = 1U;
                regArgs[1].Handle = (INT32)UKE_QTEE_CBO_RPMB;
                regArgs[2].IsObj  = 1U;
                regArgs[2].Handle = (INT32)UKE_QTEE_MEM_OBJ_RPMB;
                regTz = -1;
                (VOID)UkeQteeMinkInvokeLocked(
                    Ctx,
                    (UINT32)Ctx->RegRpmbHandle,
                    UKE_MINK_REG_LISTENER_OP_REG,
                    UKE_MINK_COUNTS(1, 0, 2, 0),
                    regArgs,
                    &regTz
                );
                UkeQteeWriteDiagDword(L"RegRpmbTzRes", (ULONG)regTz);

                if (regTz == -99) {
                    /*
                     * Listener 0x2000 is still held by a stale UEFI/ScmDxe registration.
                     * Deregister via TZ_OS_DEREGISTER_LISTENER_ID (0x72000202 / 0x32000202)
                     * and retry Mink CRegisterListenerCBO registration.
                     */
                    UKE_ARM_SMC_RESULT dres;
                    RtlZeroMemory(&dres, sizeof(dres));
                    UkeArmSmcccSmc(
                        UKE_QTEE_SMC64_DEREGISTER_LISTENER,
                        UKE_QTEE_SMC_PARAM_DEREG_LISTENER,
                        (UINT64)UKE_QTEE_LISTENER_RPMB,
                        0ULL, 0ULL, 0ULL,
                        &dres
                    );
                    if (dres.R0 != 0ULL) {
                        RtlZeroMemory(&dres, sizeof(dres));
                        UkeArmSmcccSmc(
                            UKE_QTEE_SMC32_DEREGISTER_LISTENER,
                            UKE_QTEE_SMC_PARAM_DEREG_LISTENER,
                            (UINT64)UKE_QTEE_LISTENER_RPMB,
                            0ULL, 0ULL, 0ULL,
                            &dres
                        );
                    }
                    UkeQteeWriteDiagDword(L"DeregRpmbR0", (ULONG)dres.R0);
                    UkeQteeWriteDiagDword(L"DeregRpmbR1", (ULONG)dres.R1);
                    UkeQteeWriteDiagDword(L"DeregRpmbR2", (ULONG)dres.R2);

                    regTz = -1;
                    (VOID)UkeQteeMinkInvokeLocked(
                        Ctx,
                        (UINT32)Ctx->RegRpmbHandle,
                        UKE_MINK_REG_LISTENER_OP_REG,
                        UKE_MINK_COUNTS(1, 0, 2, 0),
                        regArgs,
                        &regTz
                    );
                    UkeQteeWriteDiagDword(L"RegRpmbRetryTzRes", (ULONG)regTz);
                }
            }
        }

        /* 2. Open dedicated CRegisterListenerCBO (UID 0x57) for FILE_SERVICE (0x000A) */
        if (Ctx->FsBufVa != NULL && Ctx->MemFs != NULL) {
            RtlZeroMemory(openArgs, sizeof(openArgs));
            openArgs[0].Ptr   = &uid;
            openArgs[0].Size  = sizeof(uid);
            openArgs[1].IsObj = 1U;
            regTz = -1;
            st = UkeQteeMinkInvokeLocked(
                Ctx,
                (UINT32)Ctx->ClientEnvHandle,
                UKE_MINK_CLIENT_ENV_OP_OPEN,
                UKE_MINK_COUNTS(1, 0, 0, 1),
                openArgs,
                &regTz
            );
            if (NT_SUCCESS(st) && openArgs[1].Handle > 0) {
                Ctx->RegFsHandle = openArgs[1].Handle;
                UkeQteeWriteDiagDword(L"RegFsHandle", (ULONG)Ctx->RegFsHandle);

                lid = UKE_QTEE_LISTENER_FS;
                RtlZeroMemory(regArgs, sizeof(regArgs));
                regArgs[0].Ptr    = &lid;
                regArgs[0].Size   = sizeof(lid);
                regArgs[1].IsObj  = 1U;
                regArgs[1].Handle = (INT32)UKE_QTEE_CBO_FS;
                regArgs[2].IsObj  = 1U;
                regArgs[2].Handle = (INT32)UKE_QTEE_MEM_OBJ_FS;
                regTz = -1;
                (VOID)UkeQteeMinkInvokeLocked(
                    Ctx,
                    (UINT32)Ctx->RegFsHandle,
                    UKE_MINK_REG_LISTENER_OP_REG,
                    UKE_MINK_COUNTS(1, 0, 2, 0),
                    regArgs,
                    &regTz
                );
                UkeQteeWriteDiagDword(L"RegFsTzRes", (ULONG)regTz);
            }
        }
        Ctx->ListenersReady = TRUE;
    }

    return STATUS_SUCCESS;
}

static SIZE_T UkeQteeStrLenBounded(_In_z_ const char *s, _In_ SIZE_T maxLen)
{
    SIZE_T n = 0U;
    while (n < maxLen && s[n] != '\0') {
        n++;
    }
    return n;
}

static BOOLEAN UkeQteeStrEqual(_In_z_ const char *a, _In_z_ const char *b)
{
    SIZE_T i;
    for (i = 0U; i < UKE_QTEE_TA_NAME_MAX; ++i) {
        if (a[i] != b[i]) {
            return FALSE;
        }
        if (a[i] == '\0') {
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS UkeQteeReadTaFile(
    _In_z_ const char *AppName,
    _Out_writes_bytes_to_(BufCap, *OutBytes) UINT8 *Buf,
    _In_ ULONG BufCap,
    _Out_ ULONG *OutBytes
)
{
    WCHAR fullPath[256];
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    HANDLE hFile = NULL;
    NTSTATUS st;
    ULONG pos = 0U;
    SIZE_T i;
    SIZE_T nameLen;

    *OutBytes = 0U;
    while (UKE_QTEE_FW_DIR_W[pos] != L'\0' && pos < 200U) {
        fullPath[pos] = UKE_QTEE_FW_DIR_W[pos];
        pos++;
    }
    nameLen = UkeQteeStrLenBounded(AppName, UKE_QTEE_TA_NAME_MAX - 1U);
    if (nameLen == 0U || (pos + nameLen + 5U) >= 255U) {
        return STATUS_INVALID_PARAMETER;
    }
    for (i = 0U; i < nameLen; ++i) {
        char c = AppName[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return STATUS_INVALID_PARAMETER;
        }
        fullPath[pos++] = (WCHAR)(UCHAR)c;
    }
    fullPath[pos++] = L'.';
    fullPath[pos++] = L'm';
    fullPath[pos++] = L'b';
    fullPath[pos++] = L'n';
    fullPath[pos]   = L'\0';

    RtlInitUnicodeString(&uPath, fullPath);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
                      NULL, 0U);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0LL || (UINT64)fsi.EndOfFile.QuadPart > (UINT64)BufCap) {
        ZwClose(hFile);
        return STATUS_BUFFER_TOO_SMALL;
    }

    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, Buf, (ULONG)fsi.EndOfFile.QuadPart, NULL, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    *OutBytes = (ULONG)iosb.Information;
    return STATUS_SUCCESS;
}

static PUKE_QTEE_TA_SLOT UkeQteeFindTaSlotLocked(_Inout_ PUKE_QTEE_DEV_CTX Ctx, _In_z_ const char *AppName)
{
    ULONG i;
    for (i = 0U; i < UKE_QTEE_MAX_LOADED_TAS; ++i) {
        if (Ctx->TaSlots[i].Active && UkeQteeStrEqual(Ctx->TaSlots[i].Name, AppName)) {
            return &Ctx->TaSlots[i];
        }
    }
    return NULL;
}

static NTSTATUS UkeQteeEnsureTaLoadedLocked(
    _Inout_ PUKE_QTEE_DEV_CTX Ctx,
    _In_z_ const char *AppName,
    _Outptr_ PUKE_QTEE_TA_SLOT *OutSlot
)
{
    PUKE_QTEE_TA_SLOT slot;
    NTSTATUS st;
    SIZE_T nameLen;
    UINT32 appArch = 2U; /* default 64-bit */
    INT32 tzRes = 0;
    UKE_MINK_ARG args[3];
    ULONG i;

    *OutSlot = NULL;
    slot = UkeQteeFindTaSlotLocked(Ctx, AppName);
    if (slot != NULL) {
        *OutSlot = slot;
        return STATUS_SUCCESS;
    }

    st = UkeQteeEnsureSessionLocked(Ctx);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    nameLen = UkeQteeStrLenBounded(AppName, UKE_QTEE_TA_NAME_MAX - 1U);
    if (nameLen == 0U) {
        return STATUS_INVALID_PARAMETER;
    }

    /* 1. Try lookupTA first (succeeds immediately if TA is already loaded in QTEE) */
    RtlZeroMemory(args, sizeof(args));
    args[0].Ptr   = (PVOID)AppName;
    args[0].Size  = (UINT32)nameLen;
    args[1].Ptr   = &appArch;
    args[1].Size  = sizeof(appArch);
    args[2].IsObj = 1U;

    st = UkeQteeMinkInvokeLocked(
        Ctx,
        (UINT32)Ctx->AppLoaderHandle,
        UKE_MINK_QSEECOM_LDR_OP_LOOKUP_TA,
        UKE_MINK_COUNTS(1, 1, 0, 1),
        args,
        &tzRes
    );
    UkeQteeWriteDiagDword(L"LookupTaTzRes", (ULONG)tzRes);
    UkeQteeWriteDiagDword(L"LookupTaArch", appArch);

    /* 2. If not loaded yet, read \SystemRoot\System32\drivers\uke_qtee\<AppName>.mbn into
     *    SHMBridge-registered TaElfVa and call CQSEEComCompatAppLoader_OP_loadFromRegion (op=0, counts=0x1101). */
    INT32 controllerHandle = 0;
    if (!NT_SUCCESS(st) || args[2].Handle <= 0) {
        ULONG elfBytes = 0U;
        if (Ctx->TaElfVa == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(Ctx->TaElfVa, UKE_QTEE_TA_ELF_MAX);
        st = UkeQteeReadTaFile(AppName, Ctx->TaElfVa, UKE_QTEE_TA_ELF_MAX, &elfBytes);
        UkeQteeWriteDiagDword(L"ReadTaFileStatus", (ULONG)st);
        UkeQteeWriteDiagDword(L"ReadTaFileBytes", elfBytes);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (elfBytes < 64U) {
            return STATUS_INVALID_IMAGE_FORMAT;
        }
        appArch = (Ctx->TaElfVa[4] == 2U) ? 2U : 1U;
        Ctx->TaElfActiveBytes = (UINT64)((elfBytes + 0xFFFU) & ~0xFFFU);
        UkeArmDcCivacRange(Ctx->TaElfVa, (SIZE_T)Ctx->TaElfActiveBytes);

        /* CQSEEComCompatAppLoader_OP_loadFromRegion (op=0, counts=0x1101: BI[0]=appName, OI[0]=MemObj, OO[0]=IQSEEComCompat) */
        RtlZeroMemory(args, sizeof(args));
        args[0].Ptr    = (PVOID)AppName;
        args[0].Size   = (UINT32)nameLen;
        args[1].IsObj  = 1U;
        args[1].Handle = (INT32)UKE_QTEE_MEM_OBJ_HANDLE;
        args[2].IsObj  = 1U;

        st = UkeQteeMinkInvokeLocked(
            Ctx,
            (UINT32)Ctx->AppLoaderHandle,
            UKE_MINK_QSEECOM_LDR_OP_LOAD_REG,
            UKE_MINK_COUNTS(1, 0, 1, 1),
            args,
            &tzRes
        );
        UkeQteeWriteDiagDword(L"LoadRegTzRes", (ULONG)tzRes);
        UkeQteeWriteDiagDword(L"LoadRegHandle", (ULONG)args[2].Handle);
        UkeQteeWriteDiagDword(L"CallbackCount", Ctx->CallbackCount);
    }

    if (!NT_SUCCESS(st) || args[2].Handle <= 0) {
        if (controllerHandle > 0) {
            UkeQteeReleaseObjectLocked(Ctx, controllerHandle);
        }
        return STATUS_UNSUCCESSFUL;
    }

    for (i = 0U; i < UKE_QTEE_MAX_LOADED_TAS; ++i) {
        if (!Ctx->TaSlots[i].Active) {
            slot = &Ctx->TaSlots[i];
            RtlZeroMemory(slot, sizeof(*slot));
            slot->Active           = TRUE;
            slot->Is64Bit          = (appArch == 2U) ? TRUE : FALSE;
            slot->TzHandle         = args[2].Handle;
            slot->ControllerHandle = controllerHandle;
            RtlCopyMemory(slot->Name, AppName, nameLen);
            slot->Name[nameLen] = '\0';
            *OutSlot = slot;
            return STATUS_SUCCESS;
        }
    }

    if (controllerHandle > 0) {
        UkeQteeReleaseObjectLocked(Ctx, controllerHandle);
    }

    UkeQteeReleaseObjectLocked(Ctx, args[2].Handle);
    return STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS UkeQteeSendTaCmdLocked(
    _Inout_ PUKE_QTEE_DEV_CTX Ctx,
    _In_z_ const char *AppName,
    _In_reads_bytes_(ReqLen) const VOID *ReqBuf,
    _In_ ULONG ReqLen,
    _Out_writes_bytes_to_(RspCap, *OutRspLen) VOID *RspBuf,
    _In_ ULONG RspCap,
    _Out_opt_ ULONG *OutRspLen,
    _Out_opt_ INT32 *OutTzResult
)
{
    PUKE_QTEE_TA_SLOT slot = NULL;
    NTSTATUS st;
    UINT32 is64Flag;
    UKE_MINK_ARG args[10];
    INT32 tzRes = -1;

    if (OutRspLen != NULL) {
        *OutRspLen = 0U;
    }
    if (OutTzResult != NULL) {
        *OutTzResult = -1;
    }
    if (ReqBuf == NULL || ReqLen == 0U || ReqLen > UKE_QTEE_MAX_TA_PAYLOAD ||
        RspBuf == NULL || RspCap == 0U || RspCap > UKE_QTEE_MAX_TA_PAYLOAD) {
        return STATUS_INVALID_PARAMETER;
    }

    st = UkeQteeEnsureTaLoadedLocked(Ctx, AppName, &slot);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    if (slot == NULL) {
        return STATUS_DATA_ERROR;
    }

    /*
     * IQSEEComCompat_OP_sendRequest (op=0, counts=0x424: nBI=4, nBO=2, nOI=4, nOO=0):
     *   BI[0]=reqBuf, BI[1]=rspBuf(pre-init), BI[2]=empty, BI[3]=is64Bit(4B)
     *   BO[0]=reqOut, BO[1]=rspOut
     *   OI[0..3]=NULL
     */
    is64Flag = slot->Is64Bit ? 1U : 0U;
    RtlZeroMemory(args, sizeof(args));
    args[0].Ptr  = (PVOID)ReqBuf;
    args[0].Size = ReqLen;
    args[1].Ptr  = RspBuf;
    args[1].Size = RspCap;
    args[2].Ptr  = NULL;
    args[2].Size = 0U;
    args[3].Ptr  = &is64Flag;
    args[3].Size = sizeof(is64Flag);
    args[4].Ptr  = NULL; /* req echo not needed */
    args[4].Size = ReqLen;
    args[5].Ptr  = RspBuf;
    args[5].Size = RspCap;

    st = UkeQteeMinkInvokeLocked(
        Ctx,
        (UINT32)slot->TzHandle,
        UKE_MINK_QSEECOM_OP_SEND_REQ,
        UKE_MINK_COUNTS(4, 2, 4, 0),
        args,
        &tzRes
    );
    if (OutTzResult != NULL) {
        *OutTzResult = tzRes;
    }
    if (NT_SUCCESS(st) && OutRspLen != NULL) {
        *OutRspLen = args[5].Size; /* Unmarshal validated this against RspCap. */
    }
    return st;
}

/* ==================== Public Interface Callbacks ==================== */

static NTSTATUS QteeIfEnsureTaLoaded(_In_ PVOID Context, _In_z_ const char *AppName)
{
    PUKE_QTEE_DEV_CTX ctx = (PUKE_QTEE_DEV_CTX)Context;
    PUKE_QTEE_TA_SLOT slot = NULL;
    NTSTATUS st;

    if (ctx == NULL || AppName == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ExAcquireRundownProtection(&ctx->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
    st = UkeQteeEnsureTaLoadedLocked(ctx, AppName, &slot);
    KeReleaseMutex(&ctx->SmcLock, FALSE);
    ExReleaseRundownProtection(&ctx->HwRundown);
    return st;
}

static NTSTATUS QteeIfSendTaCmd(
    _In_ PVOID Context,
    _In_z_ const char *AppName,
    _In_reads_bytes_(ReqLen) const VOID *ReqBuf,
    _In_ ULONG ReqLen,
    _Out_writes_bytes_to_(RspCap, *OutRspLen) VOID *RspBuf,
    _In_ ULONG RspCap,
    _Out_opt_ ULONG *OutRspLen,
    _Out_opt_ INT32 *OutTzResult
)
{
    PUKE_QTEE_DEV_CTX ctx = (PUKE_QTEE_DEV_CTX)Context;
    NTSTATUS st;

    if (ctx == NULL || AppName == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ExAcquireRundownProtection(&ctx->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
    st = UkeQteeSendTaCmdLocked(ctx, AppName, ReqBuf, ReqLen, RspBuf, RspCap, OutRspLen, OutTzResult);
    KeReleaseMutex(&ctx->SmcLock, FALSE);
    ExReleaseRundownProtection(&ctx->HwRundown);
    return st;
}

static VOID QteeFillStatusLocked(_In_ PUKE_QTEE_DEV_CTX Ctx, _Out_ UKE_QTEE_STATUS_INFO *OutStatus)
{
    ULONG i, loaded = 0U;
    BOOLEAN devAuthLoaded = FALSE;

    RtlZeroMemory(OutStatus, sizeof(*OutStatus));
    OutStatus->Version = UKE_QTEE_INTERFACE_VERSION;
    if (Ctx->WireInVa != NULL && Ctx->WireOutVa != NULL) {
        OutStatus->Flags |= 1U;
    }
    if (Ctx->UseShmBridge) {
        OutStatus->Flags |= 2U;
    }
    if (Ctx->ClientEnvReady) {
        OutStatus->Flags |= 4U;
    }
    if (Ctx->AppLoaderReady) {
        OutStatus->Flags |= 8U;
    }
    for (i = 0U; i < UKE_QTEE_MAX_LOADED_TAS; ++i) {
        if (Ctx->TaSlots[i].Active) {
            loaded++;
            if (UkeQteeStrEqual(Ctx->TaSlots[i].Name, UKE_DEVAUTH_TA_NAME)) {
                devAuthLoaded = TRUE;
            }
        }
    }
    OutStatus->LoadedTaCount     = loaded;
    OutStatus->SmcCallCount      = Ctx->SmcCallCount;
    OutStatus->LastTzResult      = Ctx->LastTzResult;
    OutStatus->DevAuthLoaded     = devAuthLoaded ? 1U : 0U;
    OutStatus->DevAuthKeyVersion = Ctx->DevAuthKeyVersion;
}

static NTSTATUS QteeIfGetStatus(_In_ PVOID Context, _Out_ UKE_QTEE_STATUS_INFO *OutStatus)
{
    PUKE_QTEE_DEV_CTX ctx = (PUKE_QTEE_DEV_CTX)Context;

    if (ctx == NULL || OutStatus == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!ExAcquireRundownProtection(&ctx->HwRundown)) {
        return STATUS_DEVICE_NOT_READY;
    }
    KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
    QteeFillStatusLocked(ctx, OutStatus);
    KeReleaseMutex(&ctx->SmcLock, FALSE);
    ExReleaseRundownProtection(&ctx->HwRundown);
    return STATUS_SUCCESS;
}

static VOID QteeIfReference(_In_ PVOID Context)
{
    PUKE_QTEE_DEV_CTX ctx = (PUKE_QTEE_DEV_CTX)Context;
    if (ctx != NULL && ctx->Device != NULL) {
        WdfObjectReference(ctx->Device);
    }
}

static VOID QteeIfDereference(_In_ PVOID Context)
{
    PUKE_QTEE_DEV_CTX ctx = (PUKE_QTEE_DEV_CTX)Context;
    if (ctx != NULL && ctx->Device != NULL) {
        WdfObjectDereference(ctx->Device);
    }
}

/* ==================== IOCTL Dispatch ==================== */

static VOID EvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_QTEE_DEV_CTX ctx = UkeQteeGetCtx(device);
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    SIZE_T bytesOut = 0U;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    if (!ExAcquireRundownProtection(&ctx->HwRundown)) {
        WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_NOT_READY, 0);
        return;
    }

    if (IoControlCode == IOCTL_UKE_QTEE_GET_STATUS) {
        UKE_QTEE_STATUS_INFO *outBuf = NULL;
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*outBuf), (PVOID *)&outBuf, NULL);
        if (NT_SUCCESS(st)) {
            KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
            QteeFillStatusLocked(ctx, outBuf);
            KeReleaseMutex(&ctx->SmcLock, FALSE);
            bytesOut = sizeof(*outBuf);
        }
    } else if (IoControlCode == IOCTL_UKE_QTEE_LOAD_TA) {
        UKE_QTEE_LOAD_TA_REQ *inBuf = NULL;
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(*inBuf), (PVOID *)&inBuf, NULL);
        if (NT_SUCCESS(st)) {
            char nameBuf[UKE_QTEE_TA_NAME_MAX];
            PUKE_QTEE_TA_SLOT slot = NULL;
            RtlCopyMemory(nameBuf, inBuf->AppName, sizeof(nameBuf));
            nameBuf[UKE_QTEE_TA_NAME_MAX - 1U] = '\0';
            KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
            st = UkeQteeEnsureTaLoadedLocked(ctx, nameBuf, &slot);
            KeReleaseMutex(&ctx->SmcLock, FALSE);
        }
    } else if (IoControlCode == IOCTL_UKE_QTEE_SEND_TA_CMD) {
        UKE_QTEE_TA_CMD_REQ *inBuf = NULL;
        UKE_QTEE_TA_CMD_RSP *outBuf = NULL;
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(*inBuf), (PVOID *)&inBuf, NULL);
        if (NT_SUCCESS(st)) {
            st = WdfRequestRetrieveOutputBuffer(Request, sizeof(*outBuf), (PVOID *)&outBuf, NULL);
        }
        if (NT_SUCCESS(st)) {
            char nameBuf[UKE_QTEE_TA_NAME_MAX];
            ULONG reqLen = inBuf->ReqLen;
            ULONG rspCap = inBuf->RspCap;
            ULONG rspLen = 0U;
            INT32 tzRes = -1;
            UINT8 *reqCopy = NULL;

            if (reqLen == 0U || reqLen > UKE_QTEE_MAX_TA_PAYLOAD ||
                rspCap == 0U || rspCap > UKE_QTEE_MAX_TA_PAYLOAD) {
                st = STATUS_INVALID_PARAMETER;
            } else {
                reqCopy = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, reqLen, UKE_QTEE_POOL_TAG);
                if (reqCopy == NULL) {
                    st = STATUS_INSUFFICIENT_RESOURCES;
                }
            }
            if (NT_SUCCESS(st)) {
                UkeQteePrepareBufferedCommand(inBuf, outBuf, nameBuf, reqCopy, reqLen);
                /* DevAuth TA expects rsp.data_len (offset 4) pre-seeded to max output capacity (0x1000). */
                if (UkeQteeStrEqual(nameBuf, UKE_DEVAUTH_TA_NAME) && rspCap >= UKE_DEVAUTH_BUF_BYTES) {
                    outBuf->RspData[4] = 0x00U;
                    outBuf->RspData[5] = 0x10U;
                }

                KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
                st = UkeQteeSendTaCmdLocked(
                    ctx,
                    nameBuf,
                    reqCopy,
                    reqLen,
                    outBuf->RspData,
                    rspCap,
                    &rspLen,
                    &tzRes
                );
                KeReleaseMutex(&ctx->SmcLock, FALSE);
                ExFreePoolWithTag(reqCopy, UKE_QTEE_POOL_TAG);
                outBuf->TzResult = tzRes;
                outBuf->RspLen   = rspLen;
                if (NT_SUCCESS(st)) {
                    bytesOut = FIELD_OFFSET(UKE_QTEE_TA_CMD_RSP, RspData) + rspLen;
                }
            }
        }
    }

    ExReleaseRundownProtection(&ctx->HwRundown);
    WdfRequestCompleteWithInformation(Request, st, bytesOut);
}

/* ==================== PnP Lifecycle ==================== */

static NTSTATUS EvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_QTEE_DEV_CTX ctx = UkeQteeGetCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    /*
     * Boot-safety invariant: NEVER issue TrustZone SMCInvoke calls or read TA
     * binaries synchronously inside EvtPrepareHardware. Allocate DMA buffers
     * only and initialize SHMBridge/ClientEnv/AppLoader lazily on first IOCTL
     * or kernel-interface call after Windows completes PnP boot.
     */
    ctx->WireInVa  = UkeQteeAllocContiguous(UKE_QTEE_WIRE_IN_BYTES, &ctx->WireInPa);
    ctx->WireOutVa = UkeQteeAllocContiguous(UKE_QTEE_WIRE_OUT_BYTES, &ctx->WireOutPa);
    ctx->TaElfVa   = UkeQteeAllocContiguous(UKE_QTEE_TA_ELF_MAX, &ctx->TaElfPa);
    ctx->RpmbBufVa = UkeQteeAllocContiguous(UKE_QTEE_RPMB_BUF_BYTES, &ctx->RpmbBufPa);
    ctx->FsBufVa   = UkeQteeAllocContiguous(UKE_QTEE_FS_BUF_BYTES, &ctx->FsBufPa);
    ctx->MemFs     = (UKE_QTEE_MEMFS *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(UKE_QTEE_MEMFS), UKE_QTEE_POOL_TAG);
    if (ctx->WireInVa == NULL || ctx->WireOutVa == NULL || ctx->TaElfVa == NULL ||
        ctx->RpmbBufVa == NULL || ctx->FsBufVa == NULL || ctx->MemFs == NULL) {
        UkeQteeWriteDiagDword(L"QteeReady", 0U);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(ctx->MemFs, sizeof(UKE_QTEE_MEMFS));
    ExReInitializeRundownProtection(&ctx->HwRundown);

    UkeQteeWriteDiagDword(L"QteeReady", 1U);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_QTEE_DEV_CTX ctx = UkeQteeGetCtx(Device);
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ExWaitForRundownProtectionRelease(&ctx->HwRundown);

    KeWaitForSingleObject(&ctx->SmcLock, Executive, KernelMode, FALSE, NULL);
    for (i = 0U; i < UKE_QTEE_MAX_LOADED_TAS; ++i) {
        if (ctx->TaSlots[i].Active) {
            INT32 unloadTz = 0;
            (VOID)UkeQteeMinkInvokeLocked(ctx, (UINT32)ctx->TaSlots[i].TzHandle, UKE_MINK_QSEECOM_OP_UNLOAD, 0U, NULL, &unloadTz);
            UkeQteeReleaseObjectLocked(ctx, ctx->TaSlots[i].TzHandle);
            if (ctx->TaSlots[i].ControllerHandle > 0) {
                UkeQteeReleaseObjectLocked(ctx, ctx->TaSlots[i].ControllerHandle);
                ctx->TaSlots[i].ControllerHandle = 0;
            }
            ctx->TaSlots[i].Active = FALSE;
            ctx->TaSlots[i].TzHandle = 0;
        }
    }
    if (ctx->RegFsHandle > 0) {
        UkeQteeReleaseObjectLocked(ctx, ctx->RegFsHandle);
        ctx->RegFsHandle = 0;
    }
    if (ctx->RegRpmbHandle > 0) {
        UkeQteeReleaseObjectLocked(ctx, ctx->RegRpmbHandle);
        ctx->RegRpmbHandle = 0;
    }
    ctx->ListenersReady = FALSE;
    if (ctx->GenericLoaderHandle > 0) {
        UkeQteeReleaseObjectLocked(ctx, ctx->GenericLoaderHandle);
        ctx->GenericLoaderHandle = 0;
    }
    if (ctx->AppLoaderReady) {
        UkeQteeReleaseObjectLocked(ctx, ctx->AppLoaderHandle);
        ctx->AppLoaderHandle = 0;
        ctx->AppLoaderReady = FALSE;
    }
    if (ctx->ClientEnvReady) {
        UkeQteeReleaseObjectLocked(ctx, ctx->ClientEnvHandle);
        ctx->ClientEnvHandle = 0;
        ctx->ClientEnvReady = FALSE;
    }

    UkeQteeDeleteShmBridge(ctx->FsBufShmHandle);
    UkeQteeDeleteShmBridge(ctx->RpmbBufShmHandle);
    UkeQteeDeleteShmBridge(ctx->TaElfShmHandle);
    UkeQteeDeleteShmBridge(ctx->WireOutShmHandle);
    UkeQteeDeleteShmBridge(ctx->WireInShmHandle);
    ctx->FsBufShmHandle = 0ULL;
    ctx->RpmbBufShmHandle = 0ULL;
    ctx->TaElfShmHandle = 0ULL;
    ctx->WireOutShmHandle = 0ULL;
    ctx->WireInShmHandle = 0ULL;

    if (ctx->MemFs != NULL) {
        ExFreePoolWithTag(ctx->MemFs, UKE_QTEE_POOL_TAG);
        ctx->MemFs = NULL;
    }
    if (ctx->FsBufVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(ctx->FsBufVa, UKE_QTEE_FS_BUF_BYTES, MmCached);
        ctx->FsBufVa = NULL;
    }
    if (ctx->RpmbBufVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(ctx->RpmbBufVa, UKE_QTEE_RPMB_BUF_BYTES, MmCached);
        ctx->RpmbBufVa = NULL;
    }
    if (ctx->TaElfVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(ctx->TaElfVa, UKE_QTEE_TA_ELF_MAX, MmCached);
        ctx->TaElfVa = NULL;
    }
    if (ctx->WireOutVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(ctx->WireOutVa, UKE_QTEE_WIRE_OUT_BYTES, MmCached);
        ctx->WireOutVa = NULL;
    }
    if (ctx->WireInVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(ctx->WireInVa, UKE_QTEE_WIRE_IN_BYTES, MmCached);
        ctx->WireInVa = NULL;
    }
    KeReleaseMutex(&ctx->SmcLock, FALSE);
    UkeQteeWriteDiagDword(L"QteeReady", 0U);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDF_QUERY_INTERFACE_CONFIG qiCfg;
    UKE_QTEE_INTERFACE qteeIf;
    UNICODE_STRING devName;
    UNICODE_STRING symLink;
    UNICODE_STRING sddl;
    WDFDEVICE device;
    PUKE_QTEE_DEV_CTX ctx;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Driver);

    RtlInitUnicodeString(&devName, UKE_QTEE_DEVICE_NAME_W);
    st = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    RtlInitUnicodeString(&sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    st = WdfDeviceInitAssignSDDLString(DeviceInit, &sddl);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_QTEE_DEV_CTX);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;

    st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    ctx = UkeQteeGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    KeInitializeMutex(&ctx->SmcLock, 0U);
    ExInitializeRundownProtection(&ctx->HwRundown);
    ExRundownCompleted(&ctx->HwRundown);

    RtlInitUnicodeString(&symLink, UKE_QTEE_DOS_NAME_W);
    (VOID)WdfDeviceCreateSymbolicLink(device, &symLink);

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    st = WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    RtlZeroMemory(&qteeIf, sizeof(qteeIf));
    qteeIf.InterfaceHeader.Size                 = (USHORT)sizeof(qteeIf);
    qteeIf.InterfaceHeader.Version              = (USHORT)UKE_QTEE_INTERFACE_VERSION;
    qteeIf.InterfaceHeader.Context              = ctx;
    qteeIf.InterfaceHeader.InterfaceReference   = QteeIfReference;
    qteeIf.InterfaceHeader.InterfaceDereference = QteeIfDereference;
    qteeIf.EnsureTaLoaded                       = QteeIfEnsureTaLoaded;
    qteeIf.SendTaCmd                            = QteeIfSendTaCmd;
    qteeIf.GetStatus                            = QteeIfGetStatus;

    WDF_QUERY_INTERFACE_CONFIG_INIT(&qiCfg, (PINTERFACE)&qteeIf, &GUID_UKE_QTEE_INTERFACE, NULL);
    st = WdfDeviceAddQueryInterface(device, &qiCfg);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    return WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_QTEE, NULL);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
