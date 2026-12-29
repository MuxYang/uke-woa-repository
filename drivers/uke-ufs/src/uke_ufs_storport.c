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
static HW_DPC_ROUTINE UkeUfsRecoveryDpc;
static STOR_SYNCHRONIZED_ACCESS UkeUfsStopAdapterSynced;

#define UKE_UFS_LOG_TIMEOUT_RESET  0x55465301u
#define UKE_UFS_LOG_PORT_RESET     0x55465302u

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

static VOID UkeUfsClearSrbExt(_In_opt_ PUKE_UFS_SRB_EXT SrbExt) {
    if (SrbExt != NULL) {
        SrbExt->Active = FALSE;
        SrbExt->Prebuilt = FALSE;
        SrbExt->Sgl = NULL;
    }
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
    UkeUfsClearSrbExt(UkeUfsRequestContext(Ext, Srb));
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
            SrbSetSenseInfoBufferLength(srb, (UCHAR)copy);
            srbStatus |= SRB_STATUS_AUTOSENSE_VALID;
        }
    } else if (res.ScsiStatus == SCSISTAT_BUSY || res.ScsiStatus == SCSISTAT_QUEUE_FULL) {
        srbStatus = SRB_STATUS_BUSY;
    }

Complete:
    SrbSetSrbStatus(srb, srbStatus);
    UkeUfsClearSrbExt(srbExt);
    UkeUfsSlotReleaseBarrier();
    Ext->SlotSrbs[Slot] = NULL;
    Ext->ActiveSlotMask &= ~(1u << Slot);
    ++Ext->Diag.CompleteCount;
    if (Ext->DumpMode == 0u &&
        res.Ocs == UFS_TRD_OCS_SUCCESS &&
        res.UpiuTransType == UFS_UPIU_TX_RESPONSE) {
        Ext->ConsecutiveTimeoutResets = 0u;
    }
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
    if (!ext->AdapterReady || ext->InReset || ext->ControllerStopped || ext->RecoveryPending ||
        ext->SlotSrbs[ctx->Slot] != NULL || (ext->ActiveSlotMask & bit) != 0u ||
        (UkeUfsRegRead(ext, UFS_REG_UTRLDBR) & bit) != 0u) {
        ++ext->Diag.BusyCount;
        return FALSE;
    }
    if (ext->UtriacrActive) {
        /* Keep Q1T1 latency at zero aggregation delay; coalesce completions when QD >= 2. */
        if (ext->ActiveSlotMask == 0u) {
            ext->Utrl[ctx->Slot].Dw0 |= UFS_TRD_INT_CMD;
        } else {
            ext->Utrl[ctx->Slot].Dw0 &= ~UFS_TRD_INT_CMD;
        }
    }
    ext->SlotSrbs[ctx->Slot] = ctx->Srb;
    ext->ActiveSlotMask |= bit;
    ++ext->Diag.SubmitCount;
    UkeUfsDmaWriteBarrier();
    UkeUfsRegWrite(ext, UFS_REG_UTRLDBR, bit);
    return TRUE;
}

static BOOLEAN UkeUfsPollDumpSlot(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Slot, _In_ ULONG TimeoutUs) {
    ULONG bit = 1u << Slot;

    if ((UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & bit) == 0u &&
        (UkeUfsRegRead(Ext, UFS_REG_IS) & UFS_IS_FATAL_ERRORS) == 0u) {
        UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_DUMP_MASK);
        UkeUfsMemBarrier();
        UkeUfsRegWrite(Ext, UFS_REG_UTRLDBR, bit);
        if (UkeUfsWaitDoorbell(Ext, bit, TimeoutUs) &&
            (UkeUfsRegRead(Ext, UFS_REG_IS) & UFS_IS_FATAL_ERRORS) == 0u) {
            UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_DUMP_MASK);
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
            UkeUfsClearSrbExt(UkeUfsRequestContext(Ext, Srb));
            SrbSetSrbStatus(Srb, SRB_STATUS_BUSY);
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

typedef struct _UKE_UFS_TIMEOUT_CTX {
    UCHAR Lun;
    UCHAR TmFunc;
    UCHAR Slot;
    PVOID TargetSrb;
    BOOLEAN Escalate;
    UKE_UFS_CAPTURED_SRBS Captured;
} UKE_UFS_TIMEOUT_CTX;

/* InterruptLock protects both slot ownership and the diagnostic record.
 * Take the sample before TM, W1C, UTRLCLR or masking IE. Leave UIC errors for the ISR. */
static VOID UkeUfsCaptureTimeoutSynced(_In_ PUKE_UFS_EXTENSION Ext) {
    UKE_UFS_RUNTIME_DIAG* diag = &Ext->Diag;
    diag->LastTimeoutHcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
    diag->LastTimeoutIs = UkeUfsRegRead(Ext, UFS_REG_IS);
    diag->LastTimeoutIe = UkeUfsRegRead(Ext, UFS_REG_IE);
    diag->LastTimeoutUtrlrsr = UkeUfsRegRead(Ext, UFS_REG_UTRLRSR);
    diag->LastTimeoutDbr = UkeUfsRegRead(Ext, UFS_REG_UTRLDBR);
    diag->LastTimeoutActiveMask = Ext->ActiveSlotMask;
    if ((diag->LastTimeoutActiveMask & ~diag->LastTimeoutDbr) != 0u) {
        ++diag->MissedIrqCount;
    }
}

/* FALSE means an abort target has already gone away. Otherwise the caller
 * either polls the submitted TM or escalates without issuing one. */
static STOR_SYNCHRONIZED_ACCESS UkeUfsInspectTimeoutSynced;
static BOOLEAN UkeUfsInspectTimeoutSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_TIMEOUT_CTX* ctx = (UKE_UFS_TIMEOUT_CTX*)Context;
    UKE_UFS_RUNTIME_DIAG* diag = &ext->Diag;

    if (ctx->TmFunc == UFS_TM_FUNC_ABORT_TASK) {
        ++diag->AbortCount;
        if (ctx->TargetSrb == NULL) {
            return FALSE;
        }
        for (ctx->Slot = 0u; ctx->Slot < ext->MaxScsiSlots; ++ctx->Slot) {
            if (ext->SlotSrbs[ctx->Slot] == ctx->TargetSrb) {
                break;
            }
        }
        if (ctx->Slot == ext->MaxScsiSlots) {
            return FALSE;
        }
    } else {
        ++diag->LunResetCount;
        ctx->Slot = 0u;
    }

    ctx->Escalate = TRUE;
    if (ext->MmioBase != NULL && !ext->InReset && !ext->AdapterStopped && !ext->ControllerStopped) {
        UkeUfsCaptureTimeoutSynced(ext);
        if (!ext->RecoveryPending && ext->AdapterReady &&
            !UkeUfsShouldEscalateReset(diag->LastTimeoutHcs, diag->LastTimeoutIs, diag->LastTimeoutIe,
                                       diag->LastTimeoutUtrlrsr, diag->LastTimeoutActiveMask,
                                       diag->LastTimeoutDbr, ext->ConsecutiveTimeoutResets)) {
            ctx->Escalate = !UkeUfsSendTaskMgmt(ext, ctx->Lun, ctx->TmFunc, ctx->Slot);
        }
    }
    if (ctx->Escalate) {
        ++diag->TimeoutEscalationCount;
    }
    return TRUE;
}

static BOOLEAN UkeUfsControllerHealthySynced(_In_ PUKE_UFS_EXTENSION Ext) {
    if (!Ext->AdapterReady || Ext->InReset || Ext->AdapterStopped || Ext->ControllerStopped ||
        Ext->RecoveryPending || Ext->MmioBase == NULL) {
        return FALSE;
    }
    /* Other LUNs can finish during the poll. Leave their UTRCS for the ISR. */
    return UkeUfsTransferListHealthy(UkeUfsRegRead(Ext, UFS_REG_HCS), UkeUfsRegRead(Ext, UFS_REG_IS),
                                     UkeUfsRegRead(Ext, UFS_REG_IE), UkeUfsRegRead(Ext, UFS_REG_UTRLRSR)) != 0;
}

static VOID UkeUfsMaskInterrupts(_In_ PUKE_UFS_EXTENSION Ext);

/* Finish all fallible work before detaching any SRB. On failure the full
 * reset still owns every slot, including those whose doorbell just cleared. */
static BOOLEAN UkeUfsClearTimeoutSlotsSynced(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Mask) {
    if (!UkeUfsControllerHealthySynced(Ext)) {
        return FALSE;
    }
    if (Mask != 0u) {
        UkeUfsRegWrite(Ext, UFS_REG_UTRLCLR, ~Mask);
        if (!UkeUfsWaitDoorbell(Ext, Mask, 10000u) || !UkeUfsControllerHealthySynced(Ext)) {
            /* Mask interrupts before releasing InterruptLock so the ISR cannot
             * mis-complete UTRLCLR-cleared slots as INTERNAL_ERROR before
             * UkeUfsResetBusCommon enters UkeUfsBeginResetSynced. */
            UkeUfsMaskInterrupts(Ext);
            return FALSE;
        }
    }
    ++Ext->ConsecutiveTimeoutResets;
    return TRUE;
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsClearSlotSynced;
static BOOLEAN UkeUfsClearSlotSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_TIMEOUT_CTX* ctx = (UKE_UFS_TIMEOUT_CTX*)Context;
    ULONG slot = ctx->Slot;
    ctx->Captured.Count = 0u;
    /* An ISR completion during TM wins the abort race and proves progress. */
    if (ext->SlotSrbs[slot] != ctx->TargetSrb) {
        return UkeUfsControllerHealthySynced(ext);
    }
    if (!UkeUfsClearTimeoutSlotsSynced(ext, 1u << slot)) {
        return FALSE;
    }
    ctx->Captured.Srbs[ctx->Captured.Count++] = ext->SlotSrbs[slot];
    ext->SlotSrbs[slot] = NULL;
    ext->ActiveSlotMask &= ~(1u << slot);
    ++ext->Diag.CompleteCount;
    return TRUE;
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsClearLunSlotsSynced;
static BOOLEAN UkeUfsClearLunSlotsSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_TIMEOUT_CTX* ctx = (UKE_UFS_TIMEOUT_CTX*)Context;
    ULONG slot;
    ULONG clearMask = 0u;

    ctx->Captured.Count = 0u;
    for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
        PVOID activeSrb = ext->SlotSrbs[slot];
        if (activeSrb != NULL && SrbGetLun(activeSrb) == ctx->Lun) {
            clearMask |= (1u << slot);
        }
    }
    if (!UkeUfsClearTimeoutSlotsSynced(ext, clearMask)) {
        return FALSE;
    }
    for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
        if ((clearMask & (1u << slot)) != 0u) {
            ctx->Captured.Srbs[ctx->Captured.Count++] = ext->SlotSrbs[slot];
            ext->SlotSrbs[slot] = NULL;
        }
    }
    ext->ActiveSlotMask &= ~clearMask;
    ext->Diag.CompleteCount += ctx->Captured.Count;
    return TRUE;
}

static VOID UkeUfsCompleteDetached(_In_ PUKE_UFS_EXTENSION Ext, _In_ PVOID Srb, _In_ UCHAR Status) {
    UkeUfsClearSrbExt(UkeUfsRequestContext(Ext, Srb));
    SrbSetSrbStatus(Srb, Status);
    StorPortNotification(RequestComplete, Ext, Srb);
}

static VOID UkeUfsCompleteResetSrbs(_In_ PUKE_UFS_EXTENSION Ext, _In_ const UKE_UFS_CAPTURED_SRBS* Captured) {
    ULONG i;
    for (i = 0u; i < Captured->Count; ++i) {
        UkeUfsCompleteDetached(Ext, Captured->Srbs[i], SRB_STATUS_BUS_RESET);
    }
}

static VOID UkeUfsMaskInterrupts(_In_ PUKE_UFS_EXTENSION Ext) {
    UkeUfsRegWrite(Ext, UFS_REG_IE, 0u);
    (VOID)UkeUfsRegRead(Ext, UFS_REG_IE);
    UkeUfsMemBarrier();
}

/* Called with InterruptLock or during serialized, polled dump initialization. */
static VOID UkeUfsPublishController(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN Ready) {
    Ext->UicWindow.Count = 0u;
    Ext->AdapterReady = Ready;
    Ext->InReset = FALSE;
    if (Ready && Ext->DumpMode == 0u) {
        UkeUfsMemBarrier();
        UkeUfsRegWrite(Ext, UFS_REG_IE, UFS_IE_RUNTIME_MASK);
    }
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsPublishSynced;
static BOOLEAN UkeUfsPublishSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    UkeUfsPublishController((PUKE_UFS_EXTENSION)HwDeviceExtension, *(PBOOLEAN)Context);
    return TRUE;
}

typedef enum _UKE_UFS_RESET_SOURCE {
    UkeUfsRequestedReset,
    UkeUfsDpcReset
} UKE_UFS_RESET_SOURCE;

typedef struct _UKE_UFS_RESET_CTX {
    UKE_UFS_RESET_SOURCE Source;
    const UKE_UFS_TIMEOUT_CTX* Timeout;
    UKE_UFS_CAPTURED_SRBS Captured;
} UKE_UFS_RESET_CTX;

/* Consume a pending fault exactly once, including when a port reset or a
 * power transition beats a queued DPC to the interrupt lock. */
static VOID UkeUfsConsumeFault(_In_ PUKE_UFS_EXTENSION Ext) {
    UkeUfsLatchAhitFallback(Ext->RecoveryPending && Ext->FaultAhitActive,
                            &Ext->AhitFallbackDisabled, &Ext->Diag.AhitErrorCount);
    Ext->RecoveryPending = FALSE;
    Ext->RecoverOnStartIo = FALSE;
    Ext->FaultAhitActive = FALSE;
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsBeginResetSynced;
static BOOLEAN UkeUfsBeginResetSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_RESET_CTX* ctx = (UKE_UFS_RESET_CTX*)Context;
    if (ext->InReset || ext->AdapterStopped || ext->MmioBase == NULL ||
        (ctx->Source == UkeUfsDpcReset && (!ext->RecoveryPending || ext->ControllerStopped))) {
        return FALSE;
    }
    if (ctx->Source == UkeUfsRequestedReset) {
        /* A TM failure must retain the original pre-clear evidence. */
        if (ctx->Timeout == NULL && !ext->ControllerStopped) {
            UkeUfsCaptureTimeoutSynced(ext);
        }
        if (ctx->Timeout != NULL && !ctx->Timeout->Escalate) {
            /* TM poll, service response or post-TM clear failed. */
            ++ext->Diag.TimeoutEscalationCount;
        }
        if (!ext->ControllerStopped) {
            UkeUfsRecordAhitFault(ext);
        }
    }
    UkeUfsMaskInterrupts(ext);
    ext->InReset = TRUE;
    ext->AdapterReady = FALSE;
    UkeUfsConsumeFault(ext);
    (VOID)UkeUfsDisableAhit(ext);
    ++ext->Diag.BusResetCount;
    if (ctx->Source == UkeUfsDpcReset) {
        ++ext->Diag.DpcRecoveryCount;
    }

    /* Detach before the first fallible HCE operation. The caller keeps the
     * requests alive across shutdown, even if HCE needs several attempts. */
    UkeUfsCaptureResetSlots(ext->SlotSrbs, &ext->ActiveSlotMask, &ext->InternalSlotBusy, &ctx->Captured);
    ext->Diag.CompleteCount += ctx->Captured.Count;
    return TRUE;
}

static BOOLEAN UkeUfsRecoverController(_In_ PUKE_UFS_EXTENSION Ext) {
    ULONG attempt;
    ULONG configuredSkipHs = Ext->Config.SkipHsInit;
    BOOLEAN ready = FALSE;
    Ext->WatchdogLow = FALSE;
    for (attempt = 1u; attempt <= UFS_RECOVERY_ATTEMPTS; ++attempt) {
        UKE_UFS_RECOVERY_STEP step = UkeUfsRecoveryStep(attempt, configuredSkipHs, Ext->AhitFallbackDisabled);
        if (attempt > 1u) {
            ULONG i;
            for (i = 0u; i < 20u; ++i) {
                StorPortStallExecution(50u);
            }
        }
        Ext->AhitFallbackDisabled = step.DisableAhit;
        Ext->Config.SkipHsInit = step.SkipHsInit;
        Ext->ResetStallUsRemaining = 250000u;
        /* Init starts with StopController on every attempt. No descriptor is
         * reused until HCE clears and both doorbells are verified idle. */
        ready = UkeUfsInitController(Ext, FALSE);
        if (ready || Ext->WatchdogLow) {
            break;
        }
    }
    Ext->Config.SkipHsInit = configuredSkipHs;
    return ready;
}

static BOOLEAN UkeUfsResetBusCommon(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ UKE_UFS_RESET_SOURCE Source,
    _In_opt_ const UKE_UFS_TIMEOUT_CTX* Timeout
) {
    UKE_UFS_RESET_CTX ctx;
    STOR_LOCK_HANDLE startIo;
    BOOLEAN ready = FALSE;
    BOOLEAN paused = FALSE;

    if (Ext->DumpMode != 0u) {
        return Ext->AdapterReady;
    }

    /* StartIo and HwResetBus already own StartIoLock. A DPC must acquire it
     * first, including against polled RPMB, GPT and task management commands.
     * Only short ownership transitions run under InterruptLock at DIRQL. */
    if (Source == UkeUfsDpcReset) {
        StorPortAcquireSpinLock(Ext, StartIoLock, NULL, &startIo);
    }
    ctx.Source = Source;
    ctx.Timeout = Timeout;
    if (StorPortSynchronizeAccess(Ext, UkeUfsBeginResetSynced, &ctx)) {
        if (Source == UkeUfsDpcReset) {
            paused = StorPortPause(Ext, 1u);
        } else if (Timeout != NULL) {
            StorPortLogError(Ext, NULL, 0u, 0u, Timeout->Lun, SP_REQUEST_TIMEOUT, UKE_UFS_LOG_TIMEOUT_RESET);
        } else {
            StorPortLogError(Ext, NULL, 0u, 0u, 0u, SP_INTERNAL_ADAPTER_ERROR, UKE_UFS_LOG_PORT_RESET);
        }
        ready = UkeUfsRecoverController(Ext);
        UkeUfsCompleteResetSrbs(Ext, &ctx.Captured);
        if (ready) {
            ++Ext->Diag.RecoverySuccessCount;
        } else {
            ++Ext->Diag.RecoveryFailCount;
        }
        (VOID)StorPortSynchronizeAccess(Ext, UkeUfsPublishSynced, &ready);
    }
    if (Source == UkeUfsDpcReset) {
        StorPortReleaseSpinLock(Ext, &startIo);
        if (paused) {
            (VOID)StorPortResume(Ext);
        }
    }
    return ready;
}

_Use_decl_annotations_
static VOID UkeUfsRecoveryDpc(PSTOR_DPC Dpc, PVOID HwDeviceExtension, PVOID SystemArgument1, PVOID SystemArgument2) {
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    (VOID)UkeUfsResetBusCommon((PUKE_UFS_EXTENSION)HwDeviceExtension, UkeUfsDpcReset, NULL);
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsAllocSlotSynced;
static BOOLEAN UkeUfsAllocSlotSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    ULONG slot;
    if (ext->AdapterReady && !ext->InReset && !ext->ControllerStopped && !ext->RecoveryPending) {
        ULONG busy = ext->ActiveSlotMask | UkeUfsRegRead(ext, UFS_REG_UTRLDBR);
        for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
            if ((busy & (1u << slot)) == 0u && ext->SlotSrbs[slot] == NULL) {
                *(PULONG)Context = slot;
                return TRUE;
            }
        }
    }
    ++ext->Diag.BusyCount;
    return FALSE;
}

static ULONG UkeUfsAllocSlot(_In_ PUKE_UFS_EXTENSION Ext) {
    ULONG slot = UFS_MAX_TRD_SLOTS;
    /* StartIoLock excludes other producers throughout descriptor preparation.
     * The ISR only frees slots. Recheck ownership and recovery at submission. */
    if (Ext->DumpMode != 0u) {
        (VOID)UkeUfsAllocSlotSynced(Ext, &slot);
    } else {
        (VOID)StorPortSynchronizeAccess(Ext, UkeUfsAllocSlotSynced, &slot);
    }
    return slot;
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
        (ext->DumpMode != 0u) ? UFS_DUMP_MAX_PRDT_BREAKS : (UFS_MAX_PRDT_ENTRIES - 4u);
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
    /* Normal StartIo and bus reset explicitly synchronize with InterruptLock.
     * Full duplex avoids recursive acquisition on half-duplex callback paths. */
    ConfigInfo->SynchronizationModel = ext->DumpMode != 0u ? StorSynchronizeHalfDuplex :
                                                            StorSynchronizeFullDuplex;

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

static VOID UkeUfsConfigurePerfOpts(_In_ PUKE_UFS_EXTENSION Ext) {
    PERF_CONFIGURATION_DATA perf;
    ULONG status;

    if (Ext->DumpMode != 0u) {
        return;
    }
    UkeUfsMemZero(&perf, sizeof(perf));
    perf.Version = STOR_PERF_VERSION;
    perf.Size = sizeof(perf);
    status = StorPortInitializePerfOpts(Ext, TRUE, &perf);
    if (status != STOR_STATUS_SUCCESS) {
        return;
    }
    if ((perf.Flags & STOR_PERF_DPC_REDIRECTION) == 0u) {
        return;
    }
    /*
     * Enable ONLY STOR_PERF_DPC_REDIRECTION to spread completion DPCs across
     * ARM64 cores. Never enable STOR_PERF_OPTIMIZE_FOR_COMPLETION_DURING_STARTIO
     * without STOR_PERF_CONCURRENT_CHANNELS.
     */
    perf.Flags = STOR_PERF_DPC_REDIRECTION;
    (VOID)StorPortInitializePerfOpts(Ext, FALSE, &perf);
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
    /* StorPortInitializeDpc requires the passive stage of HwInitialize.
     * Keep the synchronous boot path if the port does not support DPCs. */
    if (!StorPortEnablePassiveInitialization(ext, UkeUfsPassiveInitialize)) {
        UkeUfsConfigurePerfOpts(ext);
        UkeUfsPublishController(ext, UkeUfsInitController(ext, FALSE));
        return ext->AdapterReady;
    }
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN UkeUfsPassiveInitialize(PVOID DeviceExtension) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    BOOLEAN ok;
    StorPortInitializeDpc(ext, &ext->RecoveryDpc, UkeUfsRecoveryDpc);
    ext->RecoveryDpcReady = TRUE;
    UkeUfsConfigurePerfOpts(ext);
    ok = UkeUfsInitController(ext, TRUE);
    (VOID)StorPortSynchronizeAccess(ext, UkeUfsPublishSynced, &ok);
    return ok;
}

_Use_decl_annotations_
BOOLEAN UkeUfsBuildIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    PVOID req = (PVOID)Srb;
    PUKE_UFS_SRB_EXT srbExt;
    const UCHAR* cdb;
    UCHAR cdbLen;
    ULONG xferLen;
    ULONG srbFlags;
    UCHAR dd = UFS_TRD_DD_NONE;

    if (ext->DumpMode != 0u || SrbGetSrbFunction(req) != SRB_FUNCTION_EXECUTE_SCSI) {
        return TRUE;
    }
    srbExt = UkeUfsRequestContext(ext, req);
    if (srbExt == NULL) {
        return TRUE;
    }
    srbExt->Prebuilt = FALSE;
    srbExt->Sgl = NULL;

    cdb = (const UCHAR*)SrbGetCdb(req);
    cdbLen = SrbGetCdbLength(req);
    if (cdb == NULL || cdbLen == 0u || cdbLen > 16u || cdb[0] == 0x42u) {
        return TRUE;
    }
    xferLen = SrbGetDataTransferLength(req);
    if (xferLen > 0u && xferLen <= ext->MaxTransferLength) {
        srbFlags = SrbGetSrbFlags(req) & (SRB_FLAGS_DATA_OUT | SRB_FLAGS_DATA_IN);
        if (srbFlags == SRB_FLAGS_DATA_OUT) {
            dd = UFS_TRD_DD_WRITE;
        } else if (srbFlags == SRB_FLAGS_DATA_IN) {
            dd = UFS_TRD_DD_READ;
        }
        if (dd != UFS_TRD_DD_NONE) {
            srbExt->Sgl = StorPortGetScatterGatherList(ext, Srb);
            if (srbExt->Sgl != NULL) {
                srbExt->Prebuilt = TRUE;
            }
        }
    }
    return TRUE;
}

static BOOLEAN UkeUfsIsAdapterRemoval(_In_ PSCSI_REQUEST_BLOCK Srb) {
    STOR_PNP_ACTION action;
    ULONG flags;
    if (Srb->Function == SRB_FUNCTION_STORAGE_REQUEST_BLOCK) {
        PSRBEX_DATA_PNP pnp = (PSRBEX_DATA_PNP)SrbGetPrimarySrbExData((PSTORAGE_REQUEST_BLOCK)Srb);
        if (pnp == NULL || pnp->Length < SRBEX_DATA_PNP_LENGTH) {
            return FALSE;
        }
        flags = pnp->SrbPnPFlags;
        action = pnp->PnPAction;
    } else {
        PSCSI_PNP_REQUEST_BLOCK pnp = (PSCSI_PNP_REQUEST_BLOCK)Srb;
        flags = pnp->SrbPnPFlags;
        action = pnp->PnPAction;
    }
    return (flags & SRB_PNP_FLAGS_ADAPTER_REQUEST) != 0u &&
           (action == StorRemoveDevice || action == StorSurpriseRemoval);
}

static STOR_SYNCHRONIZED_ACCESS UkeUfsSnapshotSynced;
static BOOLEAN UkeUfsSnapshotSynced(_In_ PVOID HwDeviceExtension, _In_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_RUNTIME_DIAG* diag = &ext->Diag;
    diag->Magic = UKE_UFS_DIAG_MAGIC;
    diag->Version = UKE_UFS_DIAG_VERSION;
    diag->Size = sizeof(*diag);
    diag->AdapterReady = ext->AdapterReady;
    diag->InReset = ext->InReset;
    diag->ControllerStopped = ext->ControllerStopped;
    diag->RecoveryPending = ext->RecoveryPending;
    diag->AhitActive = ext->AhitActive;
    diag->AhitFallbackDisabled = ext->AhitFallbackDisabled;
    diag->ActiveSlotMask = ext->ActiveSlotMask;
    /* Never read the five clear-on-read UIC registers here. */
    if (ext->MmioBase != NULL && !ext->ControllerStopped && !ext->AdapterStopped) {
        diag->CurrentHcs = UkeUfsRegRead(ext, UFS_REG_HCS);
        diag->CurrentIs = UkeUfsRegRead(ext, UFS_REG_IS);
        diag->CurrentIe = UkeUfsRegRead(ext, UFS_REG_IE);
        diag->CurrentAhit = UkeUfsRegRead(ext, UFS_REG_AHIT);
        diag->CurrentUtrldbr = UkeUfsRegRead(ext, UFS_REG_UTRLDBR);
    } else {
        diag->CurrentHcs = 0u;
        diag->CurrentIs = 0u;
        diag->CurrentIe = 0u;
        diag->CurrentAhit = 0u;
        diag->CurrentUtrldbr = 0u;
    }
    StorPortCopyMemory(Context, diag, sizeof(*diag));
    return TRUE;
}

static BOOLEAN UkeUfsSignatureEquals(_In_reads_(8) const UCHAR* Signature, _In_ const char* Expected) {
    ULONG i;
    for (i = 0u; i < 8u; ++i) {
        if (Signature[i] != (UCHAR)Expected[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

static UCHAR UkeUfsIoControl(_In_ PUKE_UFS_EXTENSION Ext, _In_ PSCSI_REQUEST_BLOCK Srb) {
    PVOID dataBuf = UkeUfsRequestBuffer(Ext, Srb);
    ULONG bufLen = SrbGetDataTransferLength(Srb);
    PSRB_IO_CONTROL sic;
    ULONG payloadAvail;
    PUCHAR payload;

    if (dataBuf == NULL) {
        dataBuf = SrbGetDataBuffer(Srb);
    }
    if (dataBuf == NULL || bufLen < sizeof(SRB_IO_CONTROL)) {
        return SRB_STATUS_INVALID_REQUEST;
    }
    sic = (PSRB_IO_CONTROL)dataBuf;
    if (sic->HeaderLength < sizeof(*sic) || sic->HeaderLength > bufLen) {
        return SRB_STATUS_INVALID_REQUEST;
    }
    payloadAvail = bufLen - sic->HeaderLength;
    payload = (PUCHAR)dataBuf + sic->HeaderLength;

    if (UkeUfsSignatureEquals(sic->Signature, UKE_UFS_DIAG_SIGNATURE)) {
        if (sic->ControlCode != UKE_UFS_DIAG_CTL_READ || sic->HeaderLength != sizeof(*sic) ||
            sic->Length < sizeof(UKE_UFS_RUNTIME_DIAG) || sic->Length > payloadAvail) {
            return SRB_STATUS_INVALID_REQUEST;
        }
        if (!StorPortSynchronizeAccess(Ext, UkeUfsSnapshotSynced, payload)) {
            return SRB_STATUS_BUSY;
        }
        sic->Length = sizeof(UKE_UFS_RUNTIME_DIAG);
        sic->ReturnCode = 0u;
        SrbSetDataTransferLength(Srb, sic->HeaderLength + sic->Length);
        return SRB_STATUS_SUCCESS;
    }

    if (Ext->RecoveryPending) {
        ++Ext->Diag.BusyCount;
        return SRB_STATUS_BUSY;
    }
    if (UkeUfsSignatureEquals(sic->Signature, UKE_UFS_RPMB_SIGNATURE)) {
        if (sic->ControlCode == UKE_UFS_RPMB_CTL_GET_INFO && payloadAvail >= sizeof(UKE_UFS_RPMB_INFO_DATA)) {
            sic->ReturnCode = UkeUfsRpmbGetInfo(Ext, (UKE_UFS_RPMB_INFO_DATA*)payload);
        } else if (sic->ControlCode == UKE_UFS_RPMB_CTL_READ_FRAMES &&
                   payloadAvail >= sizeof(UKE_UFS_RPMB_READ_HDR)) {
            UKE_UFS_RPMB_READ_HDR* rh = (UKE_UFS_RPMB_READ_HDR*)payload;
            sic->ReturnCode = UkeUfsRpmbReadFrames(Ext, rh, payload + sizeof(*rh), payloadAvail - (ULONG)sizeof(*rh));
        } else {
            sic->ReturnCode = UKE_UFS_RPMB_ERR_INVALID;
        }
    } else if (UkeUfsSignatureEquals(sic->Signature, UKE_UFS_GPT_SIGNATURE)) {
        if (sic->ControlCode == UKE_UFS_GPT_CTL_WRITE_LBA && payloadAvail >= sizeof(UKE_UFS_GPT_WRITE_HDR)) {
            UKE_UFS_GPT_WRITE_HDR* gh = (UKE_UFS_GPT_WRITE_HDR*)payload;
            sic->ReturnCode = UkeUfsGptWriteLbas(Ext, gh, payload + sizeof(*gh), payloadAvail - (ULONG)sizeof(*gh));
        } else if (sic->ControlCode == UKE_UFS_GPT_CTL_SET_BOOT_LUN &&
                   payloadAvail >= sizeof(UKE_UFS_GPT_BOOTLUN_REQ)) {
            UKE_UFS_GPT_BOOTLUN_REQ* br = (UKE_UFS_GPT_BOOTLUN_REQ*)payload;
            sic->ReturnCode = UkeUfsSetBootLunEn(Ext, br->BootLunEn);
        } else {
            sic->ReturnCode = UKE_UFS_GPT_ERR_INVALID;
        }
    } else {
        return SRB_STATUS_INVALID_REQUEST;
    }
    return SRB_STATUS_SUCCESS;
}

_Use_decl_annotations_
BOOLEAN UkeUfsStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    PVOID req = (PVOID)Srb;
    ULONG func = SrbGetSrbFunction(req);
    UCHAR lun;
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
            /*
             * Per Microsoft MINIPORT_DUMP_POINTERS contract for physical miniports:
             * - Version = DUMP_MINIPORT_VERSION_1, Size = sizeof(*dp)
             * - AdapterObject = NULL and MappedRegisterBase = NULL (Storport owns
             *   MappedAddressList / PMAPPED_ADDRESS*; passing raw ext->MmioBase
             *   corrupts MappedRegisterBase and triggers STATUS_CONFLICTING_ADDRESSES)
             * - Do not overwrite Storport-initialized fields (SystemIoBusNumber,
             *   AdapterInterfaceType, AccessRanges, NumberOfAccessRanges, Master)
             * - Leave DriverName empty so Storport loads the physical miniport from
             *   its DriverStore (DIRID 13) ServiceBinary path.
             */
            dp->Version = DUMP_MINIPORT_VERSION_1;
            dp->Size = sizeof(*dp);
            dp->AdapterObject = NULL;
            dp->MappedRegisterBase = NULL;
            dp->MiniportPrivateDumpData = &ext->DumpData;
            dp->CommonBufferSize = UFS_DUMP_UNCACHED_POOL_BYTES;
            dp->MaximumTransferLength = UFS_DUMP_MAX_XFER_BYTES;
            dp->NumberOfPhysicalBreaks = UFS_DUMP_MAX_PRDT_BREAKS;
            dp->AlignmentMask = 3u;
            dp->NumberOfBuses = 1u;
            dp->MaximumNumberOfTargets = 1u;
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
    if (func == SRB_FUNCTION_PNP || func == SRB_FUNCTION_POWER) {
        if (func == SRB_FUNCTION_PNP && ext->DumpMode == 0u && UkeUfsIsAdapterRemoval(Srb)) {
            (VOID)StorPortSynchronizeAccess(ext, UkeUfsStopAdapterSynced, NULL);
        }
        SrbSetSrbStatus(req, SRB_STATUS_SUCCESS);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    /* Recovery and diagnostics must remain reachable after a failed init. */
    if (func == SRB_FUNCTION_RESET_BUS || func == SRB_FUNCTION_RESET_DEVICE) {
        BOOLEAN ok = UkeUfsResetBusCommon(ext, UkeUfsRequestedReset, NULL);
        SrbSetSrbStatus(req, ok ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func == SRB_FUNCTION_IO_CONTROL && ext->DumpMode == 0u) {
        UCHAR status = UkeUfsIoControl(ext, Srb);
        SrbSetSrbStatus(req, status);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    /* ResetDetected does not complete outstanding SRBs. If IssueDpc failed
     * and the port sends more I/O first, take over from the masked ISR.
     * Diagnostics above always remain read-only. */
    if (ext->RecoverOnStartIo && (func == SRB_FUNCTION_EXECUTE_SCSI ||
        func == SRB_FUNCTION_FLUSH || func == SRB_FUNCTION_SHUTDOWN)) {
        (VOID)UkeUfsResetBusCommon(ext, UkeUfsRequestedReset, NULL);
    }
    lun = SrbGetLun(req);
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
    if (func == SRB_FUNCTION_ABORT_COMMAND || func == SRB_FUNCTION_RESET_LOGICAL_UNIT) {
        BOOLEAN abortTask = func == SRB_FUNCTION_ABORT_COMMAND;
        UCHAR status = abortTask ? SRB_STATUS_ABORT_FAILED : SRB_STATUS_SUCCESS;
        if (ext->DumpMode == 0u) {
            UKE_UFS_TIMEOUT_CTX ctx;
            ctx.Lun = lun;
            ctx.TmFunc = abortTask ? UFS_TM_FUNC_ABORT_TASK : UFS_TM_FUNC_LOGICAL_UNIT_RESET;
            ctx.TargetSrb = abortTask ? SrbGetNextSrb(req) : NULL;
            if (StorPortSynchronizeAccess(ext, UkeUfsInspectTimeoutSynced, &ctx)) {
                if (ctx.Escalate || !UkeUfsWaitTaskMgmt(ext) ||
                    !StorPortSynchronizeAccess(ext, abortTask ? UkeUfsClearSlotSynced :
                                                              UkeUfsClearLunSlotsSynced, &ctx)) {
                    BOOLEAN ready = UkeUfsResetBusCommon(ext, UkeUfsRequestedReset, &ctx);
                    status = ready ? SRB_STATUS_SUCCESS : (abortTask ? SRB_STATUS_ABORT_FAILED : SRB_STATUS_ERROR);
                } else if (!abortTask) {
                    UkeUfsCompleteResetSrbs(ext, &ctx.Captured);
                } else if (ctx.Captured.Count != 0u) {
                    UkeUfsCompleteDetached(ext, ctx.Captured.Srbs[0], SRB_STATUS_ABORTED);
                    status = SRB_STATUS_SUCCESS;
                }
            }
        }
        SrbSetSrbStatus(req, status);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }
    if (func != SRB_FUNCTION_EXECUTE_SCSI) {
        SrbSetSrbStatus(req, SRB_STATUS_INVALID_REQUEST);
        StorPortNotification(RequestComplete, ext, req);
        return TRUE;
    }

    if (!ext->AdapterReady || SrbGetPathId(req) != 0u || SrbGetTargetId(req) != 0u || lun >= 8u) {
        UkeUfsCompleteDetached(ext, req, SRB_STATUS_NO_DEVICE);
        return TRUE;
    }

    cdb = (const UCHAR*)SrbGetCdb(req);
    cdbLen = SrbGetCdbLength(req);
    if (cdb == NULL || cdbLen == 0u || cdbLen > 16u) {
        UkeUfsCompleteDetached(ext, req, SRB_STATUS_INVALID_REQUEST);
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
        UkeUfsCompleteDetached(ext, req, SRB_STATUS_INVALID_REQUEST);
        return TRUE;
    }

    if (cdb[0] == 0x35u || cdb[0] == 0x91u) {
        if (cdbLen != (cdb[0] == 0x35u ? 10u : 16u) || xferLen != 0u) {
            UkeUfsCompleteDetached(ext, req, SRB_STATUS_INVALID_REQUEST);
            return TRUE;
        }
        if (!UkeUfsCanWriteLun(ext, lun)) {
            SrbSetScsiStatus(req, SCSISTAT_GOOD);
            UkeUfsCompleteDetached(ext, req, SRB_STATUS_SUCCESS);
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
        UkeUfsCompleteDetached(ext, req, SRB_STATUS_BUSY);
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
            PSTOR_SCATTER_GATHER_LIST sgl =
                (srbExt != NULL && srbExt->Prebuilt && srbExt->Sgl != NULL) ?
                    srbExt->Sgl : StorPortGetScatterGatherList(ext, (PSCSI_REQUEST_BLOCK)req);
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
            UkeUfsClearSrbExt(srbExt);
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
    UkeUfsClearSrbExt(srbExt);
    UkeUfsCompleteWithSense(ext, req, SRB_STATUS_ERROR, SCSISTAT_CHECK_CONDITION,
                            SCSI_SENSE_DATA_PROTECT, 0x27u, 0x00u);
    return TRUE;
}

static BOOLEAN UkeUfsHandleRuntimeError(
    _In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Status, _In_ ULONG Hcs, _In_ ULONG Dbr,
    _In_ const UKE_UFS_UIC_ERRORS* Uic
) {
    ULONG count = 0u;
    UKE_UFS_ERROR_CLASS classification;
    UKE_UFS_RUNTIME_DIAG* diag = &Ext->Diag;
    if ((Status & UFS_IS_UE) != 0u) {
        LARGE_INTEGER now;
        StorPortQuerySystemTime(&now);
        count = UkeUfsRecordUicEvent(&Ext->UicWindow, (uint64_t)now.QuadPart);
    }
    classification = UkeUfsClassifyRuntimeErrors(Status, Hcs, Uic, count);
    if (classification == UkeUfsRecoverable) {
        ++diag->UicRecoverableCount;
        return FALSE;
    }
    if (classification != UkeUfsFatal) {
        return FALSE;
    }

    ++diag->FatalErrCount;
    if ((Status & UFS_IS_UE) != 0u) {
        ++diag->UicFatalCount;
    }
    if ((Status & UFS_IS_UTPES) != 0u) {
        ++diag->UtpesCount;
    }
    diag->LastFatalIs = Status;
    diag->LastUecpa = Uic->Uecpa;
    diag->LastUecdl = Uic->Uecdl;
    diag->LastUecn = Uic->Uecn;
    diag->LastUect = Uic->Uect;
    diag->LastUecdme = Uic->Uecdme;
    diag->LastFatalHcs = Hcs;
    diag->LastFatalDbr = Dbr;
    UkeUfsMaskInterrupts(Ext);
    Ext->FaultAhitActive = Ext->AhitActive;
    Ext->RecoveryPending = TRUE;
    if (!Ext->RecoveryDpcReady || !StorPortIssueDpc(Ext, &Ext->RecoveryDpc, NULL, NULL)) {
        Ext->RecoverOnStartIo = TRUE;
        StorPortNotification(ResetDetected, Ext, 0);
    }
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN UkeUfsInterrupt(PVOID DeviceExtension) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)DeviceExtension;
    BOOLEAN handled = FALSE;
    ULONG pass;

    if (ext->DumpMode != 0u || !ext->AdapterReady || ext->InReset ||
        ext->ControllerStopped || ext->RecoveryPending) {
        return FALSE;
    }
    for (pass = 0u; pass < 8u; ++pass) {
        ULONG isVal = UkeUfsRegRead(ext, UFS_REG_IS);
        ULONG runtimeIs = isVal & UFS_IE_RUNTIME_MASK;
        UKE_UFS_UIC_ERRORS uic = {0};
        ULONG dbr;
        ULONG completed;
        ULONG slot;

        if (runtimeIs == 0u) {
            break;
        }
        if (!handled) {
            ++ext->Diag.IrqCount;
            handled = TRUE;
        }
        /* W1C then full ARM64 barrier BEFORE UTRLDBR. A racing completion
         * either appears in this sample or reasserts the level-triggered IRQ. */
        UkeUfsRegWrite(ext, UFS_REG_IS, runtimeIs);
        if (ext->UtriacrActive) {
            UkeUfsRegWrite(ext, UFS_REG_UTRIACR, UFS_UTRIACR_IAEN | UFS_UTRIACR_CTR);
        }
        UkeUfsMemBarrier();
        dbr = UkeUfsRegRead(ext, UFS_REG_UTRLDBR);
        if ((runtimeIs & UFS_IS_UE) != 0u) {
            UkeUfsReadUicErrors(ext, &uic);
        }
        if ((runtimeIs & ~UFS_IS_UTRCS) != 0u &&
            UkeUfsHandleRuntimeError(ext, isVal, UkeUfsRegRead(ext, UFS_REG_HCS), dbr, &uic)) {
            /* A fatal event can invalidate the whole list, even if DBR is
             * already zero. Let recovery complete those SRBs exactly once. */
            break;
        }
        completed = ext->ActiveSlotMask & ~dbr;
        if (completed != 0u) {
            UkeUfsDmaReadBarrier();
            for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
                if ((completed & (1u << slot)) != 0u) {
                    UkeUfsCompleteSlot(ext, slot);
                }
            }
        }
    }
    return handled;
}

_Use_decl_annotations_
BOOLEAN UkeUfsResetBus(PVOID DeviceExtension, ULONG PathId) {
    UNREFERENCED_PARAMETER(PathId);
    return UkeUfsResetBusCommon((PUKE_UFS_EXTENSION)DeviceExtension, UkeUfsRequestedReset, NULL);
}

/* ScsiStopAdapter already owns InterruptLock. PnP StartIo enters via
 * StorPortSynchronizeAccess, so neither path can race the ISR or a DPC claim. */
static BOOLEAN UkeUfsStopAdapterSynced(_In_ PVOID HwDeviceExtension, _In_opt_ PVOID Context) {
    PUKE_UFS_EXTENSION ext = (PUKE_UFS_EXTENSION)HwDeviceExtension;
    UKE_UFS_CAPTURED_SRBS captured;
    BOOLEAN wasReady = ext->AdapterReady && !ext->RecoveryPending;
    UNREFERENCED_PARAMETER(Context);

    if (ext->DumpMode == DUMP_MODE_MARK_MEMORY || ext->AdapterStopped) {
        return TRUE;
    }
    /* Recovery owns MMIO between its synchronized begin and publish.
     * A concurrent power callback cannot wait on StartIoLock at DIRQL. */
    if (ext->InReset) {
        return FALSE;
    }
    ext->AdapterStopped = TRUE;
    ext->AdapterReady = FALSE;
    UkeUfsConsumeFault(ext);
    if (ext->MmioBase != NULL && !ext->ControllerStopped) {
        BOOLEAN drained;
        ULONG slot;
        UkeUfsMaskInterrupts(ext);
        drained = wasReady && UkeUfsWaitDoorbell(ext, UINT32_MAX, 20000u) &&
                  UkeUfsRegRead(ext, UFS_REG_UTMRLDBR) == 0u &&
                  (UkeUfsRegRead(ext, UFS_REG_IS) & (UFS_IS_FATAL_ERRORS | UFS_IS_UTPES)) == 0u;
        if (drained) {
            for (slot = 0u; slot < ext->MaxScsiSlots; ++slot) {
                if (ext->SlotSrbs[slot] != NULL) {
                    UkeUfsCompleteSlot(ext, slot);
                }
            }
        }
        if (UkeUfsDisableAhit(ext) && drained && UkeUfsCanWriteLun(ext, UFS_UKE_WINDOWS_LUN)) {
            (VOID)UkeUfsSyncCacheLun(ext, UFS_UKE_WINDOWS_LUN);
        }
        (VOID)UkeUfsStopController(ext);
    }
    UkeUfsCaptureResetSlots(ext->SlotSrbs, &ext->ActiveSlotMask, &ext->InternalSlotBusy, &captured);
    ext->Diag.CompleteCount += captured.Count;
    UkeUfsCompleteResetSrbs(ext, &captured);
    return TRUE;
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
        return UkeUfsStopAdapterSynced(ext, NULL) ? ScsiAdapterControlSuccess :
                                                    ScsiAdapterControlUnsuccessful;

    case ScsiRestartAdapter:
        if (ext->DumpMode == DUMP_MODE_MARK_MEMORY || (ext->AdapterReady && !ext->RecoveryPending)) {
            return ScsiAdapterControlSuccess;
        }
        if (ext->MmioBase == NULL || ext->InReset) {
            return ScsiAdapterControlUnsuccessful;
        }
        /* Storport holds InterruptLock here. Never re-acquire it or use the registry. */
        if (ext->RecoveryPending || ext->ActiveSlotMask != 0u) {
            (VOID)UkeUfsStopAdapterSynced(ext, NULL);
        }
        ext->AdapterStopped = FALSE;
        UkeUfsPublishController(ext, UkeUfsInitController(ext, FALSE));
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
