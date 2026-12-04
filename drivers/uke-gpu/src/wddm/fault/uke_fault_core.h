/* SPDX-License-Identifier: MIT */
/*
 * uke_fault_core.h - Stage 7-C4: GPU Fault capture/classification and TDR
 * state machine (host-testable, no real hardware actions).
 *
 * Design: 7c-design/gpu-fault-tdr-design.md
 *   - fault is recorded before any action;
 *   - classification is explicit (unknown/unsafe -> escalate, never retry);
 *   - TDR transitions are explicit and illegal transitions are rejected;
 *   - hardware reset/restart is delegated to backend callbacks.
 */
#ifndef UKE_FAULT_CORE_H
#define UKE_FAULT_CORE_H

#include "uke_fault_platform.h"

#define UKE_FAULT_RECORDS_MAX 8u

typedef enum _UKE_FAULT_TYPE {
    UKE_FAULT_SMMU_TRANSLATION = 0,
    UKE_FAULT_SMMU_PERMISSION,
    UKE_FAULT_CP_HW,
    UKE_FAULT_RB,
    UKE_FAULT_HANG,
    UKE_FAULT_TIMEOUT,
    UKE_FAULT_DUMMY_PARITY,
    UKE_FAULT_TYPE_MAX
} UKE_FAULT_TYPE;

typedef enum _UKE_TDR_ACTION {
    UKE_TDR_ACTION_NONE = 0,
    UKE_TDR_ACTION_RETRY,
    UKE_TDR_ACTION_RESET_ENGINE,
    UKE_TDR_ACTION_RESET_DEVICE,
    UKE_TDR_ACTION_FAIL
} UKE_TDR_ACTION;

typedef enum _UKE_TDR_STATE {
    UKE_TDR_IDLE = 0,
    UKE_TDR_ACTIVE,
    UKE_TDR_HANG_DETECTED,
    UKE_TDR_PRE_RESET,
    UKE_TDR_RESET,
    UKE_TDR_RESTART,
    UKE_TDR_RECOVERED,
    UKE_TDR_FAILED
} UKE_TDR_STATE;

typedef struct _UKE_FAULT_RECORD {
    uke_u64 Timestamp;
    UKE_FAULT_TYPE Type;
    UKE_TDR_ACTION Action;
    uke_u32 ContextId;
    uke_u64 FaultAddress;
    uke_u32 FenceValue;
    uke_u32 SubmissionId;
    uke_u32 Fsr;
    uke_u32 Gfsr;
    uke_u32 CpStatus;
    uke_u32 RbbmStatus;
    uke_u8  Retryable;
} UKE_FAULT_RECORD;

typedef struct _UKE_FAULT_BACKEND {
    void *Ctx;
    uke_u64 (*Tick)(void *Ctx);
    uke_status (*Quiesce)(void *Ctx);       /* stop submissions / wait in-flight */
    uke_status (*ResetEngine)(void *Ctx);
    uke_status (*ResetDevice)(void *Ctx);
    uke_status (*Restart)(void *Ctx);       /* rebuild ring/CP/SMMU state */
    void (*LogRecord)(void *Ctx, const UKE_FAULT_RECORD *Record);
} UKE_FAULT_BACKEND;

typedef struct _UKE_TDR_CONTEXT {
    UKE_TDR_STATE State;
    UKE_TDR_ACTION PendingAction;
    uke_u32 ResetCount;
    uke_u32 Generation;
    uke_u32 RetryCount;
    uke_status LastError;
    UKE_FAULT_RECORD Records[UKE_FAULT_RECORDS_MAX];
    uke_u32 RecordCount;
    uke_u32 TotalFaults;
    uke_u8 Inited;
} UKE_TDR_CONTEXT;

typedef struct _UKE_FAULT_CLASS {
    UKE_TDR_ACTION Action;
    uke_u8 Retryable;
} UKE_FAULT_CLASS;

/* System */
uke_status UkeFaultCoreInit(UKE_TDR_CONTEXT *Tdr, const UKE_FAULT_BACKEND *Backend);
uke_status UkeFaultClassifyType(UKE_FAULT_TYPE Type, UKE_FAULT_CLASS *OutClass);

/* Fault recording (records first, never acts on hardware) */
uke_status UkeFaultRecord(UKE_TDR_CONTEXT *Tdr, UKE_FAULT_TYPE Type, uke_u32 ContextId,
                          uke_u64 FaultAddress, uke_u32 FenceValue, uke_u32 SubmissionId,
                          uke_u32 Fsr, uke_u32 Gfsr, uke_u32 CpStatus, uke_u32 RbbmStatus,
                          UKE_FAULT_RECORD **RecordOut);
uke_status UkeFaultGetRecord(UKE_TDR_CONTEXT *Tdr, uke_u32 Index, UKE_FAULT_RECORD *Out);
uke_status UkeFaultGetCount(UKE_TDR_CONTEXT *Tdr, uke_u32 *CountOut);

/* TDR state machine */
uke_status UkeTdrSetActive(UKE_TDR_CONTEXT *Tdr);
uke_status UkeTdrOnFault(UKE_TDR_CONTEXT *Tdr);
uke_status UkeTdrBeginReset(UKE_TDR_CONTEXT *Tdr);
uke_status UkeTdrRestart(UKE_TDR_CONTEXT *Tdr);
uke_status UkeTdrAcknowledge(UKE_TDR_CONTEXT *Tdr);   /* RECOVERED -> ACTIVE */
uke_status UkeTdrAbort(UKE_TDR_CONTEXT *Tdr);
uke_status UkeTdrGetState(UKE_TDR_CONTEXT *Tdr, UKE_TDR_STATE *State,
                          UKE_TDR_ACTION *PendingAction, uke_u32 *ResetCount,
                          uke_u32 *Generation, uke_status *LastError);

#endif /* UKE_FAULT_CORE_H */
