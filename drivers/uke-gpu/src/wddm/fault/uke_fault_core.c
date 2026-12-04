/* SPDX-License-Identifier: MIT */
/*
 * uke_fault_core.c - Stage 7-C4: Fault capture/classification + TDR state machine.
 */
#include "uke_fault_core.h"

static UKE_FAULT_BACKEND g_FaultBackend;

static UKE_TDR_ACTION ActionForType(UKE_FAULT_TYPE Type, uke_u8 *Retryable)
{
    *Retryable = 0;
    switch (Type) {
    case UKE_FAULT_DUMMY_PARITY:
        *Retryable = 1;
        return UKE_TDR_ACTION_RETRY;
    case UKE_FAULT_TIMEOUT:
        return UKE_TDR_ACTION_RESET_ENGINE;
    case UKE_FAULT_SMMU_TRANSLATION:
    case UKE_FAULT_SMMU_PERMISSION:
    case UKE_FAULT_CP_HW:
    case UKE_FAULT_RB:
    case UKE_FAULT_HANG:
        return UKE_TDR_ACTION_RESET_DEVICE;
    default:
        return UKE_TDR_ACTION_FAIL;
    }
}

uke_status UkeFaultClassifyType(UKE_FAULT_TYPE Type, UKE_FAULT_CLASS *OutClass)
{
    UKE_FAULT_CLASS C;
    if (OutClass == (UKE_FAULT_CLASS *)0) { return UKE_STATUS_INVALID_PARAMETER; }
    if ((uke_u32)Type >= (uke_u32)UKE_FAULT_TYPE_MAX) { return UKE_STATUS_INVALID_PARAMETER; }
    C.Action = ActionForType(Type, &C.Retryable);
    *OutClass = C;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFaultCoreInit(UKE_TDR_CONTEXT *Tdr, const UKE_FAULT_BACKEND *Backend)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || Backend == (const UKE_FAULT_BACKEND *)0 ||
        Backend->Tick == 0 || Backend->Quiesce == 0 || Backend->ResetEngine == 0 ||
        Backend->ResetDevice == 0 || Backend->Restart == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_FAULT_ZERO(Tdr, sizeof(*Tdr));
    g_FaultBackend = *Backend;
    Tdr->State = UKE_TDR_IDLE;
    Tdr->Generation = 1;
    Tdr->Inited = 1;
    UKE_FAULT_LOG0("fault core init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFaultRecord(UKE_TDR_CONTEXT *Tdr, UKE_FAULT_TYPE Type, uke_u32 ContextId,
                          uke_u64 FaultAddress, uke_u32 FenceValue, uke_u32 SubmissionId,
                          uke_u32 Fsr, uke_u32 Gfsr, uke_u32 CpStatus, uke_u32 RbbmStatus,
                          UKE_FAULT_RECORD **RecordOut)
{
    UKE_FAULT_CLASS C;
    UKE_FAULT_RECORD *R;
    uke_status St;
    uke_u32 i;

    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    St = UkeFaultClassifyType(Type, &C);
    if (St != UKE_STATUS_SUCCESS) { return St; }

    if (Tdr->RecordCount < UKE_FAULT_RECORDS_MAX) {
        R = &Tdr->Records[Tdr->RecordCount];
        Tdr->RecordCount++;
    } else {
        /* keep newest MAX; drop oldest (history bounded, total counter kept) */
        for (i = 1; i < UKE_FAULT_RECORDS_MAX; i++) {
            Tdr->Records[i - 1] = Tdr->Records[i];
        }
        R = &Tdr->Records[UKE_FAULT_RECORDS_MAX - 1];
    }
    UKE_FAULT_ZERO(R, sizeof(*R));
    R->Timestamp = g_FaultBackend.Tick(g_FaultBackend.Ctx);
    R->Type = Type;
    R->Action = C.Action;
    R->Retryable = C.Retryable;
    R->ContextId = ContextId;
    R->FaultAddress = FaultAddress;
    R->FenceValue = FenceValue;
    R->SubmissionId = SubmissionId;
    R->Fsr = Fsr;
    R->Gfsr = Gfsr;
    R->CpStatus = CpStatus;
    R->RbbmStatus = RbbmStatus;
    Tdr->TotalFaults++;
    if (g_FaultBackend.LogRecord != 0) {
        g_FaultBackend.LogRecord(g_FaultBackend.Ctx, R);
    }
    if (RecordOut != (UKE_FAULT_RECORD **)0) { *RecordOut = R; }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFaultGetRecord(UKE_TDR_CONTEXT *Tdr, uke_u32 Index, UKE_FAULT_RECORD *Out)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited ||
        Out == (UKE_FAULT_RECORD *)0 || Index >= Tdr->RecordCount) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *Out = Tdr->Records[Index];
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFaultGetCount(UKE_TDR_CONTEXT *Tdr, uke_u32 *CountOut)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited || CountOut == (uke_u32 *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *CountOut = Tdr->RecordCount;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrSetActive(UKE_TDR_CONTEXT *Tdr)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State != UKE_TDR_IDLE && Tdr->State != UKE_TDR_RECOVERED) {
        return UKE_STATUS_INVALID_STATE;
    }
    Tdr->State = UKE_TDR_ACTIVE;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrOnFault(UKE_TDR_CONTEXT *Tdr)
{
    const UKE_FAULT_RECORD *R;
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State != UKE_TDR_ACTIVE) { return UKE_STATUS_INVALID_STATE; }
    if (Tdr->RecordCount == 0) { return UKE_STATUS_INVALID_STATE; }
    R = &Tdr->Records[Tdr->RecordCount - 1];
    switch (R->Action) {
    case UKE_TDR_ACTION_RETRY:
        Tdr->RetryCount++;
        return UKE_STATUS_SUCCESS;   /* stays ACTIVE; caller retries */
    case UKE_TDR_ACTION_RESET_ENGINE:
    case UKE_TDR_ACTION_RESET_DEVICE:
        Tdr->PendingAction = R->Action;
        Tdr->State = UKE_TDR_HANG_DETECTED;
        return UKE_STATUS_SUCCESS;
    case UKE_TDR_ACTION_FAIL:
    default:
        Tdr->State = UKE_TDR_FAILED;
        Tdr->LastError = UKE_STATUS_HARDWARE_FAULT;
        return UKE_STATUS_HARDWARE_FAULT;
    }
}

uke_status UkeTdrBeginReset(UKE_TDR_CONTEXT *Tdr)
{
    uke_status St;
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State != UKE_TDR_HANG_DETECTED) { return UKE_STATUS_INVALID_STATE; }
    Tdr->State = UKE_TDR_PRE_RESET;
    St = g_FaultBackend.Quiesce(g_FaultBackend.Ctx);
    if (St != UKE_STATUS_SUCCESS) {
        Tdr->State = UKE_TDR_FAILED;
        Tdr->LastError = St;
        return St;
    }
    if (Tdr->PendingAction == UKE_TDR_ACTION_RESET_ENGINE) {
        St = g_FaultBackend.ResetEngine(g_FaultBackend.Ctx);
    } else if (Tdr->PendingAction == UKE_TDR_ACTION_RESET_DEVICE) {
        St = g_FaultBackend.ResetDevice(g_FaultBackend.Ctx);
    } else {
        St = UKE_STATUS_INVALID_STATE;
    }
    if (St != UKE_STATUS_SUCCESS) {
        Tdr->State = UKE_TDR_FAILED;
        Tdr->LastError = St;
        return St;
    }
    Tdr->ResetCount++;
    Tdr->Generation++;
    Tdr->State = UKE_TDR_RESET;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrRestart(UKE_TDR_CONTEXT *Tdr)
{
    uke_status St;
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State != UKE_TDR_RESET) { return UKE_STATUS_INVALID_STATE; }
    Tdr->State = UKE_TDR_RESTART;
    St = g_FaultBackend.Restart(g_FaultBackend.Ctx);
    if (St != UKE_STATUS_SUCCESS) {
        Tdr->State = UKE_TDR_FAILED;
        Tdr->LastError = St;
        return St;
    }
    Tdr->State = UKE_TDR_RECOVERED;
    Tdr->PendingAction = UKE_TDR_ACTION_NONE;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrAcknowledge(UKE_TDR_CONTEXT *Tdr)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State != UKE_TDR_RECOVERED) { return UKE_STATUS_INVALID_STATE; }
    Tdr->State = UKE_TDR_ACTIVE;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrAbort(UKE_TDR_CONTEXT *Tdr)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Tdr->State == UKE_TDR_FAILED || Tdr->State == UKE_TDR_IDLE) {
        return UKE_STATUS_INVALID_STATE;
    }
    Tdr->State = UKE_TDR_FAILED;
    if (Tdr->LastError == UKE_STATUS_SUCCESS) {
        Tdr->LastError = UKE_STATUS_HARDWARE_FAULT;
    }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeTdrGetState(UKE_TDR_CONTEXT *Tdr, UKE_TDR_STATE *State,
                          UKE_TDR_ACTION *PendingAction, uke_u32 *ResetCount,
                          uke_u32 *Generation, uke_status *LastError)
{
    if (Tdr == (UKE_TDR_CONTEXT *)0 || !Tdr->Inited) { return UKE_STATUS_INVALID_PARAMETER; }
    if (State != (UKE_TDR_STATE *)0) { *State = Tdr->State; }
    if (PendingAction != (UKE_TDR_ACTION *)0) { *PendingAction = Tdr->PendingAction; }
    if (ResetCount != (uke_u32 *)0) { *ResetCount = Tdr->ResetCount; }
    if (Generation != (uke_u32 *)0) { *Generation = Tdr->Generation; }
    if (LastError != (uke_status *)0) { *LastError = Tdr->LastError; }
    return UKE_STATUS_SUCCESS;
}
