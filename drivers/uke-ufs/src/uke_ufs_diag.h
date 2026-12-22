// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

/* Read-only SRB_IO_CONTROL payload, little endian. Copy out of the unaligned
 * payload before reading the 64-bit counters. All offsets are in bytes. */
#define UKE_UFS_DIAG_SIGNATURE "UKEDIAG0"
#define UKE_UFS_DIAG_CTL_READ  1u
#define UKE_UFS_DIAG_MAGIC     0x30474455u /* 'UDG0' */
#define UKE_UFS_DIAG_VERSION   2u

typedef struct _UKE_UFS_RUNTIME_DIAG {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Size;
    uint32_t AdapterReady;
    uint32_t InReset;
    uint32_t ControllerStopped;
    uint32_t RecoveryPending;
    uint32_t AhitActive;
    uint32_t AhitFallbackDisabled;
    uint32_t ActiveSlotMask;
    uint32_t CurrentHcs;
    uint32_t CurrentIs;
    uint32_t CurrentIe;
    uint32_t CurrentAhit;
    uint32_t CurrentUtrldbr;
    uint32_t Reserved;

    uint64_t SubmitCount;
    uint64_t CompleteCount;
    uint64_t BusyCount;
    uint64_t IrqCount;
    uint64_t UicRecoverableCount;
    uint64_t UicFatalCount;
    uint64_t FatalErrCount;
    uint64_t UtpesCount;
    uint64_t AbortCount;
    uint64_t LunResetCount;
    uint64_t BusResetCount;
    uint64_t DpcRecoveryCount;
    uint64_t RecoverySuccessCount;
    uint64_t RecoveryFailCount;
    uint64_t AhitErrorCount;

    uint32_t LastFatalIs;
    uint32_t LastUecpa;
    uint32_t LastUecdl;
    uint32_t LastUecn;
    uint32_t LastUect;
    uint32_t LastUecdme;
    uint32_t LastFatalHcs;
    uint32_t LastFatalDbr;

    uint64_t TimeoutEscalationCount;
    uint64_t MissedIrqCount;
    uint32_t LastTimeoutHcs;
    uint32_t LastTimeoutIs;
    uint32_t LastTimeoutIe;
    uint32_t LastTimeoutUtrlrsr;
    uint32_t LastTimeoutDbr;
    uint32_t LastTimeoutActiveMask;
} UKE_UFS_RUNTIME_DIAG;
