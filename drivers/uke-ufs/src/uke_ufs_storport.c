// SPDX-License-Identifier: MIT
#include "uke_ufs.h"
#include <ntddscsi.h>

ULONG DriverEntry(_In_ PVOID DriverObject, _In_ PVOID RegistryPath);
HW_FIND_ADAPTER UkeUfsFindAdapter;
HW_INITIALIZE UkeUfsHwInitialize;
HW_PASSIVE_INITIALIZE_ROUTINE UkeUfsPassiveInitialize;
HW_BUILDIO UkeUfsBuildIo;
HW_STARTIO UkeUfsStartIo;
HW_INTERRUPT UkeUfsInterrupt;
HW_RESET_BUS UkeUfsResetBus;
HW_ADAPTER_CONTROL UkeUfsAdapterControl;

static BOOLEAN UkeUfsMapRange(
    _In_ PUKE_UFS_EXTENSION Ext,
    _Inout_ PPORT_CONFIGURATION_INFORMATION ConfigInfo
) {
    ULONG i;
    ULONG count = ConfigInfo->NumberOfAccessRanges;
    if (ConfigInfo->AccessRanges == NULL) {
        return FALSE;
    }
    for (i = 0; i < count; ++i) {
        ACCESS_RANGE r = (*ConfigInfo->AccessRanges)[i];
        if (r.RangeInMemory && r.RangeLength >= UFS_SM7675_BAR_MIN_LEN && r.RangeStart.QuadPart != 0) {
            PVOID mapped = StorPortGetDeviceBase(
                Ext,
                ConfigInfo->AdapterInterfaceType,
                ConfigInfo->SystemIoBusNumber,
                r.RangeStart,
                r.RangeLength,
                FALSE
            );
            if (mapped != NULL) {
                Ext->MmioBase = mapped;
                Ext->MmioLength = r.RangeLength;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOLEAN UkeUfsAllocatePool(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo
) {
    ULONG poolBytes = Ext->PoolBytes;
    ULONG cap = UkeUfsRegRead(Ext, UFS_REG_CAP);
    PVOID raw;
    STOR_PHYSICAL_ADDRESS phys;
    ULONG physLen = 0u;
    ULONG_PTR rawVirt;
    ULONG_PTR alignDelta;

    if (Ext->DumpMode != 0u && ConfigInfo->DumpRegion.VirtualBase != NULL &&
        ConfigInfo->DumpRegion.Length >= poolBytes) {
        raw = ConfigInfo->DumpRegion.VirtualBase;
        phys = ConfigInfo->DumpRegion.PhysicalBase;
        physLen = ConfigInfo->DumpRegion.Length;
    } else {
        raw = StorPortGetUncachedExtension(Ext, ConfigInfo, poolBytes);
        if (raw == NULL) {
            return FALSE;
        }
        phys = StorPortGetPhysicalAddress(Ext, NULL, raw, &physLen);
    }
    if (phys.QuadPart == 0 || physLen < poolBytes ||
        !UkeUfsDmaRangeValid((uint64_t)phys.QuadPart, poolBytes, cap)) {
        return FALSE;
    }
    rawVirt = (ULONG_PTR)raw;
    /* Align the DMA address. The CPU only needs DWORD alignment for these buffers. */
    alignDelta = (ULONG_PTR)((0ull - (uint64_t)phys.QuadPart) & 4095ull);
    if (((rawVirt + alignDelta) & 3u) != 0u) {
        return FALSE;
    }
    Ext->RawUncachedBase = raw;
    Ext->PoolVirt = (PUCHAR)(rawVirt + alignDelta);
    Ext->PoolPhys.QuadPart = phys.QuadPart + (LONGLONG)alignDelta;
    UkeUfsMemZero(Ext->PoolVirt, poolBytes - (ULONG)alignDelta);

    Ext->Utrl = (UKE_UFSHCI_UTRD*)Ext->PoolVirt;
    Ext->Utmrl = (UKE_UFSHCI_UTMRD*)(Ext->PoolVirt + 1024u);
    Ext->Ucds = (UKE_UFS_UCD_SLOT*)(Ext->PoolVirt + 4096u);
    Ext->UcdsPhysBase = (UINT64)Ext->PoolPhys.QuadPart + 4096ull;
    if (Ext->DumpMode == 0u) {
        ULONG rpmbOff = 4096u + (UFS_MAX_TRD_SLOTS * UFS_UCD_SLOT_STRIDE_BYTES);
        Ext->RpmbBounceVirt = Ext->PoolVirt + rpmbOff;
        Ext->RpmbBouncePhys = (UINT64)Ext->PoolPhys.QuadPart + (UINT64)rpmbOff;
    } else {
        Ext->DumpBounceVirt = (PUCHAR)Ext->Ucds + UFS_UCD_SLOT_STRIDE_BYTES;
        Ext->DumpBouncePhys = Ext->UcdsPhysBase + UFS_UCD_SLOT_STRIDE_BYTES;
    }
    return TRUE;
}

static PUKE_UFS_SRB_EXT UkeUfsRequestContext(_In_ PUKE_UFS_EXTENSION Ext, _In_ PVOID Srb) {
    return Ext->DumpMode != 0u ? &Ext->DumpSrb : (PUKE_UFS_SRB_EXT)SrbGetMiniportContext(Srb);
}

static PVOID UkeUfsRequestBuffer(_In_ PUKE_UFS_EXTENSION Ext, _In_ PVOID Srb) {
    PVOID buffer = NULL;
    if (StorPortGetSystemAddress(Ext, (PSCSI_REQUEST_BLOCK)Srb, &buffer) == STOR_STATUS_SUCCESS &&
        buffer != NULL) {
        return buffer;
    }
    /* Dump port's SRB points to its mapped transfer buffer (all buffers mapped). */
    return Ext->DumpMode != 0u ? SrbGetDataBuffer(Srb) : NULL;
}

static VOID UkeUfsCompleteWithSense(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ PVOID Srb,
    _In_ UCHAR SrbStatus,
    _In_ UCHAR ScsiStatus,
    _In_ UCHAR SenseKey,
    _In_ UCHAR Asc,
    _In_ UCHAR Ascq
) {
    UCHAR* sense = (UCHAR*)SrbGetSenseInfoBuffer(Srb);
    UCHAR senseLen = SrbGetSenseInfoBufferLength(Srb);
    if (sense != NULL && senseLen >= 14u) {
        UkeUfsMemZero(sense, senseLen);
        sense[0] = 0x70u;
        sense[2] = SenseKey;
        sense[7] = 10u;
        sense[12] = Asc;
        sense[13] = Ascq;
        SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
    SrbSetScsiStatus(Srb, ScsiStatus);
    SrbSetSrbStatus(Srb, SrbStatus);
    StorPortNotification(RequestComplete, Ext, Srb);
}

static VOID UkeUfsCompleteSlot(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Slot
) {
    PVOID srb = Ext->SlotSrbs[Slot];
    PUKE_UFS_SRB_EXT srbExt;
    UKE_UFS_DECODED_RESULT res;
    UCHAR srbStatus = SRB_STATUS_ERROR;

    if (srb == NULL) {
        Ext->ActiveSlotMask &= ~(1u << Slot);
        return;
    }

    srbExt = UkeUfsRequestContext(Ext, srb);
    UkeUfsDecodeResponse(&Ext->Utrl[Slot], &Ext->Ucds[Slot], &res);
    if (res.Ocs != UFS_TRD_OCS_SUCCESS || res.UpiuTransType != UFS_UPIU_TX_RESPONSE) {
        SrbSetScsiStatus(srb, 0u);
        srbStatus = SRB_STATUS_INTERNAL_ERROR;
        goto Complete;
    }

    if ((res.UpiuFlags & UFS_UPIU_RSP_FLAG_OVERFLOW) != 0u) {
        SrbSetScsiStatus(srb, res.ScsiStatus);
        srbStatus = SRB_STATUS_DATA_OVERRUN;
        goto Complete;
    }
    if ((res.UpiuFlags & UFS_UPIU_RSP_FLAG_UNDERFLOW) != 0u) {
        if (res.ResidualCount > SrbGetDataTransferLength(srb)) {
            SrbSetScsiStatus(srb, 0u);
            srbStatus = SRB_STATUS_INTERNAL_ERROR;
            goto Complete;
        }
        if (res.ResidualCount != 0u) {
            SrbSetDataTransferLength(srb, SrbGetDataTransferLength(srb) - res.ResidualCount);
        }
    }

    if (res.ScsiStatus == SCSISTAT_GOOD && res.UpiuResponse == 0u && srbExt != NULL) {
        ULONG xferLen = SrbGetDataTransferLength(srb);
        PVOID dataBuf = srbExt->MappedBuffer;
        if (srbExt->UsedBounce && (SrbGetSrbFlags(srb) & SRB_FLAGS_DATA_IN) != 0u) {
            if (dataBuf == NULL) {
                srbStatus = SRB_STATUS_INTERNAL_ERROR;
                goto Complete;
            }
            if (xferLen != 0u) {
                StorPortCopyMemory(dataBuf, Ext->DumpMode != 0u ? Ext->DumpBounceVirt :
                                   Ext->Ucds[Slot].TailPad, xferLen);
            }
        }
        if (!UkeUfsCanWriteLun(Ext, srbExt->Lun) &&
            (srbExt->CdbOpcode == 0x1Au || srbExt->CdbOpcode == 0x5Au)) {
            if (dataBuf != NULL) {
                if (srbExt->CdbOpcode == 0x1Au && xferLen >= 4u) {
                    ((UCHAR*)dataBuf)[2] |= 0x80u; /* MODE SENSE(6) WP */
                } else if (srbExt->CdbOpcode == 0x5Au && xferLen >= 8u) {
                    ((UCHAR*)dataBuf)[3] |= 0x80u; /* MODE SENSE(10) WP */
                }
            }
        }
    }

    SrbSetScsiStatus(srb, res.ScsiStatus);
    if (res.UpiuResponse == 0u && res.ScsiStatus == 0u) {
        srbStatus = (res.ResidualCount != 0u &&
                     (Ext->DumpMode != 0u || (SrbGetSrbFlags(srb) & SRB_FLAGS_DATA_OUT) != 0u))
                        ? SRB_STATUS_DATA_OVERRUN : SRB_STATUS_SUCCESS;
    } else if (res.ScsiStatus == SCSISTAT_CHECK_CONDITION) {
        UCHAR* senseBuf = (UCHAR*)SrbGetSenseInfoBuffer(srb);
        UCHAR senseMax = SrbGetSenseInfoBufferLength(srb);
        srbStatus = SRB_STATUS_ERROR;
        if (senseBuf != NULL && senseMax > 0u && res.SenseLength > 0u) {
            ULONG copy = (res.SenseLength < senseMax) ? res.SenseLength : senseMax;
            StorPortCopyMemory(senseBuf, res.SenseData, copy);
            srbStatus |= SRB_STATUS_AUTOSENSE_VALID;
        }
    } else if (res.ScsiStatus == SCSISTAT_BUSY || res.ScsiStatus == SCSISTAT_QUEUE_FULL) {
        srbStatus = SRB_STATUS_BUSY;
    }

Complete:
    SrbSetSrbStatus(srb, srbStatus);
    if (srbExt != NULL) {
        srbExt->Active = FALSE;
    }
    UkeUfsMemBarrier();
    Ext->SlotSrbs[Slot] = NULL;
    Ext->ActiveSlotMask &= ~(1u << Slot);
    StorPortNotification(RequestComplete, Ext, srb);
}

typedef struct _UKE_UFS_SUBMIT_CTX {
    ULONG Slot;
    PVOID Srb;
} UKE_UFS_SUBMIT_CTX, *PUKE_UFS_SUBMIT_CTX;

static STOR_SYNCHRONIZED_ACCESS UkeUfsSubmitSlotSynced;
static BOOLEAN UkeUfsSubmitSlotSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    PUKE_UFS_SUBMIT_CTX ctx = (PUKE_UFS_SUBMIT_CTX)Context;
    ULONG bit = (1u << ctx->Slot);
    ext->SlotSrbs[ctx->Slot] = ctx->Srb;
    ext->ActiveSlotMask |= bit;
    UkeUfsMemBarrier();
    UkeUfsRegWrite(ext, UFS_REG_UTRLDBR, bit);
    return TRUE;
}

static BOOLEAN UkeUfsPollDumpSlot(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Slot, _In_ ULONG TimeoutUs) {
    ULONG bit = 1u << Slot;

    if ((UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & bit) == 0u &&
        (UkeUfsRegRead(Ext, UFS_REG_IS) & UFS_IS_FATAL_ERRORS) == 0u) {
        UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IE_RUNTIME_MASK);
        UkeUfsMemBarrier();
        UkeUfsRegWrite(Ext, UFS_REG_UTRLDBR, bit);
        if (UkeUfsWaitDoorbell(Ext, bit, TimeoutUs) &&
            (UkeUfsRegRead(Ext, UFS_REG_IS) & UFS_IS_FATAL_ERRORS) == 0u) {
            UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IE_RUNTIME_MASK);
            return TRUE;
        }
    }
    /* A timeout or fatal controller error must prevent descriptor reuse. */
    Ext->AdapterReady = FALSE;
    UkeUfsRegWrite(Ext, UFS_REG_UTRLCLR, ~bit);
    (VOID)UkeUfsStopController(Ext);
    return FALSE;
}

static VOID UkeUfsSubmitSlot(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Slot, _In_ PVOID Srb) {
    UKE_UFS_SUBMIT_CTX ctx;
    ULONG bit = 1u << Slot;
    ctx.Slot = Slot;
    ctx.Srb = Srb;
    if (Ext->DumpMode == 0u) {
        if (!StorPortSynchronizeAccess(Ext, UkeUfsSubmitSlotSynced, &ctx)) {
            PUKE_UFS_SRB_EXT srbExt = UkeUfsRequestContext(Ext, Srb);
            if (srbExt != NULL) {
                srbExt->Active = FALSE;
            }
            SrbSetSrbStatus(Srb, SRB_STATUS_ERROR);
            StorPortNotification(RequestComplete, Ext, Srb);
        }
        return;
    }

    /* Dump port cannot rely on a delivered interrupt. Consume slot 0 before returning. */
    if (UkeUfsPollDumpSlot(Ext, Slot,
                           Ext->DumpSrb.CdbOpcode == 0x35u || Ext->DumpSrb.CdbOpcode == 0x91u ?
                           UFS_DUMP_FLUSH_TIMEOUT_MS * 1000u : UFS_DUMP_IO_TIMEOUT_US)) {
        Ext->SlotSrbs[Slot] = Srb;
        Ext->ActiveSlotMask |= bit;
        UkeUfsCompleteSlot(Ext, Slot);
    } else {
        Ext->DumpSrb.Active = FALSE;
        SrbSetDataTransferLength(Srb, 0u);
        SrbSetScsiStatus(Srb, 0u);
        SrbSetSrbStatus(Srb, SRB_STATUS_ERROR);
        StorPortNotification(RequestComplete, Ext, Srb);
    }
}

static BOOLEAN UkeUfsSubmitDumpBounce(
    _In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Slot, _In_ PVOID Srb,
    _In_reads_(CdbLen) const UCHAR* Cdb, _In_ UCHAR CdbLen, _In_ ULONG Direction
) {
    UCHAR lun = SrbGetLun(Srb);
    ULONG total = SrbGetDataTransferLength(Srb);
    ULONG offset = 0u;
    UCHAR chunkCdb[16];
    PUCHAR buffer = NULL;
    UCHAR status = SRB_STATUS_INVALID_REQUEST;
    UCHAR scsiStatus = 0u;
    UKE_UFS_UCD_SLOT* ucd = &Ext->Ucds[Slot];
    UKE_UFSHCI_UTRD* utrd = &Ext->Utrl[Slot];
    uint64_t ucdPhys = Ext->UcdsPhysBase + (uint64_t)Slot * UFS_UCD_SLOT_STRIDE_BYTES;

    if (lun == UFS_UKE_WINDOWS_LUN && Ext->WriteGeometryValid) {
        buffer = UkeUfsRequestBuffer(Ext, Srb);
    }
    /* StartIo has already checked the complete write range and the CDB byte count. */
    while (buffer != NULL && offset < total) {
        UKE_UFS_DECODED_RESULT res;
        ULONG bytes = UkeUfsBuildDumpRwChunk(Cdb, CdbLen, total, offset, Direction, chunkCdb);
        if (bytes == 0u) {
            break;
        }
        if (Direction == UFS_TRD_DD_WRITE) {
            StorPortCopyMemory(Ext->DumpBounceVirt, buffer + offset, bytes);
        }
        UkeUfsEncodeCommand(ucd, (uint8_t)Slot, lun, Direction, bytes, chunkCdb, CdbLen);
        UkeUfsEncodeUtrd(utrd, ucdPhys, Direction, UFS_UCD_RESP_OFFSET_BYTES, UFS_UCD_RESP_MAX_BYTES,
                         UFS_UCD_PRDT_OFFSET_BYTES,
                         UkeUfsAppendPrdtSegment(ucd->Prdt, 1u, 0u, Ext->DumpBouncePhys, bytes));
        status = SRB_STATUS_ERROR;
        if (!UkeUfsPollDumpSlot(Ext, Slot, UFS_DUMP_IO_TIMEOUT_US)) {
            break;
        }
        UkeUfsDecodeResponse(utrd, ucd, &res);
        if (res.Ocs != UFS_TRD_OCS_SUCCESS || res.UpiuTransType != UFS_UPIU_TX_RESPONSE) {
            break;
        }
        scsiStatus = res.ScsiStatus;
        if (res.UpiuResponse != 0u || scsiStatus != SCSISTAT_GOOD || res.ResidualCount != 0u) {
            break;
        }
        if (Direction == UFS_TRD_DD_READ) {
            StorPortCopyMemory(buffer + offset, Ext->DumpBounceVirt, bytes);
        }
        offset += bytes;
    }

    Ext->DumpSrb.Active = FALSE;
    SrbSetDataTransferLength(Srb, offset);
    SrbSetScsiStatus(Srb, scsiStatus);
    SrbSetSrbStatus(Srb, offset == total ? SRB_STATUS_SUCCESS : status);
    StorPortNotification(RequestComplete, Ext, Srb);
    return TRUE;
}

typedef struct _UKE_UFS_CLEAR_SLOT_CTX {
    ULONG Slot;
    PVOID CapturedSrb;
} UKE_UFS_CLEAR_SLOT_CTX, *PUKE_UFS_CLEAR_SLOT_CTX;

static STOR_SYNCHRONIZED_ACCESS UkeUfsClearSlotSynced;
static BOOLEAN UkeUfsClearSlotSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    PUKE_UFS_CLEAR_SLOT_CTX ctx = (PUKE_UFS_CLEAR_SLOT_CTX)Context;
    ULONG slot = ctx->Slot;
    if (slot < ext->MaxScsiSlots) {
        UkeUfsRegWrite(ext, UFS_REG_UTRLCLR, ~(1u << slot));
        if (!UkeUfsWaitDoorbell(ext, 1u << slot, 1000u)) {
            return FALSE;
        }
        ctx->CapturedSrb = ext->SlotSrbs[slot];
        ext->SlotSrbs[slot] = NULL;
        ext->ActiveSlotMask &= ~(1u << slot);
    }
    return TRUE;
}

typedef struct _UKE_UFS_CLEAR_ALL_CTX {
    PVOID CapturedSrbs[UFS_MAX_TRD_SLOTS];
    ULONG Count;
} UKE_UFS_CLEAR_ALL_CTX, *PUKE_UFS_CLEAR_ALL_CTX;

static STOR_SYNCHRONIZED_ACCESS UkeUfsClearAllSlotsSynced;
static BOOLEAN UkeUfsClearAllSlotsSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    PUKE_UFS_CLEAR_ALL_CTX ctx = (PUKE_UFS_CLEAR_ALL_CTX)Context;
    ULONG slot;
    ctx->Count = 0u;
    if (!UkeUfsStopController(ext)) {
        return FALSE;
    }
    for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
        if (ext->SlotSrbs[slot] != NULL) {
            ctx->CapturedSrbs[ctx->Count++] = ext->SlotSrbs[slot];
            ext->SlotSrbs[slot] = NULL;
        }
    }
    ext->ActiveSlotMask = 0u;
    ext->InternalSlotBusy = FALSE;
    return TRUE;
}

typedef struct _UKE_UFS_CLEAR_LUN_CTX {
    UCHAR Lun;
    PVOID CapturedSrbs[UFS_MAX_TRD_SLOTS];
    ULONG Count;
} UKE_UFS_CLEAR_LUN_CTX, *PUKE_UFS_CLEAR_LUN_CTX;

static STOR_SYNCHRONIZED_ACCESS UkeUfsClearLunSlotsSynced;
static BOOLEAN UkeUfsClearLunSlotsSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    PUKE_UFS_CLEAR_LUN_CTX ctx = (PUKE_UFS_CLEAR_LUN_CTX)Context;
    ULONG slot;
    ULONG clearMask = 0u;

    ctx->Count = 0u;
    for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
        PVOID activeSrb = ext->SlotSrbs[slot];
        if (activeSrb != NULL && SrbGetLun(activeSrb) == ctx->Lun) {
            clearMask |= (1u << slot);
        }
    }
    if (clearMask == 0u) {
        return TRUE;
    }
    UkeUfsRegWrite(ext, UFS_REG_UTRLCLR, ~clearMask);
    if (!UkeUfsWaitDoorbell(ext, clearMask, 1000u)) {
        return FALSE;
    }
    for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
        if ((clearMask & (1u << slot)) != 0u && ext->SlotSrbs[slot] != NULL) {
            ctx->CapturedSrbs[ctx->Count++] = ext->SlotSrbs[slot];
            ext->SlotSrbs[slot] = NULL;
            ext->ActiveSlotMask &= ~(1u << slot);
        }
    }
    return TRUE;
}

static BOOLEAN UkeUfsResetBusCommon(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN InterruptLockHeld) {
    UKE_UFS_CLEAR_ALL_CTX clrCtx;
    ULONG i;
    BOOLEAN cleared;

    /* Microsoft boot-drive restriction: disregard bus reset requests in dump/hiber mode. */
    if (Ext->DumpMode != 0u) {
        return Ext->AdapterReady;
    }

    /* Mask UFS_REG_IE BEFORE setting InReset so level-triggered GIC SPIs cannot storm. */
    if (Ext->MmioBase != NULL) {
        UkeUfsRegWrite(Ext, UFS_REG_IE, 0u);
        (VOID)UkeUfsRegRead(Ext, UFS_REG_IE);
        UkeUfsMemBarrier();
    }
    Ext->InReset = TRUE;
    Ext->AdapterReady = FALSE;
    UkeUfsMemZero(&clrCtx, sizeof(clrCtx));
    if (InterruptLockHeld) {
        cleared = UkeUfsClearAllSlotsSynced(Ext, &clrCtx);
    } else {
        cleared = StorPortSynchronizeAccess(Ext, UkeUfsClearAllSlotsSynced, &clrCtx);
    }
    if (!cleared) {
        Ext->InReset = FALSE;
        return FALSE;
    }
    for (i = 0u; i < clrCtx.Count; ++i) {
        PVOID srb = clrCtx.CapturedSrbs[i];
        if (srb != NULL) {
            PUKE_UFS_SRB_EXT srbExt = (PUKE_UFS_SRB_EXT)SrbGetMiniportContext(srb);
            if (srbExt != NULL) {
                srbExt->Active = FALSE;
            }
            SrbSetSrbStatus(srb, SRB_STATUS_BUS_RESET);
            StorPortNotification(RequestComplete, Ext, srb);
        }
    }
    Ext->AdapterReady = UkeUfsInitController(Ext, FALSE);
    Ext->InReset = FALSE;
    return Ext->AdapterReady;
}

static BOOLEAN UkeUfsResetBusLocked(_In_ PUKE_UFS_EXTENSION Ext) {
    return UkeUfsResetBusCommon(Ext, TRUE);
}

static BOOLEAN UkeUfsResetBusFromStartIo(_In_ PUKE_UFS_EXTENSION Ext) {
    return UkeUfsResetBusCommon(Ext, FALSE);
}

static ULONG UkeUfsAllocSlot(_In_ PUKE_UFS_EXTENSION Ext) {
    ULONG slot;
    for (slot = 0u; slot < Ext->MaxScsiSlots; ++slot) {
        if ((Ext->ActiveSlotMask & (1u << slot)) == 0u && Ext->SlotSrbs[slot] == NULL &&
            (UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & (1u << slot)) == 0u) {
            return slot;
        }
    }
    return UFS_MAX_TRD_SLOTS;
}

_Use_decl_annotations_
ULONG UkeUfsFindAdapter(
    PVOID DeviceExtension,
    PVOID HwContext,
    PVOID BusInformation,
    PCHAR ArgumentString,
    PPORT_CONFIGURATION_INFORMATION ConfigInfo,
    PBOOLEAN Again
) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    UCHAR argDumpMode;
    BOOLEAN dumpConfigValid = FALSE;
    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    *Again = FALSE;

    UkeUfsMemZero(ext, sizeof(*ext));

    /*
     * Detect crash-dump / hibernation / mark-memory / resume mode via BOTH
     * ConfigInfo->DumpMode and HwStorFindAdapter ArgumentString ("dump=1", "hiber=1", etc.).
     */
    if (ConfigInfo->DumpMode != 0u) {
        ext->DumpMode = ConfigInfo->DumpMode;
    } else {
        argDumpMode = UkeUfsParseDumpArgumentString((const char*)ArgumentString);
        ext->DumpMode = argDumpMode;
        if (ext->DumpMode == 0u && ConfigInfo->MiniportDumpData != NULL) {
            ext->DumpMode = DUMP_MODE_CRASH;
        }
    }

    if (ext->DumpMode != 0u) {
        /* Dump/Hiber mode: NEVER access registry; cap pool <= 32 KiB and use single slot 0. */
        ext->MaxScsiSlots = UFS_DUMP_MAX_SCSI_SLOTS;
        ext->InternalSlot = UFS_DUMP_INTERNAL_SLOT;
        ext->PoolBytes = UFS_DUMP_UNCACHED_POOL_BYTES;
        ext->MaxTransferLength = UFS_DUMP_MAX_XFER_BYTES;

        UkeUfsInitDefaultConfig(ext, TRUE);
        dumpConfigValid = UkeUfsCopyDumpConfig(
            (const UKE_UFS_DUMP_PRIVATE_DATA*)ConfigInfo->MiniportDumpData, &ext->Config) != 0;
        if (dumpConfigValid) {
            UkeUfsSanitizeConfig(ext);
        }
    } else {
        ext->MaxScsiSlots = UFS_MAX_SCSI_SLOTS;
        ext->InternalSlot = UFS_MAX_INTERNAL_SLOT;
        ext->PoolBytes = UFS_UNCACHED_POOL_BYTES;
        ext->MaxTransferLength = UFS_MAX_XFER_BYTES;
        UkeUfsReadConfig(ext);

        ext->DumpData.Magic = UKE_UFS_DUMP_DATA_MAGIC;
        ext->DumpData.Version = UKE_UFS_DUMP_DATA_VERSION;
        ext->DumpData.Size = sizeof(UKE_UFS_DUMP_PRIVATE_DATA);
        ext->DumpData.Config = ext->Config;
    }

    if (!UkeUfsMapRange(ext, ConfigInfo)) {
        return SP_RETURN_NOT_FOUND;
    }

    ConfigInfo->MaximumTransferLength = ext->MaxTransferLength;
    ConfigInfo->NumberOfPhysicalBreaks =
        (ext->DumpMode != 0u) ? UFS_DUMP_MAX_PRDT_BREAKS : (UFS_MAX_PRDT_ENTRIES - 1u);
    ConfigInfo->AlignmentMask = 3u; /* DWORD alignment for UFSHCI PRDT */
    ConfigInfo->NumberOfBuses = 1u;
    ConfigInfo->InitiatorBusId[0] = 0xFFu;
    ConfigInfo->MaximumNumberOfTargets = 1u;
    ConfigInfo->MaximumNumberOfLogicalUnits = 8u;
    ConfigInfo->MaxNumberOfIO = ext->MaxScsiSlots;
    ConfigInfo->MaxIOsPerLun = ext->MaxScsiSlots;
    ConfigInfo->InitialLunQueueDepth = (USHORT)ext->MaxScsiSlots;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = TRUE;
    ConfigInfo->CachesData = TRUE;
    ConfigInfo->WmiDataProvider = FALSE;
    ConfigInfo->MultipleRequestPerLu = (ext->DumpMode == 0u) ? TRUE : FALSE;
    ConfigInfo->TaggedQueuing = (ext->DumpMode == 0u) ? TRUE : FALSE;
    ConfigInfo->MapBuffers = ext->DumpMode != 0u ? STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE :
                                                  STOR_MAP_NON_READ_WRITE_BUFFERS;
    if ((UkeUfsRegRead(ext, UFS_REG_CAP) & UFS_CAP_64AS) != 0u) {
        ConfigInfo->Dma64BitAddresses = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;
    }
    ConfigInfo->SynchronizationModel = StorSynchronizeHalfDuplex;

    ConfigInfo->RequestedDumpBufferSize = UFS_DUMP_UNCACHED_POOL_BYTES;
    if (!UkeUfsAllocatePool(ext, ConfigInfo)) {
        StorPortFreeDeviceBase(ext, ext->MmioBase);
        ext->MmioBase = NULL;
        return SP_RETURN_ERROR;
    }

    if (ext->DumpMode == DUMP_MODE_MARK_MEMORY || ext->DumpMode == DUMP_MODE_HIBER) {
        /* Storport owns these mappings. Mark the ranges touched by the dump miniport. */
        (VOID)StorPortMarkDumpMemory(ext, ext->RawUncachedBase, ext->PoolBytes, 0u);
        if (dumpConfigValid) {
            (VOID)StorPortMarkDumpMemory(ext, ConfigInfo->MiniportDumpData, sizeof(ext->DumpData), 0u);
        }
    }

    return SP_RETURN_FOUND;
}

_Use_decl_annotations_
BOOLEAN UkeUfsHwInitialize(PVOID DeviceExtension) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    /*
     * Microsoft boot-drive restriction: in dump/hiber mode the boot device MUST be
     * completely accessible before HwStorInitialize returns (do not defer to PassiveInit).
     */
    if (ext->DumpMode == DUMP_MODE_MARK_MEMORY) {
        /* This pass only tells the dump stack which mappings it must retain. */
        return TRUE;
    }
    if (ext->DumpMode != 0u) {
        if (ext->DumpMode == DUMP_MODE_HIBER && ext->Config.ReadOnlyMode != 0u) {
            return FALSE;
        }
        ext->AdapterReady = UkeUfsInitController(ext, FALSE);
        return ext->AdapterReady;
    }
    if (!StorPortEnablePassiveInitialization(ext, UkeUfsPassiveInitialize)) {
        ext->AdapterReady = UkeUfsInitController(ext, FALSE);
        return ext->AdapterReady;
    }
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN UkeUfsPassiveInitialize(PVOID DeviceExtension) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    BOOLEAN ok = UkeUfsInitController(ext, TRUE);
    ext->AdapterReady = ok;
    return ok;
}

_Use_decl_annotations_
BOOLEAN UkeUfsBuildIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    UNREFERENCED_PARAMETER(DeviceExtension);
    UNREFERENCED_PARAMETER(Srb);
    return TRUE;
}

static UCHAR UkeUfsHandlePowerSrb(_In_ PUKE_UFS_EXTENSION Ext, _In_ PSCSI_REQUEST_BLOCK Srb) {
    /*
     * Storport owns controller stop/restart via HwStorAdapterControl
     * (ScsiStopAdapter / ScsiRestartAdapter). Complete all SRB_FUNCTION_POWER
     * requests (unit or adapter, D0/D1/D2/D3/Unspecified) cleanly without
     * calling UkeUfsAdapterControl from HwStorStartIo.
     */
    UNREFERENCED_PARAMETER(Ext);
    UNREFERENCED_PARAMETER(Srb);
    return SRB_STATUS_SUCCESS;
}

_Use_decl_annotations_
BOOLEAN UkeUfsStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    PVOID req = (PVOID)Srb;
    ULONG func = SrbGetSrbFunction(req);
    UCHAR pathId = SrbGetPathId(req);
    UCHAR targetId = SrbGetTargetId(req);
    UCHAR lun = SrbGetLun(req);
    PUKE_UFS_SRB_EXT srbExt;
    ULONG slot;
    ULONG srbFlags;
    ULONG xferLen;
    uint32_t dd = UFS_TRD_DD_NONE;
    uint16_t prdtCount = 0u;
    UKE_UFS_UCD_SLOT* ucd;
    uint64_t ucdPhys;
    const UCHAR* cdb;
    UCHAR cdbLen;

    if (func == SRB_FUNCTION_DUMP_POINTERS) {
        PMINIPORT_DUMP_POINTERS dp = (PMINIPORT_DUMP_POINTERS)SrbGetDataBuffer(req);
        ULONG dpLen = SrbGetDataTransferLength(req);
        if (ext->DumpMode == 0u && dp != NULL && dpLen >= sizeof(*dp)) {
            /* Storport supplies DriverName, AdapterObject and resource mappings.
             * Version 1 is the MINIPORT_DUMP_POINTERS layout in the 26100 WDK. */
            dp->Version = DUMP_MINIPORT_VERSION_1;
            dp->Size = sizeof(*dp);
            dp->MappedRegisterBase = ext->MmioBase;
            dp->MiniportPrivateDumpData = &ext->DumpData;
            dp->CommonBufferSize = UFS_DUMP_UNCACHED_POOL_BYTES;
            dp->MaximumTransferLength = UFS_DUMP_MAX_XFER_BYTES;
            dp->NumberOfPhysicalBreaks = UFS_DUMP_MAX_PRDT_BREAKS;
            dp->AlignmentMask = 3u;
            dp->NumberOfBuses = 1u;
            dp->MaximumNumberOfTargets = 1u;
            dp->Master = TRUE;
            dp->MapBuffers = TRUE;
            SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
        } else {
            SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
        }
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_FREE_DUMP_POINTERS) {
        SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    /* ScsiAdapterPower is only delivered after PoFx opt-in. Handle legacy
     * and SRBEX power requests in addition to Storport's Stop/Restart. */
    if (func == SRB_FUNCTION_PNP || func == SRB_FUNCTION_POWER) {
        SrbSetSrbStatus(req, func == SRB_FUNCTION_POWER ? UkeUfsHandlePowerSrb(ext, Srb) : SRB_STATUS_SUCCESS);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_FLUSH || func == SRB_FUNCTION_SHUTDOWN) {
        UCHAR flushLun = lun;
        if (!ext->AdapterReady || ext->ControllerStopped || !UkeUfsCanWriteLun(ext, flushLun)) {
            SrbSetSrbStatus(req, (ext->AdapterReady && !ext->ControllerStopped) ?
                                 SRB_STATUS_SUCCESS : SRB_STATUS_NO_DEVICE);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
        if (ext->DumpMode != 0u) {
            BOOLEAN ok = UkeUfsSyncCacheLun(ext, flushLun);
            if (!ok) {
                ext->AdapterReady = FALSE;
                (VOID)UkeUfsStopController(ext);
            }
            SrbSetSrbStatus(req, ok ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
        /* F4: Normal mode submits SYNCHRONIZE CACHE(10) asynchronously on a regular SCSI slot */
        slot = UkeUfsAllocSlot(ext);
        if (slot >= ext->MaxScsiSlots) {
            SrbSetSrbStatus(req, SRB_STATUS_BUSY);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
        {
            uint8_t syncCdb[10];
            UkeUfsMemZero(syncCdb, sizeof(syncCdb));
            syncCdb[0] = 0x35u;
            ucd = &ext->Ucds[slot];
            ucdPhys = ext->UcdsPhysBase + (uint64_t)slot * UFS_UCD_SLOT_STRIDE_BYTES;
            srbExt = UkeUfsRequestContext(ext, req);
            if (srbExt != NULL) {
                srbExt->Slot = (UCHAR)slot;
                srbExt->Active = TRUE;
                srbExt->UsedBounce = FALSE;
                srbExt->CdbOpcode = 0x35u;
                srbExt->Lun = flushLun;
                srbExt->MappedBuffer = NULL;
            }
            UkeUfsEncodeCommand(ucd, (uint8_t)slot, flushLun, UFS_TRD_DD_NONE, 0u, syncCdb, sizeof(syncCdb));
            UkeUfsEncodeUtrd(
                &ext->Utrl[slot],
                ucdPhys,
                UFS_TRD_DD_NONE,
                UFS_UCD_RESP_OFFSET_BYTES,
                UFS_UCD_RESP_MAX_BYTES,
                UFS_UCD_PRDT_OFFSET_BYTES,
                0u
            );
            UkeUfsSubmitSlot(ext, slot, req);
        }
        return TRUE;
    }
    if (func == SRB_FUNCTION_ABORT_COMMAND) {
        if (ext->DumpMode != 0u) {
            SrbSetSrbStatus(req, SRB_STATUS_ABORT_FAILED);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
        {
            PVOID targetSrb = SrbGetNextSrb(req);
            ULONG foundSlot = UFS_MAX_TRD_SLOTS;
            ULONG s;
            for (s = 0u; s < ext->MaxScsiSlots; ++s) {
                if (ext->SlotSrbs[s] != NULL && ext->SlotSrbs[s] == targetSrb) {
                    foundSlot = s;
                    break;
                }
            }
            if (foundSlot < ext->MaxScsiSlots) {
                BOOLEAN tmOk = UkeUfsSendTaskMgmt(ext, lun, UFS_TM_FUNC_ABORT_TASK, (UCHAR)foundSlot);
                if (tmOk) {
                    UKE_UFS_CLEAR_SLOT_CTX clrCtx;
                    clrCtx.Slot = foundSlot;
                    clrCtx.CapturedSrb = NULL;
                    if (!StorPortSynchronizeAccess(ext, UkeUfsClearSlotSynced, &clrCtx)) {
                        (VOID)UkeUfsResetBusFromStartIo(ext);
                    }
                    if (clrCtx.CapturedSrb != NULL) {
                        PUKE_UFS_SRB_EXT capExt = (PUKE_UFS_SRB_EXT)SrbGetMiniportContext(clrCtx.CapturedSrb);
                        if (capExt != NULL) {
                            capExt->Active = FALSE;
                        }
                        SrbSetSrbStatus(clrCtx.CapturedSrb, SRB_STATUS_ABORTED);
                        StorPortNotification(RequestComplete, ext, clrCtx.CapturedSrb);
                    }
                } else {
                    (VOID)UkeUfsResetBusFromStartIo(ext);
                }
            }
        }
        SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_RESET_LOGICAL_UNIT) {
        if (ext->DumpMode == 0u) {
            BOOLEAN tmOk = UkeUfsSendTaskMgmt(ext, lun, UFS_TM_FUNC_LOGICAL_UNIT_RESET, 0u);
            if (tmOk) {
                UKE_UFS_CLEAR_LUN_CTX lunCtx;
                UkeUfsMemZero(&lunCtx, sizeof(lunCtx));
                lunCtx.Lun = lun;
                if (!StorPortSynchronizeAccess(ext, UkeUfsClearLunSlotsSynced, &lunCtx)) {
                    (VOID)UkeUfsResetBusFromStartIo(ext);
                } else {
                    ULONG i;
                    for (i = 0u; i < lunCtx.Count; ++i) {
                        PVOID capSrb = lunCtx.CapturedSrbs[i];
                        if (capSrb != NULL) {
                            PUKE_UFS_SRB_EXT capExt = (PUKE_UFS_SRB_EXT)SrbGetMiniportContext(capSrb);
                            if (capExt != NULL) {
                                capExt->Active = FALSE;
                            }
                            SrbSetSrbStatus(capSrb, SRB_STATUS_BUS_RESET);
                            StorPortNotification(RequestComplete, ext, capSrb);
                        }
                    }
                }
            } else {
                (VOID)UkeUfsResetBusFromStartIo(ext);
            }
        }
        SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_RESET_BUS || func == SRB_FUNCTION_RESET_DEVICE) {
        BOOLEAN ok = UkeUfsResetBusFromStartIo(ext);
        SrbSetSrbStatus(req, ok ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_IO_CONTROL && ext->DumpMode == 0u) {
        PVOID dataBuf = NULL;
        ULONG bufLen = SrbGetDataTransferLength(req);
        PSRB_IO_CONTROL sic;
        UCHAR srbSt = SRB_STATUS_INVALID_REQUEST;

        if (StorPortGetSystemAddress(ext, (PSCSI_REQUEST_BLOCK)req, &dataBuf) != STOR_STATUS_SUCCESS ||
            dataBuf == NULL) {
            dataBuf = SrbGetDataBuffer(req);
        }
        if (dataBuf != NULL && bufLen >= sizeof(SRB_IO_CONTROL)) {
            sic = (PSRB_IO_CONTROL)dataBuf;
            if (sic->HeaderLength >= sizeof(SRB_IO_CONTROL) && sic->HeaderLength <= bufLen &&
                sic->Signature[0] == 'U' && sic->Signature[1] == 'K' &&
                sic->Signature[2] == 'E' && sic->Signature[3] == 'R' &&
                sic->Signature[4] == 'P' && sic->Signature[5] == 'M' &&
                sic->Signature[6] == 'B' && sic->Signature[7] == '0') {
                ULONG hdrLen = sic->HeaderLength;
                ULONG payloadAvail = (bufLen >= hdrLen) ? (bufLen - hdrLen) : 0u;
                PUCHAR payload = (PUCHAR)dataBuf + hdrLen;
                if (sic->ControlCode == UKE_UFS_RPMB_CTL_GET_INFO &&
                    payloadAvail >= sizeof(UKE_UFS_RPMB_INFO_DATA)) {
                    sic->ReturnCode = UkeUfsRpmbGetInfo(ext, (UKE_UFS_RPMB_INFO_DATA*)payload);
                    srbSt = SRB_STATUS_SUCCESS;
                } else if (sic->ControlCode == UKE_UFS_RPMB_CTL_READ_FRAMES &&
                           payloadAvail >= sizeof(UKE_UFS_RPMB_READ_HDR)) {
                    UKE_UFS_RPMB_READ_HDR* rh = (UKE_UFS_RPMB_READ_HDR*)payload;
                    PUCHAR rspPtr = payload + sizeof(UKE_UFS_RPMB_READ_HDR);
                    ULONG rspCap = payloadAvail - (ULONG)sizeof(UKE_UFS_RPMB_READ_HDR);
                    sic->ReturnCode = UkeUfsRpmbReadFrames(ext, rh, rspPtr, rspCap);
                    srbSt = SRB_STATUS_SUCCESS;
                } else {
                    sic->ReturnCode = UKE_UFS_RPMB_ERR_INVALID;
                    srbSt = SRB_STATUS_SUCCESS;
                }
            } else if (sic->HeaderLength >= sizeof(SRB_IO_CONTROL) && sic->HeaderLength <= bufLen &&
                       sic->Signature[0] == 'U' && sic->Signature[1] == 'K' &&
                       sic->Signature[2] == 'E' && sic->Signature[3] == 'G' &&
                       sic->Signature[4] == 'P' && sic->Signature[5] == 'T' &&
                       sic->Signature[6] == '0' && sic->Signature[7] == '0') {
                ULONG hdrLen = sic->HeaderLength;
                ULONG payloadAvail = (bufLen >= hdrLen) ? (bufLen - hdrLen) : 0u;
                PUCHAR payload = (PUCHAR)dataBuf + hdrLen;
                if (sic->ControlCode == UKE_UFS_GPT_CTL_WRITE_LBA &&
                    payloadAvail >= sizeof(UKE_UFS_GPT_WRITE_HDR)) {
                    UKE_UFS_GPT_WRITE_HDR* gh = (UKE_UFS_GPT_WRITE_HDR*)payload;
                    const UCHAR* dataPtr = payload + sizeof(UKE_UFS_GPT_WRITE_HDR);
                    ULONG dataLen = payloadAvail - (ULONG)sizeof(UKE_UFS_GPT_WRITE_HDR);
                    sic->ReturnCode = UkeUfsGptWriteLbas(ext, gh, dataPtr, dataLen);
                    srbSt = SRB_STATUS_SUCCESS;
                } else if (sic->ControlCode == UKE_UFS_GPT_CTL_SET_BOOT_LUN &&
                           payloadAvail >= sizeof(UKE_UFS_GPT_BOOTLUN_REQ)) {
                    UKE_UFS_GPT_BOOTLUN_REQ* br = (UKE_UFS_GPT_BOOTLUN_REQ*)payload;
                    sic->ReturnCode = UkeUfsSetBootLunEn(ext, br->BootLunEn);
                    srbSt = SRB_STATUS_SUCCESS;
                } else {
                    sic->ReturnCode = UKE_UFS_GPT_ERR_INVALID;
                    srbSt = SRB_STATUS_SUCCESS;
                }
            }
        }
        SrbSetSrbStatus(req, srbSt);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func != SRB_FUNCTION_EXECUTE_SCSI) {
        SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    if (!ext->AdapterReady || pathId != 0u || targetId != 0u || lun >= 8u) {
        SrbSetSrbStatus(req, SRB_STATUS_NO_DEVICE);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    cdb = (const UCHAR*)SrbGetCdb(req);
    cdbLen = SrbGetCdbLength(req);
    if (cdb == NULL || cdbLen == 0u || cdbLen > 16u) {
        SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    srbFlags = SrbGetSrbFlags(req);
    xferLen = SrbGetDataTransferLength(req);
    if (xferLen > 0u) {
        ULONG direction = srbFlags & (SRB_FLAGS_DATA_OUT | SRB_FLAGS_DATA_IN);
        if (direction == SRB_FLAGS_DATA_OUT) {
            dd = UFS_TRD_DD_WRITE;
        } else if (direction == SRB_FLAGS_DATA_IN) {
            dd = UFS_TRD_DD_READ;
        }
    }

    if (xferLen > ext->MaxTransferLength || (xferLen != 0u && dd == UFS_TRD_DD_NONE)) {
        SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    if (cdb[0] == 0x35u || cdb[0] == 0x91u) {
        if (cdbLen != (cdb[0] == 0x35u ? 10u : 16u) || xferLen != 0u) {
            SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
        if (!UkeUfsCanWriteLun(ext, lun)) {
            SrbSetScsiStatus(req, SCSISTAT_GOOD);
            SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
    } else if (cdb[0] != 0x42u &&
               (!UkeUfsIsWriteAllowed((uint8_t)ext->Config.ReadOnlyMode, lun, cdb, cdbLen,
                                     (uint8_t)ext->Config.WriteAllowLun, ext->Config.WriteAllowStartLba,
                                     ext->Config.WriteAllowEndLba) ||
                (UkeUfsIsWriteCommand(cdb[0]) ?
                    (!UkeUfsCanWriteLun(ext, lun) || !UkeUfsValidateWriteTransfer(cdb, cdbLen, xferLen, dd)) :
                    dd == UFS_TRD_DD_WRITE))) {
        UkeUfsCompleteWithSense(ext, req, SRB_STATUS_ERROR, SCSISTAT_CHECK_CONDITION,
                                SCSI_SENSE_DATA_PROTECT, 0x27u, 0x00u);
        return TRUE;
    }

    slot = UkeUfsAllocSlot(ext);
    if (slot >= ext->MaxScsiSlots) {
        SrbSetSrbStatus(req, SRB_STATUS_BUSY);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    ucd = &ext->Ucds[slot];
    ucdPhys = ext->UcdsPhysBase + (uint64_t)slot * UFS_UCD_SLOT_STRIDE_BYTES;
    srbExt = UkeUfsRequestContext(ext, req);
    if (srbExt != NULL) {
        srbExt->Slot = (UCHAR)slot;
        srbExt->Active = TRUE;
        srbExt->UsedBounce = FALSE;
        srbExt->CdbOpcode = cdb[0];
        srbExt->Lun = lun;
        srbExt->MappedBuffer = (cdb[0] == 0x1Au || cdb[0] == 0x5Au) ?
                               UkeUfsRequestBuffer(ext, req) : NULL;
    }

    UkeUfsEncodeCommand(ucd, (uint8_t)slot, lun, dd, xferLen, cdb, cdbLen);
    if (ext->DumpMode != 0u && (cdb[0] == 0x35u || cdb[0] == 0x91u)) {
        ((UKE_UFSHCI_COMMAND_UPIU*)ucd->ReqBytes)->Cdb[1] &= 0xFDu; /* IMMED */
    }

    if (xferLen != 0u || cdb[0] == 0x42u) {
        ULONG cap = ext->Telemetry.Cap;
        uint16_t maxPrdt = ext->DumpMode != 0u ? UFS_DUMP_MAX_PRDT_ENTRIES : UFS_MAX_PRDT_ENTRIES;
        ULONG bounceCapacity = ext->DumpMode != 0u ? UFS_DUMP_BOUNCE_BYTES : (ULONG)sizeof(ucd->TailPad);
        PUCHAR bounce = ext->DumpMode != 0u ? ext->DumpBounceVirt : ucd->TailPad;
        uint64_t bouncePhys = ext->DumpMode != 0u ? ext->DumpBouncePhys :
                              ucdPhys + offsetof(UKE_UFS_UCD_SLOT, TailPad);
        PVOID buffer = NULL;

        /* Validate UNMAP on the exact immutable bytes that will reach the device. */
        if (cdb[0] == 0x42u) {
            buffer = UkeUfsRequestBuffer(ext, req);
            if (!UkeUfsCanWriteLun(ext, lun) || dd != UFS_TRD_DD_WRITE ||
                buffer == NULL || xferLen > bounceCapacity ||
                xferLen < 8u) {
                goto WriteProtected;
            }
            StorPortCopyMemory(bounce, buffer, xferLen);
            if (!UkeUfsIsUnmapPayloadAllowed((uint8_t)ext->Config.ReadOnlyMode, lun, cdb, cdbLen,
                                            bounce, xferLen, (uint8_t)ext->Config.WriteAllowLun,
                                            ext->Config.WriteAllowStartLba, ext->Config.WriteAllowEndLba)) {
                goto WriteProtected;
            }
            prdtCount = UkeUfsAppendPrdtSegment(ucd->Prdt, maxPrdt, 0u, bouncePhys, xferLen);
        } else {
            PSTOR_SCATTER_GATHER_LIST sgl = StorPortGetScatterGatherList(ext, (PSCSI_REQUEST_BLOCK)req);
            if (sgl != NULL && sgl->NumberOfElements <= maxPrdt) {
                ULONG remaining = xferLen;
                ULONG k;
                for (k = 0u; k < sgl->NumberOfElements; ++k) {
                    uint64_t pa = (uint64_t)sgl->List[k].PhysicalAddress.QuadPart;
                    ULONG len = sgl->List[k].Length;
                    if (len > remaining || !UkeUfsDmaRangeValid(pa, len, cap)) {
                        prdtCount = 0u;
                        break;
                    }
                    prdtCount = UkeUfsAppendPrdtSegment(ucd->Prdt, maxPrdt, prdtCount, pa, len);
                    if (prdtCount == 0u) {
                        break;
                    }
                    remaining -= len;
                }
                if (remaining != 0u) {
                    prdtCount = 0u;
                }
            }

            if (prdtCount == 0u && srbExt != NULL) {
                ULONG dmaBytes = (xferLen + 3u) & ~3u;
                if (ext->DumpMode != 0u && dmaBytes > bounceCapacity) {
                    return UkeUfsSubmitDumpBounce(ext, slot, req, cdb, cdbLen, dd);
                }
                if (dmaBytes <= bounceCapacity) {
                    buffer = UkeUfsRequestBuffer(ext, req);
                    if (buffer != NULL) {
                        UkeUfsMemZero(bounce, dmaBytes);
                        if (dd == UFS_TRD_DD_WRITE) {
                            StorPortCopyMemory(bounce, buffer, xferLen);
                        }
                        prdtCount = UkeUfsAppendPrdtSegment(ucd->Prdt, maxPrdt, 0u, bouncePhys, dmaBytes);
                        srbExt->UsedBounce = prdtCount != 0u;
                        srbExt->MappedBuffer = buffer;
                    }
                }
            }
        }

        if (prdtCount == 0u) {
            if (srbExt != NULL) {
                srbExt->Active = FALSE;
            }
            SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
            StorPortNotification(RequestComplete, ext, req);
            return TRUE;
        }
    }

    UkeUfsEncodeUtrd(
        &ext->Utrl[slot],
        ucdPhys,
        dd,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        prdtCount
    );

    UkeUfsSubmitSlot(ext, slot, req);
    return TRUE;

WriteProtected:
    if (srbExt != NULL) {
        srbExt->Active = FALSE;
    }
    UkeUfsCompleteWithSense(ext, req, SRB_STATUS_ERROR, SCSISTAT_CHECK_CONDITION,
                            SCSI_SENSE_DATA_PROTECT, 0x27u, 0x00u);
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN UkeUfsInterrupt(PVOID DeviceExtension) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    BOOLEAN handled = FALSE;
    ULONG fatalMask = 0u;
    ULONG pass;
    ULONG slot;

    if (ext->DumpMode != 0u || ext->ControllerStopped || ext->InReset) {
        return FALSE;
    }
    for (pass = 0u; pass < 8u; ++pass) {
        ULONG isVal = UkeUfsRegRead(ext, UFS_REG_IS);
        ULONG runtimeIs = isVal & UFS_IE_RUNTIME_MASK;
        ULONG active;
        ULONG dbr;
        ULONG completed;

        if (runtimeIs != 0u) {
            /* Clear interrupt status (W1C) BEFORE sampling UTRLDBR so completions
             * arriving concurrently cannot have their newly asserted UTRCS wiped
             * without being observed in UTRLDBR on this or the next pass. */
            UkeUfsRegWrite(ext, UFS_REG_IS, runtimeIs);
            UkeUfsMemBarrier();
            handled = TRUE;
            fatalMask |= (isVal & UFS_IS_FATAL_ERRORS);
        }

        active = ext->ActiveSlotMask & ((1u << ext->MaxScsiSlots) - 1u);
        dbr = UkeUfsRegRead(ext, UFS_REG_UTRLDBR);
        completed = active & ~dbr;
        if (completed == 0u) {
            break;
        }

        handled = TRUE;
        UkeUfsMemBarrier();
        for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
            if ((completed & (1u << slot)) != 0u) {
                UkeUfsCompleteSlot(ext, slot);
            }
        }
    }

    if (fatalMask != 0u) {
        StorPortNotification(ResetDetected, ext, 0);
    }
    return handled;
}

_Use_decl_annotations_
BOOLEAN UkeUfsResetBus(PVOID DeviceExtension, ULONG PathId) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    UNREFERENCED_PARAMETER(PathId);
    /* Under StorSynchronizeHalfDuplex, HwStorResetBus runs at DIRQL with
     * StartIoLock and InterruptLock already held by Storport. */
    return UkeUfsResetBusLocked(ext);
}

_Use_decl_annotations_
SCSI_ADAPTER_CONTROL_STATUS UkeUfsAdapterControl(
    PVOID DeviceExtension,
    SCSI_ADAPTER_CONTROL_TYPE ControlType,
    PVOID Parameters
) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    PSCSI_SUPPORTED_CONTROL_TYPE_LIST ctlList;

    switch (ControlType) {
    case ScsiQuerySupportedControlTypes:
        ctlList = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
        if (ctlList->MaxControlType > ScsiQuerySupportedControlTypes) {
            ctlList->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
        }
        if (ctlList->MaxControlType > ScsiStopAdapter) {
            ctlList->SupportedTypeList[ScsiStopAdapter] = TRUE;
        }
        if (ctlList->MaxControlType > ScsiRestartAdapter) {
            ctlList->SupportedTypeList[ScsiRestartAdapter] = TRUE;
        }
        return ScsiAdapterControlSuccess;

    case ScsiStopAdapter:
        if (ext->DumpMode == DUMP_MODE_MARK_MEMORY || ext->MmioBase == NULL || ext->ControllerStopped) {
            return ScsiAdapterControlSuccess;
        }
        {
            BOOLEAN wasReady = ext->AdapterReady;
            BOOLEAN drained;
            ULONG slot;

            ext->AdapterReady = FALSE;
            UkeUfsRegWrite(ext, UFS_REG_IE, 0u);
            drained = UkeUfsWaitDoorbell(ext, UINT32_MAX, 20000u) &&
                      UkeUfsRegRead(ext, UFS_REG_UTMRLDBR) == 0u &&
                      (UkeUfsRegRead(ext, UFS_REG_IS) & UFS_IS_FATAL_ERRORS) == 0u;
            if (drained) {
                for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
                    if (ext->SlotSrbs[slot] != NULL) {
                        UkeUfsCompleteSlot(ext, slot);
                    }
                }
                if (wasReady && UkeUfsCanWriteLun(ext, UFS_UKE_WINDOWS_LUN)) {
                    /* Leave AHIT enabled until the final command wakes the link. */
                    (VOID)UkeUfsSyncCacheLun(ext, UFS_UKE_WINDOWS_LUN);
                }
            }
            (VOID)UkeUfsStopController(ext);
            for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
                PVOID srb = ext->SlotSrbs[slot];
                if (srb != NULL) {
                    PUKE_UFS_SRB_EXT srbExt = UkeUfsRequestContext(ext, srb);
                    if (srbExt != NULL) {
                        srbExt->Active = FALSE;
                    }
                    ext->SlotSrbs[slot] = NULL;
                    ext->ActiveSlotMask &= ~(1u << slot);
                    SrbSetSrbStatus(srb, SRB_STATUS_BUS_RESET);
                    StorPortNotification(RequestComplete, ext, srb);
                }
            }
            ext->ActiveSlotMask = 0u;
            ext->InternalSlotBusy = FALSE;
            return ScsiAdapterControlSuccess;
        }

    case ScsiRestartAdapter:
        if (ext->DumpMode == DUMP_MODE_MARK_MEMORY || ext->AdapterReady) {
            return ScsiAdapterControlSuccess;
        }
        /* ScsiRestartAdapter runs at DIRQL: NEVER pass AtPassive=TRUE. */
        ext->AdapterReady = (ext->MmioBase != NULL) ? UkeUfsInitController(ext, FALSE) : FALSE;
        return ext->AdapterReady ? ScsiAdapterControlSuccess : ScsiAdapterControlUnsuccessful;

    default:
        return ScsiAdapterControlUnsuccessful;
    }
}

ULONG DriverEntry(_In_ PVOID DriverObject, _In_ PVOID RegistryPath) {
    HW_INITIALIZATION_DATA init;
    UkeUfsMemZero(&init, sizeof(init));

    init.HwInitializationDataSize = sizeof(HW_INITIALIZATION_DATA);
    init.AdapterInterfaceType = (INTERFACE_TYPE)17; /* ACPIBus */
    init.HwInitialize = UkeUfsHwInitialize;
    init.HwStartIo = UkeUfsStartIo;
    init.HwInterrupt = UkeUfsInterrupt;
#pragma warning(push)
#pragma warning(disable: 4152)
    init.HwFindAdapter = UkeUfsFindAdapter;
#pragma warning(pop)
    init.HwResetBus = UkeUfsResetBus;
    init.HwAdapterControl = UkeUfsAdapterControl;
    init.HwBuildIo = UkeUfsBuildIo;

    init.DeviceExtensionSize = sizeof(UKE_UFS_EXTENSION);
    init.SpecificLuExtensionSize = 4u;
    init.SrbExtensionSize = sizeof(UKE_UFS_SRB_EXT);
    init.NumberOfAccessRanges = 6u;
    init.MapBuffers = STOR_MAP_NON_READ_WRITE_BUFFERS;
    init.NeedPhysicalAddresses = TRUE;
    init.TaggedQueuing = TRUE;
    init.AutoRequestSense = TRUE;
    init.MultipleRequestPerLu = TRUE;
    init.FeatureSupport = STOR_FEATURE_ADAPTER_NOT_REQUIRE_IO_PORT |
                          STOR_FEATURE_DUMP_POINTERS |
                          STOR_FEATURE_DUMP_RESUME_CAPABLE |
                          STOR_FEATURE_DUMP_16_BYTE_ALIGNMENT;
    init.SrbTypeFlags = SRB_TYPE_FLAG_SCSI_REQUEST_BLOCK |
                        SRB_TYPE_FLAG_STORAGE_REQUEST_BLOCK;

    return StorPortInitialize(DriverObject, RegistryPath, &init, NULL);
}
