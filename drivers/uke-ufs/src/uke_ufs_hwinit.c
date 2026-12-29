// SPDX-License-Identifier: MIT
#include "uke_ufs.h"

/* Limit aggregate polling on a failed reset, including nested UIC/NOP retries.
 * Dump and cold-start timeouts remain independent of the recovery budget. */
static BOOLEAN UkeUfsStall(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Us) {
    if (Ext->InReset) {
        if (Ext->ResetStallUsRemaining < Us) {
            Ext->ResetStallUsRemaining = 0u;
            return FALSE;
        }
        /* Sample once per millisecond of stalls at DISPATCH_LEVEL. Reserve
         * the final quarter of either watchdog for shutdown and completions. */
        if (Ext->ResetStallUsRemaining % 1000u < Us) {
            STOR_DPC_WATCHDOG_INFORMATION info;
            if (StorPortQueryDpcWatchdogInformation(Ext, &info) == STOR_STATUS_SUCCESS &&
                ((info.DpcTimeLimit && info.DpcTimeCount <= info.DpcTimeLimit / 4u) ||
                 (info.DpcWatchdogLimit && info.DpcWatchdogCount <= info.DpcWatchdogLimit / 4u))) {
                Ext->WatchdogLow = TRUE;
                Ext->ResetStallUsRemaining = 0u;
                return FALSE;
            }
        }
        Ext->ResetStallUsRemaining -= Us;
    }
    StorPortStallExecution(Us);
    return TRUE;
}

static VOID UkeUfsDelayMs(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Milliseconds) {
    ULONG step;
    for (step = 0u; step < Milliseconds * 20u; ++step) {
        if (!UkeUfsStall(Ext, 50u)) {
            break;
        }
    }
}

static BOOLEAN UkeUfsPollReg(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Offset,
    _In_ ULONG Mask,
    _In_ ULONG Expected,
    _In_ ULONG TimeoutMs,
    _Out_opt_ PULONG OutLast,
    _In_ BOOLEAN AtPassive
) {
    ULONG elapsedUs = 0u;
    ULONG timeoutUs = (TimeoutMs > (UINT32_MAX / 1000u)) ? UINT32_MAX : (TimeoutMs * 1000u);
    ULONG val = 0u;
    UNREFERENCED_PARAMETER(AtPassive);
    for (;;) {
        val = UkeUfsRegRead(Ext, Offset);
        if ((val & Mask) == Expected) {
            if (OutLast != NULL) {
                *OutLast = val;
            }
            return TRUE;
        }
        if (elapsedUs >= timeoutUs || !UkeUfsStall(Ext, 50u)) {
            if (OutLast != NULL) {
                *OutLast = val;
            }
            return FALSE;
        }
        elapsedUs += 50u;
    }
}

static ULONG UkeUfsReadDwordParam(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ PUCHAR Name,
    _In_ ULONG DefaultValue
) {
    ULONG len = sizeof(ULONG);
    ULONG* buf = (ULONG*)StorPortAllocateRegistryBuffer(Ext, &len);
    ULONG val = DefaultValue;
    if (buf != NULL && len >= sizeof(ULONG)) {
        ULONG readLen = sizeof(ULONG);
        if (StorPortRegistryRead(Ext, Name, 1, REG_DWORD, (PUCHAR)buf, &readLen) &&
            readLen == sizeof(ULONG)) {
            val = *buf;
        } else {
            readLen = sizeof(ULONG);
            if (StorPortRegistryRead(Ext, Name, 0, REG_DWORD, (PUCHAR)buf, &readLen) &&
                readLen == sizeof(ULONG)) {
                val = *buf;
            }
        }
    }
    if (buf != NULL) {
        StorPortFreeRegistryBuffer(Ext, (PUCHAR)buf);
    }
    return val;
}

VOID UkeUfsInitDefaultConfig(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN IsDumpMode) {
    UNREFERENCED_PARAMETER(IsDumpMode);
    Ext->Config.HighSpeedGearMode = 3u;
    Ext->Config.HSSeries = 2u;
    Ext->Config.NumLanes = 2u;
    /*
     * F1: Always default fail-safe ReadOnlyMode=1 (including dump mode if
     * MiniportDumpData is missing/corrupt). Validated MiniportDumpData from the
     * normal driver transfers the active write policy & LBA window into dump mode.
     */
    Ext->Config.ReadOnlyMode = 1u;
    Ext->Config.SkipHsInit = 0u;
    Ext->Config.TimeoutMs = 250u;
    Ext->Config.WriteAllowLun = 0u;
    Ext->Config.WriteAllowStartLba = 0u;
    Ext->Config.WriteAllowEndLba = 0u;
    Ext->Config.AutoHibern8IdleMs = UFS_AHIT_DEFAULT_MS;
    Ext->Config.InterruptAggrCount = UFS_UTRIACR_DEFAULT_COUNT;
    Ext->Config.InterruptAggrTimeout = UFS_UTRIACR_DEFAULT_TIMEOUT;
    Ext->Config.WriteBoosterEnable = 0u;
}

VOID UkeUfsSanitizeConfig(_In_ PUKE_UFS_EXTENSION Ext) {
    if (Ext->Config.HighSpeedGearMode < 1u || Ext->Config.HighSpeedGearMode > 5u) {
        Ext->Config.HighSpeedGearMode = 3u;
    }
    if (Ext->Config.HSSeries != 1u && Ext->Config.HSSeries != 2u) {
        Ext->Config.HSSeries = 2u;
    }
    if (Ext->Config.NumLanes != 1u && Ext->Config.NumLanes != 2u) {
        Ext->Config.NumLanes = 2u;
    }
    if (Ext->Config.TimeoutMs < 50u || Ext->Config.TimeoutMs > 5000u) {
        Ext->Config.TimeoutMs = 250u;
    }
    if (!UkeUfsWriteWindowValid(Ext->Config.ReadOnlyMode, Ext->Config.WriteAllowLun,
                                Ext->Config.WriteAllowStartLba, Ext->Config.WriteAllowEndLba)) {
        Ext->Config.ReadOnlyMode = 1u;
    }
    if (Ext->Config.AutoHibern8IdleMs > UFS_AHIT_MAX_MS) {
        Ext->Config.AutoHibern8IdleMs = 0u;
    }
    if (Ext->Config.InterruptAggrCount > UFS_UTRIACR_IACTH_MAX) {
        Ext->Config.InterruptAggrCount = UFS_UTRIACR_IACTH_MAX;
    }
    if (Ext->Config.InterruptAggrTimeout > UFS_UTRIACR_IATOVAL_MAX) {
        Ext->Config.InterruptAggrTimeout = UFS_UTRIACR_IATOVAL_MAX;
    }
    Ext->Config.WriteBoosterEnable = (Ext->Config.WriteBoosterEnable != 0u) ? 1u : 0u;
}

BOOLEAN UkeUfsCanWriteLun(_In_ PUKE_UFS_EXTENSION Ext, _In_ UCHAR Lun) {
    return Ext->WriteGeometryValid && Lun == Ext->Config.WriteAllowLun &&
           UkeUfsWriteWindowValid(Ext->Config.ReadOnlyMode, Ext->Config.WriteAllowLun,
                                  Ext->Config.WriteAllowStartLba, Ext->Config.WriteAllowEndLba);
}

VOID UkeUfsReadConfig(_In_ PUKE_UFS_EXTENSION Ext) {
    /* Microsoft boot-drive restriction: NEVER access the registry in dump/hiber mode. */
    if (Ext->DumpMode != 0u) {
        UkeUfsInitDefaultConfig(Ext, TRUE);
        return;
    }

    Ext->Config.HighSpeedGearMode = UkeUfsReadDwordParam(Ext, (PUCHAR)"HighSpeedGearMode", 3u);
    Ext->Config.HSSeries = UkeUfsReadDwordParam(Ext, (PUCHAR)"HSSeries", 2u);
    Ext->Config.NumLanes = UkeUfsReadDwordParam(Ext, (PUCHAR)"NumLanes", 2u);
    /* Fail-safe default during bring-up: require explicit ReadOnlyMode=0 to permit writes. */
    Ext->Config.ReadOnlyMode = UkeUfsReadDwordParam(Ext, (PUCHAR)"ReadOnlyMode", 1u);
    Ext->Config.SkipHsInit = UkeUfsReadDwordParam(Ext, (PUCHAR)"SkipHsInit", 0u);
    Ext->Config.TimeoutMs = UkeUfsReadDwordParam(Ext, (PUCHAR)"TimeoutMs", 250u);
    Ext->Config.WriteAllowLun = UkeUfsReadDwordParam(Ext, (PUCHAR)"WriteAllowLun", 0u);
    Ext->Config.WriteAllowStartLba = UkeUfsReadDwordParam(Ext, (PUCHAR)"WriteAllowStartLba", 0u);
    Ext->Config.WriteAllowEndLba = UkeUfsReadDwordParam(Ext, (PUCHAR)"WriteAllowEndLba", 0u);

    Ext->Config.AutoHibern8IdleMs = UkeUfsReadDwordParam(Ext, (PUCHAR)"AutoHibern8IdleMs", UFS_AHIT_DEFAULT_MS);
    Ext->Config.InterruptAggrCount = UkeUfsReadDwordParam(Ext, (PUCHAR)"InterruptAggrCount", UFS_UTRIACR_DEFAULT_COUNT);
    Ext->Config.InterruptAggrTimeout = UkeUfsReadDwordParam(Ext, (PUCHAR)"InterruptAggrTimeout", UFS_UTRIACR_DEFAULT_TIMEOUT);
    Ext->Config.WriteBoosterEnable = UkeUfsReadDwordParam(Ext, (PUCHAR)"WriteBoosterEnable", 0u);

    UkeUfsSanitizeConfig(Ext);
}

VOID UkeUfsSaveTelemetry(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN AtPassive) {
    ULONG len = sizeof(UKE_UFS_TELEMETRY);
    PUCHAR buf;
    /* Microsoft boot-drive restriction: NEVER access the registry in dump/hiber mode or above PASSIVE_LEVEL. */
    if (Ext->DumpMode != 0u || !AtPassive) {
        return;
    }
    buf = StorPortAllocateRegistryBuffer(Ext, &len);
    if (buf != NULL) {
        if (len >= sizeof(UKE_UFS_TELEMETRY)) {
            StorPortCopyMemory(buf, &Ext->Telemetry, sizeof(UKE_UFS_TELEMETRY));
            (VOID)StorPortRegistryWrite(
                Ext,
                (PUCHAR)"UkeUfsTelemetry",
                0,
                REG_BINARY,
                buf,
                sizeof(UKE_UFS_TELEMETRY)
            );
            (VOID)StorPortRegistryWrite(
                Ext,
                (PUCHAR)"UkeUfsTelemetry",
                1,
                REG_BINARY,
                buf,
                sizeof(UKE_UFS_TELEMETRY)
            );
        }
        StorPortFreeRegistryBuffer(Ext, buf);
    }
}

BOOLEAN UkeUfsSendUic(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Cmd,
    _In_ ULONG Arg1,
    _In_ ULONG Arg2,
    _In_ ULONG Arg3,
    _Out_opt_ PULONG OutResult,
    _Out_opt_ PULONG OutValue,
    _In_ BOOLEAN AtPassive
) {
    ULONG res = 0xFFFFFFFFu;
    if ((Ext->InReset && Ext->ResetStallUsRemaining == 0u) || !UkeUfsDisableAhit(Ext) ||
        !UkeUfsPollReg(Ext, UFS_REG_HCS, UFS_HCS_UCRDY, UFS_HCS_UCRDY, Ext->Config.TimeoutMs, NULL, AtPassive)) {
        if (OutResult != NULL) {
            *OutResult = res;
        }
        return FALSE;
    }
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UCCS);
    UkeUfsRegWrite(Ext, UFS_REG_UICCMDARG1, Arg1);
    UkeUfsRegWrite(Ext, UFS_REG_UICCMDARG2, Arg2);
    UkeUfsRegWrite(Ext, UFS_REG_UICCMDARG3, Arg3);
    UkeUfsRegWrite(Ext, UFS_REG_UICCMD, Cmd);
    if (!UkeUfsPollReg(Ext, UFS_REG_IS, UFS_IS_UCCS, UFS_IS_UCCS, Ext->Config.TimeoutMs, NULL, AtPassive)) {
        if (OutResult != NULL) {
            *OutResult = res;
        }
        return FALSE;
    }
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UCCS);
    res = UkeUfsRegRead(Ext, UFS_REG_UICCMDARG2) & 0xFFu;
    if (OutResult != NULL) {
        *OutResult = res;
    }
    if (OutValue != NULL) {
        *OutValue = UkeUfsRegRead(Ext, UFS_REG_UICCMDARG3);
    }
    return (res == 0u);
}

BOOLEAN UkeUfsDmeGet(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Attr, _In_ ULONG Sel, _Out_ PULONG Val, _In_ BOOLEAN AtPassive) {
    ULONG arg1 = (Attr > 0xFFFFu) ? Attr : ((Attr << 16) | (Sel & 0xFFFFu));
    return UkeUfsSendUic(Ext, UFS_UIC_DME_GET, arg1, 0u, 0u, NULL, Val, AtPassive);
}

BOOLEAN UkeUfsDmeSet(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Attr, _In_ ULONG Sel, _In_ ULONG Val, _In_ BOOLEAN AtPassive) {
    ULONG arg1 = (Attr > 0xFFFFu) ? Attr : ((Attr << 16) | (Sel & 0xFFFFu));
    return UkeUfsSendUic(Ext, UFS_UIC_DME_SET, arg1, 0u, Val, NULL, NULL, AtPassive);
}

BOOLEAN UkeUfsDmePeerGet(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Attr, _In_ ULONG Sel, _Out_ PULONG Val, _In_ BOOLEAN AtPassive) {
    ULONG arg1 = (Attr > 0xFFFFu) ? Attr : ((Attr << 16) | (Sel & 0xFFFFu));
    return UkeUfsSendUic(Ext, UFS_UIC_DME_PEER_GET, arg1, 0u, 0u, NULL, Val, AtPassive);
}

VOID UkeUfsRecordAhitFault(_In_ PUKE_UFS_EXTENSION Ext) {
    BOOLEAN armed = Ext->AhitActive ||
                    ((UkeUfsRegRead(Ext, UFS_REG_CAP) & UFS_CAP_AH8) != 0u &&
                     UkeUfsRegRead(Ext, UFS_REG_AHIT) != 0u);
    UkeUfsLatchAhitFallback(armed, &Ext->AhitFallbackDisabled, &Ext->Diag.AhitErrorCount);
}

BOOLEAN UkeUfsDisableAhit(_In_ PUKE_UFS_EXTENSION Ext) {
    if ((UkeUfsRegRead(Ext, UFS_REG_CAP) & UFS_CAP_AH8) != 0u &&
        (Ext->AhitActive || UkeUfsRegRead(Ext, UFS_REG_AHIT) != 0u)) {
        UkeUfsRegWrite(Ext, UFS_REG_AHIT, 0u);
        Ext->AhitActive = UkeUfsRegRead(Ext, UFS_REG_AHIT) != 0u;
        return !Ext->AhitActive;
    }
    Ext->AhitActive = FALSE;
    return TRUE;
}

VOID UkeUfsReadUicErrors(_In_ PUKE_UFS_EXTENSION Ext, _Out_ UKE_UFS_UIC_ERRORS* Errors) {
    Errors->Uecpa = UkeUfsRegRead(Ext, UFS_REG_UECPA);
    Errors->Uecdl = UkeUfsRegRead(Ext, UFS_REG_UECDL);
    Errors->Uecn = UkeUfsRegRead(Ext, UFS_REG_UECN);
    Errors->Uect = UkeUfsRegRead(Ext, UFS_REG_UECT);
    Errors->Uecdme = UkeUfsRegRead(Ext, UFS_REG_UECDME);
}

BOOLEAN UkeUfsWaitDoorbell(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG Mask, _In_ ULONG TimeoutUs) {
    ULONG elapsed = 0u;
    while ((UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & Mask) != 0u) {
        if (elapsed >= TimeoutUs) {
            return FALSE;
        }
        StorPortStallExecution(25u);
        elapsed += 25u;
    }
    UkeUfsMemBarrier();
    return TRUE;
}

BOOLEAN UkeUfsStopController(_In_ PUKE_UFS_EXTENSION Ext) {
    UkeUfsRegWrite(Ext, UFS_REG_IE, 0u);
    UkeUfsRegWrite(Ext, UFS_REG_UTRIACR, 0u);
    Ext->UtriacrActive = FALSE;
    /* Even a wedged AHIT must not prevent shutting down bus mastering. */
    (VOID)UkeUfsDisableAhit(Ext);
    if (Ext->InReset && !Ext->ControllerStopped) {
        /* Cancel DMA before requesting HCE shutdown, including on hardware
         * that fails to acknowledge HCE. Both list clear registers are W0C. */
        UkeUfsRegWrite(Ext, UFS_REG_UTRLCLR, 0u);
        UkeUfsRegWrite(Ext, UFS_REG_UTMRLCLR, 0u);
        UkeUfsMemBarrier();
    }
    UkeUfsRegWrite(Ext, UFS_REG_UTRLRSR, 0u);
    UkeUfsRegWrite(Ext, UFS_REG_UTMRLRSR, 0u);
    UkeUfsRegWrite(Ext, UFS_REG_HCE, 0u);
    Ext->ControllerStopped =
        UkeUfsPollReg(Ext, UFS_REG_HCE, UFS_HCE_ENABLE, 0u, 100u, NULL, FALSE);
    if (Ext->ControllerStopped) {
        Ext->AhitActive = FALSE;
        Ext->UtriacrActive = FALSE;
    }
    return Ext->ControllerStopped;
}

static BOOLEAN UkeUfsDrainDoorbell(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG DbrReg,
    _In_ ULONG Mask,
    _In_ ULONG TimeoutUs
) {
    ULONG elapsedUs = 0u;
    while ((UkeUfsRegRead(Ext, DbrReg) & Mask) != 0u) {
        if (elapsedUs >= TimeoutUs || !UkeUfsStall(Ext, 50u)) {
            return FALSE;
        }
        elapsedUs += 50u;
    }
    UkeUfsMemBarrier();
    return TRUE;
}

static BOOLEAN UkeUfsSubmitInternalRuntime(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Slot,
    _In_ ULONG TimeoutUs
);

static BOOLEAN UkeUfsSubmitSlotAndPoll(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Slot,
    _In_ ULONG TimeoutMs,
    _In_ BOOLEAN AtPassive
) {
    ULONG bit = 1u << Slot;
    if ((UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & bit) != 0u) {
        return FALSE;
    }
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UTRCS);
    UkeUfsMemBarrier();
    UkeUfsRegWrite(Ext, UFS_REG_UTRLDBR, bit);
    if (!UkeUfsPollReg(Ext, UFS_REG_UTRLDBR, bit, 0u, TimeoutMs, NULL, AtPassive)) {
        /* F3: UFSHCI UTRLCLR is write-0-to-clear; write ~bit to clear only this slot */
        UkeUfsRegWrite(Ext, UFS_REG_UTRLCLR, ~bit);
        (VOID)UkeUfsDrainDoorbell(Ext, UFS_REG_UTRLDBR, bit, 5000u);
        return FALSE;
    }
    /* F2: ARM64 barrier after UTRLDBR clears before reading DMA-written OCS & RespBytes */
    UkeUfsMemBarrier();
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UTRCS);
    return ((Ext->Utrl[Slot].Dw2 & 0xFFu) == UFS_TRD_OCS_SUCCESS);
}

static BOOLEAN UkeUfsWaitNopAndDeviceInit(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN AtPassive) {
    ULONG intSlot = Ext->InternalSlot;
    UKE_UFS_UCD_SLOT* slot = &Ext->Ucds[intSlot];
    uint64_t slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;
    UKE_UFSHCI_UTRD* utrd = &Ext->Utrl[intSlot];
    ULONG tries;
    BOOLEAN nopOk = FALSE;
    BOOLEAN initOk = FALSE;

    for (tries = 0; tries < 30u; ++tries) {
        if ((Ext->InReset && Ext->ResetStallUsRemaining == 0u) ||
            (UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & (1u << intSlot)) != 0u) {
            break;
        }
        UkeUfsEncodeNopOut(slot, (uint8_t)(0xE0u + (tries & 0x0Fu)));
        UkeUfsEncodeUtrd(
            utrd,
            slotPhys,
            UFS_TRD_DD_NONE,
            UFS_UCD_RESP_OFFSET_BYTES,
            UFS_UCD_RESP_MAX_BYTES,
            UFS_UCD_PRDT_OFFSET_BYTES,
            0u
        );
        if (UkeUfsSubmitSlotAndPoll(Ext, intSlot, 100u, AtPassive)) {
            const UKE_UFSHCI_UPIU_HEADER* rh = (const UKE_UFSHCI_UPIU_HEADER*)slot->RespBytes;
            if ((rh->TransType & 0x3Fu) == UFS_UPIU_TX_NOP_IN && rh->Response == 0u) {
                nopOk = TRUE;
                break;
            }
        }
        UkeUfsDelayMs(Ext, 5u);
    }
    Ext->Telemetry.NopResult = nopOk ? 1u : 2u;
    if (!nopOk) {
        return FALSE;
    }

    UkeUfsEncodeQueryFlag(slot, 0xF0u, 1u, UFS_QUERY_OP_SET_FLAG, UFS_QUERY_FLAG_DEVICE_INIT);
    UkeUfsEncodeUtrd(
        utrd,
        slotPhys,
        UFS_TRD_DD_NONE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        0u
    );
    if (!UkeUfsSubmitSlotAndPoll(Ext, intSlot, 200u, AtPassive)) {
        Ext->Telemetry.DeviceInitResult = 3u;
        return FALSE;
    }

    for (tries = 0; tries < 100u; ++tries) {
        const UKE_UFSHCI_QUERY_UPIU* qr;
        UkeUfsEncodeQueryFlag(slot, 0xF1u, 0u, UFS_QUERY_OP_READ_FLAG, UFS_QUERY_FLAG_DEVICE_INIT);
        UkeUfsEncodeUtrd(
            utrd,
            slotPhys,
            UFS_TRD_DD_NONE,
            UFS_UCD_RESP_OFFSET_BYTES,
            UFS_UCD_RESP_MAX_BYTES,
            UFS_UCD_PRDT_OFFSET_BYTES,
            0u
        );
        if (!UkeUfsSubmitSlotAndPoll(Ext, intSlot, 100u, AtPassive)) {
            Ext->Telemetry.DeviceInitResult = 4u;
            return FALSE;
        }
        qr = (const UKE_UFSHCI_QUERY_UPIU*)slot->RespBytes;
        if ((qr->Hdr.TransType & 0x3Fu) == UFS_UPIU_TX_QUERY_RESP &&
            qr->Hdr.Response == 0u &&
            (*((const uint8_t*)&qr->ValueBe + 3) & 0x1u) == 0u) {
            initOk = TRUE;
            break;
        }
        UkeUfsDelayMs(Ext, 5u);
    }
    Ext->Telemetry.DeviceInitResult = initOk ? 1u : 5u;
    return initOk;
}

BOOLEAN UkeUfsSyncCacheLun(_In_ PUKE_UFS_EXTENSION Ext, _In_ UCHAR Lun) {
    ULONG intSlot;
    UKE_UFS_UCD_SLOT* slot;
    uint64_t slotPhys;
    UKE_UFSHCI_UTRD* utrd;
    uint8_t cdb[10];
    BOOLEAN submitted;

    if (Ext->ControllerStopped || Ext->RecoveryPending || Ext->MmioBase == NULL ||
        Ext->Ucds == NULL || Ext->Utrl == NULL || Lun >= 8u) {
        return FALSE;
    }
    intSlot = Ext->InternalSlot;
    if (Ext->InternalSlotBusy || (Ext->DumpMode != 0u && (Ext->ActiveSlotMask & (1u << intSlot)) != 0u)) {
        return FALSE;
    }
    slot = &Ext->Ucds[intSlot];
    slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;
    utrd = &Ext->Utrl[intSlot];
    UkeUfsMemZero(cdb, sizeof(cdb));
    cdb[0] = 0x35u; /* SYNCHRONIZE CACHE(10) */
    UkeUfsEncodeCommand(slot, (uint8_t)(0xD0u | (Lun & 0x07u)), Lun, UFS_TRD_DD_NONE, 0u, cdb, sizeof(cdb));
    UkeUfsEncodeUtrd(
        utrd,
        slotPhys,
        UFS_TRD_DD_NONE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        0u
    );
    if (UkeUfsRegRead(Ext, UFS_REG_IE) != 0u) {
        /* Interrupts are active at runtime: use the polled runtime path that
         * clears Dw0[24] and never wipes UFS_IS_UTRCS for concurrent SCSI slots. */
        submitted = UkeUfsSubmitInternalRuntime(Ext, intSlot, 250000u);
    } else {
        submitted = UkeUfsSubmitSlotAndPoll(
            Ext,
            intSlot,
            Ext->DumpMode != 0u ? UFS_DUMP_FLUSH_TIMEOUT_MS : 250u,
            FALSE
        );
    }
    if (!submitted) {
        return FALSE;
    }
    {
        UKE_UFS_DECODED_RESULT res;
        UkeUfsDecodeResponse(utrd, slot, &res);
        return res.UpiuTransType == UFS_UPIU_TX_RESPONSE &&
               res.UpiuResponse == 0u && res.ScsiStatus == SCSISTAT_GOOD &&
               res.ResidualCount == 0u;
    }
}

BOOLEAN UkeUfsSendTaskMgmt(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ UCHAR Lun,
    _In_ UCHAR TmFunc,
    _In_ UCHAR TargetTaskTag
) {
    UCHAR tag;

    if (!Ext->AdapterReady || Ext->InReset || Ext->ControllerStopped || Ext->RecoveryPending ||
        Ext->MmioBase == NULL || Ext->Utmrl == NULL || Lun >= 8u) {
        return FALSE;
    }
    UkeUfsRecordAhitFault(Ext);
    if (!UkeUfsDisableAhit(Ext) ||
        (UkeUfsRegRead(Ext, UFS_REG_HCS) & UFS_HCS_UTMRLRDY) == 0u ||
        (UkeUfsRegRead(Ext, UFS_REG_UTMRLDBR) & 1u) != 0u) {
        return FALSE;
    }
    tag = (UCHAR)(0xC0u | (Ext->NextTaskTag++ & 0x1Fu));
    UkeUfsEncodeTmRequest(&Ext->Utmrl[0], tag, Lun, TmFunc, TargetTaskTag);
    /* Only the polled TM completion belongs to this path. Never echo IS. */
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UTMRCS);
    UkeUfsMemBarrier();
    UkeUfsRegWrite(Ext, UFS_REG_UTMRLDBR, 1u);
    return TRUE;
}

/* StartIoLock serializes the single TM slot. Let the ISR run during polling. */
BOOLEAN UkeUfsWaitTaskMgmt(_In_ PUKE_UFS_EXTENSION Ext) {
    uint8_t ocs = 0xFFu;
    uint8_t svc = 0xFFu;
    if (!UkeUfsPollReg(Ext, UFS_REG_UTMRLDBR, 1u, 0u, 100u, NULL, FALSE)) {
        UkeUfsRegWrite(Ext, UFS_REG_UTMRLCLR, ~1u);
        (VOID)UkeUfsDrainDoorbell(Ext, UFS_REG_UTMRLDBR, 1u, 5000u);
        return FALSE;
    }
    UkeUfsMemBarrier();
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UTMRCS);
    UkeUfsDecodeTmResponse(&Ext->Utmrl[0], &ocs, &svc);
    return (ocs == UFS_TRD_OCS_SUCCESS && (svc == UFS_TM_RESP_COMPLETE || svc == UFS_TM_RESP_SUCCEEDED));
}

static VOID UkeUfsConfigureVendorClocks(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN AtPassive) {
    ULONG coreClk = 0u;
    ULONG val9007 = 0u;
    ULONG desired9007 = 0x10u; /* 403 MHz * 40ns = 16 cycles per UFSDxe 0x1ed88 table */
    ULONG res9007 = 0xFFFFFFFFu;

    if (UkeUfsDmeGet(Ext, UFS_MIB_QCOM_VS_CORECLKCTRL, 0u, &coreClk, AtPassive)) {
        ULONG desired = (coreClk & ~0x0FFF0000u) | (UFS_SM7675_SYS1CLK_1US_VAL << 16);
        Ext->Telemetry.CoreClkBefore = coreClk;
        if (desired != coreClk) {
            (VOID)UkeUfsDmeSet(Ext, UFS_MIB_QCOM_VS_CORECLKCTRL, 0u, desired, AtPassive);
        }
        (VOID)UkeUfsDmeGet(Ext, UFS_MIB_QCOM_VS_CORECLKCTRL, 0u, &Ext->Telemetry.CoreClkAfter, AtPassive);
    }
    if (UkeUfsDmeGet(Ext, UFS_MIB_QCOM_VS_CLKDIV_9007, 0u, &val9007, AtPassive)) {
        desired9007 = (val9007 & ~0x7Fu) | 0x10u;
    }
    (VOID)UkeUfsSendUic(
        Ext,
        UFS_UIC_DME_SET,
        UFS_MIB_QCOM_VS_CLKDIV_9007,
        0u,
        desired9007,
        &res9007,
        NULL,
        AtPassive
    );
    Ext->Telemetry.Vendor9007Result = res9007;

    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_LOCAL_TX_LCC_ENABLE, 0u, 0u, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PEER_TX_LCC_ENABLE, 0u, 0u, AtPassive);
}

static ULONG UkeUfsTryHsGear(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Gear,
    _In_ BOOLEAN AtPassive
) {
    ULONG adapt009F = 0u;
    ULONG hcs = 0u;
    ULONG upmsPoll = 0u;
    ULONG txG = 0u, rxG = 0u;

    if (!UkeUfsDmeSet(Ext, UFS_MIB_PA_HSSERIES, 0u, Ext->Config.HSSeries, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_ACTIVETXDATALANES, 0u, Ext->Config.NumLanes, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_ACTIVERXDATALANES, 0u, Ext->Config.NumLanes, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_TXTERMINATION, 0u, 1u, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_RXTERMINATION, 0u, 1u, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_TXGEAR, 0u, Gear, AtPassive) ||
        !UkeUfsDmeSet(Ext, UFS_MIB_PA_RXGEAR, 0u, Gear, AtPassive)) {
        Ext->Telemetry.HsUpmsHcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
        return 10u;
    }

    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA0, 0u, 0x1FFFu, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA1, 0u, 0xFFFFu, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA2, 0u, 0x7FFFu, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA3, 0u, 0x1FFFu, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA4, 0u, 0xFFFFu, AtPassive);
    (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODEUSERDATA5, 0u, 0xFFFFu, AtPassive);

    if (Gear >= 4u) {
        /* Per MIPI M-PHY, 0x009F is RX_HS_ADAPT_INITIAL_CAPABILITY (0x00A1 is RX_MODE). */
        if (UkeUfsDmePeerGet(Ext, UFS_MIB_MPHY_RX_ADAPT_CAP, 4u, &adapt009F, AtPassive)) {
            Ext->Telemetry.PeerAdapt009F = adapt009F;
            (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_TXHSADAPTTYPE_L1, 0u, adapt009F, AtPassive);
        }
        (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_TXHSADAPTTYPE, 0u, UFS_ADAPT_INITIAL, AtPassive);
    } else {
        (VOID)UkeUfsDmeSet(Ext, UFS_MIB_PA_TXHSADAPTTYPE, 0u, UFS_ADAPT_NO_ADAPT, AtPassive);
    }

    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UPMS | UFS_IS_UE);
    if (!UkeUfsDmeSet(Ext, UFS_MIB_PA_PWRMODE, 0u, UFS_PWRMODE_FAST_RX_TX, AtPassive)) {
        Ext->Telemetry.HsUpmsHcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
        return 11u;
    }

    if (!UkeUfsPollReg(Ext, UFS_REG_IS, UFS_IS_UPMS, UFS_IS_UPMS,
                       Ext->InReset ? UFS_UPMS_RESET_TIMEOUT_MS : UFS_UPMS_TIMEOUT_MS,
                       &upmsPoll, AtPassive)) {
        Ext->Telemetry.HsUpmsHcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
        return 12u;
    }
    UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UPMS);
    hcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
    Ext->Telemetry.HsUpmsHcs = hcs;
    if ((hcs & UFS_HCS_UPMCRS_MASK) != UFS_HCS_UPMCRS_LOCAL) {
        return 13u;
    }
    if (UkeUfsDmeGet(Ext, UFS_MIB_PA_TXGEAR, 0u, &txG, AtPassive) &&
        UkeUfsDmeGet(Ext, UFS_MIB_PA_RXGEAR, 0u, &rxG, AtPassive)) {
        if (txG != Gear || rxG != Gear) {
            return 14u;
        }
    }
    return 1u;
}

static VOID UkeUfsNegotiateHs(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN AtPassive) {
    ULONG localMax = 0u, peerMax = 0u;
    ULONG targetGear = Ext->Config.HighSpeedGearMode;
    ULONG st;

    if (Ext->Config.SkipHsInit != 0u) {
        Ext->Telemetry.HsInitStatus = 2u;
        return;
    }

    if (UkeUfsDmeGet(Ext, UFS_MIB_PA_MAXRXHSGEAR, 0u, &localMax, AtPassive)) {
        Ext->Telemetry.LocalMaxHsGear = localMax;
        if (localMax >= 1u && localMax <= 5u && localMax < targetGear) {
            targetGear = localMax;
        }
    }
    if (UkeUfsDmePeerGet(Ext, UFS_MIB_PA_MAXRXHSGEAR, 0u, &peerMax, AtPassive)) {
        Ext->Telemetry.PeerMaxHsGear = peerMax;
        if (peerMax >= 1u && peerMax <= 5u && peerMax < targetGear) {
            targetGear = peerMax;
        }
    }

    {
        ULONG gear = targetGear;
        st = UkeUfsTryHsGear(Ext, gear, AtPassive);
        if (gear >= 4u) {
            Ext->Telemetry.G4AttemptStatus = st;
            while (st != 1u && gear > 3u) {
                ULONG hcsNow;
                if (gear == 5u) {
                    Ext->Telemetry.Reserved = (5u << 8) | (st & 0xFFu);
                }
                if (Ext->Telemetry.G4UpmsHcs == 0u) {
                    Ext->Telemetry.G4UpmsHcs = Ext->Telemetry.HsUpmsHcs;
                    Ext->Telemetry.G4Uecpa = UkeUfsRegRead(Ext, UFS_REG_UECPA);
                }

                /* Recover link state if needed, restore vendor clocks, and step down one gear. */
                UkeUfsRegWrite(Ext, UFS_REG_IS, UFS_IS_UPMS | UFS_IS_UE | UFS_IS_ULLS | UFS_IS_ULSS);
                hcsNow = UkeUfsRegRead(Ext, UFS_REG_HCS);
                if ((hcsNow & UFS_HCS_DP) == 0u) {
                    ULONG tries;
                    for (tries = 0u; tries < 3u; ++tries) {
                        (VOID)UkeUfsSendUic(Ext, UFS_UIC_DME_LINKSTARTUP, 0u, 0u, 0u, NULL, NULL, AtPassive);
                        UkeUfsDelayMs(Ext, 2u);
                        if ((UkeUfsRegRead(Ext, UFS_REG_HCS) & UFS_HCS_DP) != 0u) {
                            break;
                        }
                        UkeUfsDelayMs(Ext, 10u);
                    }
                }
                UkeUfsConfigureVendorClocks(Ext, AtPassive);
                --gear;
                st = UkeUfsTryHsGear(Ext, gear, AtPassive);
                if (gear == 4u) {
                    Ext->Telemetry.G4AttemptStatus = st;
                }
            }
        }
    }
    Ext->Telemetry.HsInitStatus = st;
}

static BOOLEAN UkeUfsReadDescriptorRuntime(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ UCHAR Idn,
    _In_ UCHAR Index,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutActualLen
);

static BOOLEAN UkeUfsSetQueryFlagRuntime(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ UCHAR Idn,
    _In_ UCHAR Index
) {
    ULONG intSlot = Ext->InternalSlot;
    UKE_UFS_UCD_SLOT* slot = &Ext->Ucds[intSlot];
    uint64_t slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;
    const UKE_UFSHCI_QUERY_UPIU* qr;

    UkeUfsEncodeQueryFlagIndexed(
        slot,
        (uint8_t)(0xB0u | (Ext->NextTaskTag++ & 0x0Fu)),
        1u,
        UFS_QUERY_OP_SET_FLAG,
        Idn,
        Index
    );
    UkeUfsEncodeUtrd(
        &Ext->Utrl[intSlot],
        slotPhys,
        UFS_TRD_DD_NONE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        0u
    );
    if (!UkeUfsSubmitInternalRuntime(Ext, intSlot, 100000u)) {
        return FALSE;
    }
    qr = (const UKE_UFSHCI_QUERY_UPIU*)slot->RespBytes;
    return ((qr->Hdr.TransType & 0x3Fu) == UFS_UPIU_TX_QUERY_RESP && qr->Hdr.Response == 0u);
}

static VOID UkeUfsConfigureWriteBooster(_In_ PUKE_UFS_EXTENSION Ext) {
    UCHAR devDesc[UFS_DEV_DESC_WB_SHARED_MIN_LEN];
    UCHAR unitDesc[UFS_UNIT_DESC_WB_MIN_LEN];
    ULONG devLen = 0u;
    ULONG unitLen = 0u;
    uint8_t wbType = 0u;
    uint8_t wbIndex = 0u;
    uint32_t allocUnits = 0u;

    if (Ext->DumpMode != 0u || Ext->Config.ReadOnlyMode != 0u ||
        Ext->Config.WriteBoosterEnable == 0u) {
        return;
    }
    if (!UkeUfsReadDescriptorRuntime(Ext, 0x00u, 0x00u, devDesc, sizeof(devDesc), &devLen) ||
        devLen < UFS_DEV_DESC_WB_MIN_LEN) {
        return;
    }
    if (devDesc[UFS_DEV_DESC_WB_TYPE_OFF] == UFS_WB_TYPE_LU_DEDICATED) {
        if (!UkeUfsReadDescriptorRuntime(Ext, 0x02u, UFS_UKE_WINDOWS_LUN,
                                         unitDesc, sizeof(unitDesc), &unitLen)) {
            return;
        }
    }
    if (!UkeUfsParseWriteBoosterConfig(devDesc, devLen,
                                       unitLen != 0u ? unitDesc : NULL, unitLen,
                                       UFS_UKE_WINDOWS_LUN,
                                       &wbType, &wbIndex, &allocUnits)) {
        return;
    }
    Ext->Telemetry.ConfigFlags |= (1u << 3); /* WB supported */
    if (wbType == UFS_WB_TYPE_SHARED) {
        Ext->Telemetry.ConfigFlags |= (1u << 5); /* WB shared buffer */
    }
    if (!UkeUfsSetQueryFlagRuntime(Ext, UFS_QUERY_FLAG_WB_EN, wbIndex)) {
        return;
    }
    Ext->Telemetry.ConfigFlags |= (1u << 4); /* WB enabled */
    /* Enable hibernate flush only; leave active-state flush (0x0F) off by default. */
    if (UkeUfsSetQueryFlagRuntime(Ext, UFS_QUERY_FLAG_WB_BUFF_FLUSH_HIBERN8, wbIndex)) {
        Ext->Telemetry.ConfigFlags |= (1u << 6); /* WB hibernate flush enabled */
    }
}

BOOLEAN UkeUfsInitController(_In_ PUKE_UFS_EXTENSION Ext, _In_ BOOLEAN AtPassive) {
    ULONG cfg1;
    ULONG hcs;
    ULONG tries;
    ULONG pwr = 0u, txG = 0u, rxG = 0u, ser = 0u, txL = 0u, rxL = 0u;
    ULONG ahit;
    UKE_UFS_UIC_ERRORS uic;

    Ext->WriteGeometryValid = FALSE;
    Ext->UtriacrActive = FALSE;
    UkeUfsMemZero(&Ext->Telemetry, sizeof(Ext->Telemetry));
    Ext->Telemetry.Magic = UKE_UFS_TELEMETRY_MAGIC;
    Ext->Telemetry.Version = UKE_UFS_TELEMETRY_VERSION;
    Ext->Telemetry.Size = sizeof(Ext->Telemetry);
    Ext->Telemetry.ConfigFlags =
        ((Ext->Config.ReadOnlyMode != 0u) ? 1u : 0u) |
        ((Ext->Config.WriteAllowEndLba > Ext->Config.WriteAllowStartLba) ? 2u : 0u) |
        ((Ext->DumpMode != 0u) ? 4u : 0u);
    Ext->Telemetry.Cap = UkeUfsRegRead(Ext, UFS_REG_CAP);
    Ext->Telemetry.Ver = UkeUfsRegRead(Ext, UFS_REG_VER);

    if (!UkeUfsStopController(Ext)) {
        Ext->Telemetry.Reserved = 1001u;
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }

    cfg1 = UkeUfsRegRead(Ext, UFS_QCOM_REG_UFS_CFG1);
    Ext->Telemetry.Cfg1Before = cfg1;
    /* Preserve UFSDxe REG_UFS_CFG1 QUNIPRO_SEL (bit0=1) and ensure G4_SEL (bit5) is cleared. */
    {
        ULONG desiredCfg1 = (cfg1 & ~UFS_QCOM_CFG1_G4_SEL) | UFS_QCOM_CFG1_QUNIPRO_SEL;
        if (desiredCfg1 != cfg1) {
            UkeUfsRegWrite(Ext, UFS_QCOM_REG_UFS_CFG1, desiredCfg1);
        }
    }
    Ext->Telemetry.Cfg1After = UkeUfsRegRead(Ext, UFS_QCOM_REG_UFS_CFG1);

    UkeUfsRegWrite(Ext, UFS_REG_HCE, UFS_HCE_ENABLE);
    Ext->ControllerStopped = FALSE;
    if (!UkeUfsPollReg(Ext, UFS_REG_HCE, UFS_HCE_ENABLE, UFS_HCE_ENABLE, 100u, NULL, AtPassive)) {
        Ext->Telemetry.Reserved = 1002u;
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }

    UkeUfsRegWrite(Ext, UFS_REG_UTRIACR, 0u);
    if (!UkeUfsDisableAhit(Ext) || UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) != 0u ||
        UkeUfsRegRead(Ext, UFS_REG_UTMRLDBR) != 0u) {
        Ext->Telemetry.Reserved = 1003u;
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }
    UkeUfsRegWrite(Ext, UFS_REG_IS, UkeUfsRegRead(Ext, UFS_REG_IS));

    /* Program SM7675 SYS1CLK_1US = 403; never write invalid [0xC4]. */
    UkeUfsRegWrite(Ext, UFS_QCOM_REG_SYS1CLK_1US, UFS_SM7675_SYS1CLK_1US_VAL);
    Ext->Telemetry.Sys1ClkAfter = UkeUfsRegRead(Ext, UFS_QCOM_REG_SYS1CLK_1US);

    UkeUfsRegWrite(Ext, UFS_REG_UTRLBA, (ULONG)(Ext->PoolPhys.QuadPart & 0xFFFFFC00ull));
    UkeUfsRegWrite(Ext, UFS_REG_UTRLBAU, (ULONG)(Ext->PoolPhys.QuadPart >> 32));
    {
        uint64_t tmrlPhys = (uint64_t)Ext->PoolPhys.QuadPart + 1024ull;
        UkeUfsRegWrite(Ext, UFS_REG_UTMRLBA, (ULONG)(tmrlPhys & 0xFFFFFC00ull));
        UkeUfsRegWrite(Ext, UFS_REG_UTMRLBAU, (ULONG)(tmrlPhys >> 32));
    }

    for (tries = 1u; tries <= 3u; ++tries) {
        Ext->Telemetry.LinkStartupTries = tries;
        BOOLEAN started = UkeUfsSendUic(Ext, UFS_UIC_DME_LINKSTARTUP, 0u, 0u, 0u, NULL, NULL, AtPassive);
        UkeUfsDelayMs(Ext, 2u);
        hcs = UkeUfsRegRead(Ext, UFS_REG_HCS);
        Ext->Telemetry.LinkHcs = hcs;
        if (started && (hcs & UFS_HCS_DP) != 0u) {
            break;
        }
        UkeUfsDelayMs(Ext, 10u);
    }
    if (tries > 3u) {
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }

    UkeUfsRegWrite(Ext, UFS_REG_UTRLRSR, 1u);
    UkeUfsRegWrite(Ext, UFS_REG_UTMRLRSR, 1u);
    if (!UkeUfsPollReg(Ext, UFS_REG_HCS, UFS_HCS_UTRLRDY | UFS_HCS_UTMRLRDY,
                       UFS_HCS_UTRLRDY | UFS_HCS_UTMRLRDY, 100u, NULL, AtPassive)) {
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }

    UkeUfsConfigureVendorClocks(Ext, AtPassive);

    if (!UkeUfsWaitNopAndDeviceInit(Ext, AtPassive)) {
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }

    UkeUfsNegotiateHs(Ext, AtPassive);
    if ((Ext->InReset && Ext->Telemetry.HsInitStatus >= 10u) ||
        (UkeUfsRegRead(Ext, UFS_REG_HCS) & UFS_HCS_DP) == 0u) {
        (VOID)UkeUfsStopController(Ext);
        UkeUfsSaveTelemetry(Ext, AtPassive);
        return FALSE;
    }
    if (Ext->Config.ReadOnlyMode == 0u || Ext->DumpMode != 0u) {
        UCHAR unit[0x23];
        ULONG actual = 0u;
        BOOLEAN read = UkeUfsReadDescriptorRuntime(Ext, 0x02u, UFS_UKE_WINDOWS_LUN, unit, sizeof(unit), &actual);
        if (!read && Ext->InReset) {
            (VOID)UkeUfsStopController(Ext);
            return FALSE;
        }
        Ext->WriteGeometryValid = read && UkeUfsUnitHasWriteGeometry(unit, actual, Ext->Config.WriteAllowEndLba);
    }
    if (Ext->DumpMode == DUMP_MODE_HIBER && !Ext->WriteGeometryValid) {
        Ext->Telemetry.Reserved = 1004u;
        (VOID)UkeUfsStopController(Ext);
        return FALSE;
    }
    UkeUfsConfigureWriteBooster(Ext);

    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_PWRMODE, 0u, &pwr, AtPassive);
    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_TXGEAR, 0u, &txG, AtPassive);
    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_RXGEAR, 0u, &rxG, AtPassive);
    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_HSSERIES, 0u, &ser, AtPassive);
    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_ACTIVETXDATALANES, 0u, &txL, AtPassive);
    (VOID)UkeUfsDmeGet(Ext, UFS_MIB_PA_ACTIVERXDATALANES, 0u, &rxL, AtPassive);
    Ext->Telemetry.NegotiatedPwrMode = pwr;
    Ext->Telemetry.NegotiatedTxGear = txG;
    Ext->Telemetry.NegotiatedRxGear = rxG;
    Ext->Telemetry.NegotiatedSeries = ser;
    Ext->Telemetry.ActiveTxLanes = txL;
    Ext->Telemetry.ActiveRxLanes = rxL;
    UkeUfsReadUicErrors(Ext, &uic);
    Ext->Telemetry.Uecpa = uic.Uecpa;

    /* Leave IE masked until the caller publishes readiness under InterruptLock. */
    {
        ULONG status = UkeUfsRegRead(Ext, UFS_REG_IS);
        if ((status & (UFS_IS_FATAL_ERRORS | UFS_IS_UTPES)) != 0u ||
            (UkeUfsRegRead(Ext, UFS_REG_HCS) & UFS_HCS_DP) == 0u ||
            (Ext->InReset && Ext->ResetStallUsRemaining == 0u)) {
            (VOID)UkeUfsStopController(Ext);
            UkeUfsSaveTelemetry(Ext, AtPassive);
            return FALSE;
        }
        UkeUfsRegWrite(Ext, UFS_REG_IS, status);
    }
    ahit = UkeUfsRuntimeAhit(Ext->Telemetry.Cap, Ext->Config.AutoHibern8IdleMs,
                             Ext->DumpMode, Ext->AhitFallbackDisabled);
    if (ahit != 0u) {
        UkeUfsRegWrite(Ext, UFS_REG_AHIT, ahit);
        Ext->AhitActive = UkeUfsRegRead(Ext, UFS_REG_AHIT) == ahit;
        if (!Ext->AhitActive && !UkeUfsDisableAhit(Ext)) {
            (VOID)UkeUfsStopController(Ext);
            return FALSE;
        }
    }
    if (Ext->DumpMode == 0u) {
        ULONG utriacr = UkeUfsEncodeUtriacr(Ext->Config.InterruptAggrCount,
                                            Ext->Config.InterruptAggrTimeout);
        UkeUfsRegWrite(Ext, UFS_REG_UTRIACR, utriacr);
        if (utriacr != 0u) {
            UkeUfsRegWrite(Ext, UFS_REG_UTRIACR, UFS_UTRIACR_IAEN | UFS_UTRIACR_CTR);
        }
        Ext->UtriacrActive = (utriacr != 0u);
        if (Ext->UtriacrActive) {
            Ext->Telemetry.ConfigFlags |= (1u << 7);
        }
    }
    UkeUfsSaveTelemetry(Ext, AtPassive);
    return TRUE;
}

static BOOLEAN UkeUfsSubmitInternalRuntime(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ ULONG Slot,
    _In_ ULONG TimeoutUs
) {
    ULONG bit = 1u << Slot;
    ULONG elapsedUs = 0u;
    BOOLEAN ok = FALSE;

    if (TimeoutUs > 250000u) {
        TimeoutUs = 250000u;
    }
    /* Track the internal slot separately from ActiveSlotMask so HwStartIo never
     * performs a non-atomic RMW on ActiveSlotMask racing with UkeUfsInterrupt. */
    if (Ext->RecoveryPending || Ext->InternalSlotBusy || (UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & bit) != 0u) {
        return FALSE;
    }
    Ext->InternalSlotBusy = TRUE;
    /* Do not touch UFS_REG_IS at runtime so concurrent SCSI slots 0..30 keep their UTRCS IRQ.
     * Clear the UTRD interrupt bit (Dw0 bit 24) because this internal slot is polled. */
    Ext->Utrl[Slot].Dw0 &= ~(1u << 24);
    UkeUfsMemBarrier();
    UkeUfsRegWrite(Ext, UFS_REG_UTRLDBR, bit);

    while ((UkeUfsRegRead(Ext, UFS_REG_UTRLDBR) & bit) != 0u) {
        if (elapsedUs >= TimeoutUs || !UkeUfsStall(Ext, 25u)) {
            UkeUfsRegWrite(Ext, UFS_REG_UTRLCLR, ~bit);
            (VOID)UkeUfsDrainDoorbell(Ext, UFS_REG_UTRLDBR, bit, 5000u);
            Ext->InternalSlotBusy = FALSE;
            return FALSE;
        }
        elapsedUs += 25u;
    }
    UkeUfsMemBarrier();
    ok = ((Ext->Utrl[Slot].Dw2 & 0xFFu) == UFS_TRD_OCS_SUCCESS);
    Ext->InternalSlotBusy = FALSE;
    return ok;
}

static BOOLEAN UkeUfsReadDescriptorRuntime(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_ UCHAR Idn,
    _In_ UCHAR Index,
    _Out_writes_bytes_(MaxLen) PUCHAR OutBuf,
    _In_ ULONG MaxLen,
    _Out_ PULONG OutActualLen
) {
    ULONG intSlot = Ext->InternalSlot;
    UKE_UFS_UCD_SLOT* slot = &Ext->Ucds[intSlot];
    uint64_t slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;
    const UKE_UFSHCI_QUERY_UPIU* qr;
    ULONG respAvail = UFS_UCD_RESP_MAX_BYTES - sizeof(UKE_UFSHCI_QUERY_UPIU);
    ULONG reqLen = (MaxLen < respAvail) ? MaxLen : respAvail;
    ULONG dataLen;

    *OutActualLen = 0u;
    UkeUfsMemZero(OutBuf, MaxLen);
    UkeUfsEncodeQueryDesc(slot, (uint8_t)(0xB0u | (Ext->NextTaskTag++ & 0x0Fu)), Idn, Index, (uint16_t)reqLen);
    UkeUfsEncodeUtrd(
        &Ext->Utrl[intSlot],
        slotPhys,
        UFS_TRD_DD_NONE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        0u
    );
    if (!UkeUfsSubmitInternalRuntime(Ext, intSlot, 100000u)) {
        return FALSE;
    }
    qr = (const UKE_UFSHCI_QUERY_UPIU*)slot->RespBytes;
    if ((qr->Hdr.TransType & 0x3Fu) != UFS_UPIU_TX_QUERY_RESP || qr->Hdr.Response != 0u) {
        return FALSE;
    }
    dataLen = (ULONG)UkeSwap16(qr->Hdr.DataSegLenBe);
    if (dataLen > reqLen) {
        dataLen = reqLen;
    }
    if (dataLen > 0u) {
        StorPortCopyMemory(OutBuf, slot->RespBytes + sizeof(UKE_UFSHCI_QUERY_UPIU), dataLen);
    }
    *OutActualLen = dataLen;
    return (dataLen > 0u);
}

static BOOLEAN UkeUfsRpmbScsiCmd(
    _In_ PUKE_UFS_EXTENSION Ext,
    _In_reads_bytes_(CdbLen) const uint8_t* Cdb,
    _In_ uint8_t CdbLen,
    _In_ uint32_t DataDir,
    _In_ uint32_t XferBytes,
    _Out_opt_ ULONG* OutScsiStatus,
    _Out_opt_ UCHAR* OutSenseKey
) {
    ULONG intSlot = Ext->InternalSlot;
    UKE_UFS_UCD_SLOT* slot = &Ext->Ucds[intSlot];
    uint64_t slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;
    uint16_t prdtCount = 0u;
    UKE_UFS_DECODED_RESULT res;

    if (OutScsiStatus != NULL) {
        *OutScsiStatus = 0xFFu;
    }
    if (OutSenseKey != NULL) {
        *OutSenseKey = 0u;
    }
    if (XferBytes > UFS_RPMB_BOUNCE_BYTES || Ext->RpmbBounceVirt == NULL || Ext->RpmbBouncePhys == 0ull) {
        return FALSE;
    }

    UkeUfsEncodeCommand(
        slot,
        (uint8_t)(0xA0u | (Ext->NextTaskTag++ & 0x0Fu)),
        UKE_UFS_RPMB_WLUN,
        DataDir,
        XferBytes,
        Cdb,
        CdbLen
    );
    if (DataDir != UFS_TRD_DD_NONE && XferBytes > 0u) {
        prdtCount = UkeUfsAppendPrdtSegment(slot->Prdt, UFS_MAX_PRDT_ENTRIES, 0u, Ext->RpmbBouncePhys, XferBytes);
        if (prdtCount == 0u) {
            return FALSE;
        }
    }
    UkeUfsEncodeUtrd(
        &Ext->Utrl[intSlot],
        slotPhys,
        DataDir,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        prdtCount
    );
    if (!UkeUfsSubmitInternalRuntime(Ext, intSlot, 100000u)) {
        return FALSE;
    }
    UkeUfsDecodeResponse(&Ext->Utrl[intSlot], slot, &res);
    if (OutScsiStatus != NULL) {
        *OutScsiStatus = (ULONG)res.ScsiStatus;
    }
    if (OutSenseKey != NULL && res.SenseLength >= 3u) {
        *OutSenseKey = (UCHAR)(res.SenseData[2] & 0x0Fu);
    }
    return (res.Ocs == UFS_TRD_OCS_SUCCESS && res.UpiuTransType == UFS_UPIU_TX_RESPONSE &&
            res.UpiuResponse == 0u && res.ScsiStatus == 0u && res.ResidualCount == 0u);
}

static VOID UkeUfsRpmbClearUnitAttention(_In_ PUKE_UFS_EXTENSION Ext) {
    uint8_t senseCdb[6];
    UkeUfsMemZero(senseCdb, sizeof(senseCdb));
    senseCdb[0] = 0x03u; /* REQUEST SENSE */
    senseCdb[4] = 20u;   /* 4-byte aligned PRDT length per UFSHCI spec */
    if (Ext->RpmbBounceVirt != NULL) {
        UkeUfsMemZero(Ext->RpmbBounceVirt, 32u);
        (VOID)UkeUfsRpmbScsiCmd(Ext, senseCdb, sizeof(senseCdb), UFS_TRD_DD_READ, 20u, NULL, NULL);
    }
}

ULONG UkeUfsRpmbGetInfo(_In_ PUKE_UFS_EXTENSION Ext, _Out_ UKE_UFS_RPMB_INFO_DATA* OutInfo) {
    UCHAR devDesc[0x40];
    UCHAR geoDesc[0x48];
    UCHAR unitDesc[0x24];
    ULONG devLen = 0u, geoLen = 0u, unitLen = 0u;
    ULONG rawRwSize;
    ULONG effRwSize;

    UkeUfsMemZero(OutInfo, sizeof(*OutInfo));
    if (Ext->DumpMode != 0u || !Ext->AdapterReady || Ext->MmioBase == NULL ||
        Ext->Ucds == NULL || Ext->Utrl == NULL || Ext->RpmbBounceVirt == NULL) {
        return UKE_UFS_RPMB_ERR_NOT_READY;
    }
    if (Ext->InternalSlotBusy) {
        return UKE_UFS_RPMB_ERR_BUSY;
    }

    if (!UkeUfsReadDescriptorRuntime(Ext, 0x00u, 0x00u, devDesc, sizeof(devDesc), &devLen) || devLen < 0x12u) {
        return UKE_UFS_RPMB_ERR_IO;
    }
    if (!UkeUfsReadDescriptorRuntime(Ext, 0x07u, 0x00u, geoDesc, sizeof(geoDesc), &geoLen) || geoLen < 0x18u) {
        return UKE_UFS_RPMB_ERR_IO;
    }
    if (!UkeUfsReadDescriptorRuntime(Ext, 0x02u, UKE_UFS_RPMB_WLUN, unitDesc, 0x23u, &unitLen) || unitLen < 0x14u) {
        return UKE_UFS_RPMB_ERR_IO;
    }

    UkeUfsRpmbClearUnitAttention(Ext);

    rawRwSize = (ULONG)geoDesc[0x17];
    effRwSize = (rawRwSize == 0u) ? 1u : rawRwSize;
    if (effRwSize > UKE_UFS_RPMB_MAX_RSP_FRAMES) {
        effRwSize = UKE_UFS_RPMB_MAX_RSP_FRAMES;
    }

    OutInfo->SpecVersionHi  = (uint32_t)devDesc[0x10];
    OutInfo->RawRwSize      = (uint32_t)rawRwSize;
    OutInfo->RawUnitByte13  = (uint32_t)unitDesc[0x13];
    OutInfo->RelWrCount     = (uint32_t)effRwSize;
    OutInfo->DevType        = UKE_UFS_RPMB_DEV_TYPE_UFS;
    OutInfo->RpmbNumSectors = UkeUfsRpmbCalcNumSectors(devDesc[0x10], unitDesc, unitLen);
    return UKE_UFS_RPMB_OK;
}

ULONG UkeUfsRpmbReadFrames(
    _In_ PUKE_UFS_EXTENSION Ext,
    _Inout_ UKE_UFS_RPMB_READ_HDR* Hdr,
    _Out_writes_bytes_(RspBufCap) PUCHAR RspBuf,
    _In_ ULONG RspBufCap
) {
    uint8_t secOutCdb[12];
    uint8_t secInCdb[12];
    ULONG xferBytes;
    ULONG scsiSt = 0u;
    UCHAR senseKey = 0u;
    BOOLEAN ok;

    Hdr->OutRspBytes = 0u;
    Hdr->OutScsiStatus = 0u;
    Hdr->OutStage = 0u;

    if (Ext->DumpMode != 0u || !Ext->AdapterReady || Ext->MmioBase == NULL ||
        Ext->Ucds == NULL || Ext->Utrl == NULL || Ext->RpmbBounceVirt == NULL) {
        return UKE_UFS_RPMB_ERR_NOT_READY;
    }
    if (Ext->InternalSlotBusy) {
        return UKE_UFS_RPMB_ERR_BUSY;
    }
    if (Hdr->RspFrameCount == 0u || Hdr->RspFrameCount > UKE_UFS_RPMB_MAX_RSP_FRAMES) {
        return UKE_UFS_RPMB_ERR_INVALID;
    }
    xferBytes = Hdr->RspFrameCount * UKE_UFS_RPMB_FRAME_BYTES;
    if (xferBytes > RspBufCap || xferBytes > UFS_RPMB_BOUNCE_BYTES) {
        return UKE_UFS_RPMB_ERR_INVALID;
    }

    /* Strictly READ-ONLY hardware safety gate: unconditionally reject write/key-program frames. */
    if (!UkeUfsRpmbIsReadOnlyFrame(Hdr->ReqFrame)) {
        return UKE_UFS_RPMB_ERR_WRITE_BLOCKED;
    }

    UkeUfsRpmbBuildSecOutCdb(secOutCdb, UKE_UFS_RPMB_FRAME_BYTES);
    UkeUfsRpmbBuildSecInCdb(secInCdb, xferBytes);

    StorPortCopyMemory(Ext->RpmbBounceVirt, Hdr->ReqFrame, UKE_UFS_RPMB_FRAME_BYTES);
    UkeUfsMemBarrier();
    ok = UkeUfsRpmbScsiCmd(
        Ext, secOutCdb, sizeof(secOutCdb), UFS_TRD_DD_WRITE, UKE_UFS_RPMB_FRAME_BYTES, &scsiSt, &senseKey
    );
    if (!ok && scsiSt == SCSISTAT_CHECK_CONDITION && senseKey == 0x06u) {
        /* UNIT ATTENTION on first WLUN 0xC4 access: clear and retry once. */
        UkeUfsRpmbClearUnitAttention(Ext);
        StorPortCopyMemory(Ext->RpmbBounceVirt, Hdr->ReqFrame, UKE_UFS_RPMB_FRAME_BYTES);
        UkeUfsMemBarrier();
        ok = UkeUfsRpmbScsiCmd(
            Ext, secOutCdb, sizeof(secOutCdb), UFS_TRD_DD_WRITE, UKE_UFS_RPMB_FRAME_BYTES, &scsiSt, &senseKey
        );
    }
    if (!ok) {
        Hdr->OutScsiStatus = scsiSt;
        Hdr->OutStage = 1u;
        return UKE_UFS_RPMB_ERR_IO;
    }

    UkeUfsMemZero(Ext->RpmbBounceVirt, xferBytes);
    UkeUfsMemBarrier();
    ok = UkeUfsRpmbScsiCmd(
        Ext, secInCdb, sizeof(secInCdb), UFS_TRD_DD_READ, xferBytes, &scsiSt, &senseKey
    );
    if (!ok) {
        Hdr->OutScsiStatus = scsiSt;
        Hdr->OutStage = 2u;
        return UKE_UFS_RPMB_ERR_IO;
    }

    UkeUfsMemBarrier();
    StorPortCopyMemory(RspBuf, Ext->RpmbBounceVirt, xferBytes);
    Hdr->OutRspBytes = xferBytes;
    Hdr->OutScsiStatus = scsiSt;
    Hdr->OutStage = 0u;
    return UKE_UFS_RPMB_OK;
}

ULONG UkeUfsGptWriteLbas(
    _In_ PUKE_UFS_EXTENSION Ext,
    _Inout_ UKE_UFS_GPT_WRITE_HDR* Hdr,
    _In_reads_bytes_(DataLen) const UCHAR* Data,
    _In_ ULONG DataLen
) {
    UCHAR unitDesc[0x24];
    ULONG unitLen = 0u;
    uint64_t totalBlocks;
    ULONG xferBytes;
    ULONG intSlot;
    UKE_UFS_UCD_SLOT* slot;
    uint64_t slotPhys;
    uint16_t prdtCount;
    uint8_t cdb[10];
    UKE_UFS_DECODED_RESULT res;

    if (Hdr == NULL || Data == NULL) {
        return UKE_UFS_GPT_ERR_INVALID;
    }
    Hdr->OutScsiStatus = 0xFFu;
    if (Ext->DumpMode != 0u || !Ext->AdapterReady || Ext->MmioBase == NULL ||
        Ext->Ucds == NULL || Ext->Utrl == NULL || Ext->RpmbBounceVirt == NULL ||
        Ext->RpmbBouncePhys == 0ull) {
        return UKE_UFS_GPT_ERR_NOT_READY;
    }
    if (Hdr->Lun != UFS_UKE_WINDOWS_LUN || !UkeUfsCanWriteLun(Ext, UFS_UKE_WINDOWS_LUN)) {
        return UKE_UFS_GPT_ERR_DENIED;
    }
    if (Ext->InternalSlotBusy) {
        return UKE_UFS_GPT_ERR_BUSY;
    }
    if (Hdr->Lun > 7u || Hdr->BlockCount == 0u || Hdr->BlockCount > UKE_UFS_GPT_MAX_BLOCKS) {
        return UKE_UFS_GPT_ERR_INVALID;
    }
    xferBytes = Hdr->BlockCount * UKE_UFS_GPT_BLOCK_BYTES;
    if (DataLen < xferBytes || xferBytes > UFS_RPMB_BOUNCE_BYTES) {
        return UKE_UFS_GPT_ERR_INVALID;
    }

    if (!UkeUfsReadDescriptorRuntime(Ext, 0x02u, (UCHAR)Hdr->Lun, unitDesc, 0x23u, &unitLen)) {
        return UKE_UFS_GPT_ERR_IO;
    }
    totalBlocks = UkeUfsParseUnitLogicalBlockCount(unitDesc, unitLen);
    if (!UkeUfsIsGptMetadataRangeAllowed((uint8_t)Hdr->Lun, Hdr->StartLba, Hdr->BlockCount, totalBlocks)) {
        return UKE_UFS_GPT_ERR_DENIED;
    }

    UkeUfsMemZero(cdb, sizeof(cdb));
    cdb[0] = 0x2Au; /* WRITE(10) */
    cdb[2] = (uint8_t)((Hdr->StartLba >> 24) & 0xFFu);
    cdb[3] = (uint8_t)((Hdr->StartLba >> 16) & 0xFFu);
    cdb[4] = (uint8_t)((Hdr->StartLba >> 8) & 0xFFu);
    cdb[5] = (uint8_t)(Hdr->StartLba & 0xFFu);
    cdb[7] = (uint8_t)((Hdr->BlockCount >> 8) & 0xFFu);
    cdb[8] = (uint8_t)(Hdr->BlockCount & 0xFFu);

    /* GPT metadata range and LUN 0 write-enable checks above govern this path;
     * ReadOnlyMode must still be 0 (enforced by UkeUfsCanWriteLun). Do not apply
     * the Windows data-partition LBA window check here because GPT lives at LBA 0..33 / tail. */
    if (Ext->Config.ReadOnlyMode != 0u) {
        return UKE_UFS_GPT_ERR_DENIED;
    }

    StorPortCopyMemory(Ext->RpmbBounceVirt, (PVOID)Data, xferBytes);
    UkeUfsMemBarrier();

    intSlot = Ext->InternalSlot;
    slot = &Ext->Ucds[intSlot];
    slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;

    UkeUfsEncodeCommand(
        slot,
        (uint8_t)(0x90u | (Ext->NextTaskTag++ & 0x0Fu)),
        (uint8_t)Hdr->Lun,
        UFS_TRD_DD_WRITE,
        xferBytes,
        cdb,
        (uint8_t)sizeof(cdb)
    );
    prdtCount = UkeUfsAppendPrdtSegment(slot->Prdt, UFS_MAX_PRDT_ENTRIES, 0u, Ext->RpmbBouncePhys, xferBytes);
    if (prdtCount == 0u) {
        return UKE_UFS_GPT_ERR_IO;
    }
    UkeUfsEncodeUtrd(
        &Ext->Utrl[intSlot],
        slotPhys,
        UFS_TRD_DD_WRITE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        prdtCount
    );
    if (!UkeUfsSubmitInternalRuntime(Ext, intSlot, 250000u)) {
        return UKE_UFS_GPT_ERR_IO;
    }
    UkeUfsDecodeResponse(&Ext->Utrl[intSlot], slot, &res);
    Hdr->OutScsiStatus = (uint32_t)res.ScsiStatus;
    if (res.Ocs != UFS_TRD_OCS_SUCCESS || res.UpiuTransType != UFS_UPIU_TX_RESPONSE ||
        res.UpiuResponse != 0u || res.ScsiStatus != 0u || res.ResidualCount != 0u) {
        return UKE_UFS_GPT_ERR_IO;
    }
    return UkeUfsSyncCacheLun(Ext, (UCHAR)Hdr->Lun) ? UKE_UFS_GPT_OK : UKE_UFS_GPT_ERR_IO;
}

ULONG UkeUfsSetBootLunEn(_In_ PUKE_UFS_EXTENSION Ext, _In_ ULONG BootLunEn) {
    ULONG intSlot;
    UKE_UFS_UCD_SLOT* slot;
    uint64_t slotPhys;
    const UKE_UFSHCI_QUERY_UPIU* qr;

    if (BootLunEn != 1u && BootLunEn != 2u) {
        return UKE_UFS_GPT_ERR_INVALID;
    }
    if (Ext->DumpMode != 0u || !Ext->AdapterReady || Ext->MmioBase == NULL ||
        Ext->Ucds == NULL || Ext->Utrl == NULL) {
        return UKE_UFS_GPT_ERR_NOT_READY;
    }
    if (Ext->Config.ReadOnlyMode != 0u) {
        return UKE_UFS_GPT_ERR_DENIED;
    }
    if (Ext->InternalSlotBusy) {
        return UKE_UFS_GPT_ERR_BUSY;
    }

    intSlot = Ext->InternalSlot;
    slot = &Ext->Ucds[intSlot];
    slotPhys = Ext->UcdsPhysBase + (uint64_t)intSlot * UFS_UCD_SLOT_STRIDE_BYTES;

    UkeUfsEncodeQueryWriteAttr(
        slot,
        (uint8_t)(0xB0u | (Ext->NextTaskTag++ & 0x0Fu)),
        UFS_QUERY_ATTR_BOOT_LUN_EN,
        BootLunEn
    );
    UkeUfsEncodeUtrd(
        &Ext->Utrl[intSlot],
        slotPhys,
        UFS_TRD_DD_NONE,
        UFS_UCD_RESP_OFFSET_BYTES,
        UFS_UCD_RESP_MAX_BYTES,
        UFS_UCD_PRDT_OFFSET_BYTES,
        0u
    );
    if (!UkeUfsSubmitInternalRuntime(Ext, intSlot, 100000u)) {
        return UKE_UFS_GPT_ERR_IO;
    }
    qr = (const UKE_UFSHCI_QUERY_UPIU*)slot->RespBytes;
    if ((qr->Hdr.TransType & 0x3Fu) != UFS_UPIU_TX_QUERY_RESP || qr->Hdr.Response != 0u) {
        return UKE_UFS_GPT_ERR_IO;
    }
    return UKE_UFS_GPT_OK;
}
