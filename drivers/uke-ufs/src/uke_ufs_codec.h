// SPDX-License-Identifier: MIT
#pragma once

#include "uke_ufs_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _UKE_UFS_SG_FRAGMENT {
    uint64_t PhysAddr;
    uint32_t Length;
} UKE_UFS_SG_FRAGMENT;

typedef struct _UKE_UFS_DECODED_RESULT {
    uint8_t  Ocs;
    uint8_t  UpiuTransType;
    uint8_t  UpiuFlags;
    uint8_t  UpiuResponse;
    uint8_t  ScsiStatus;
    uint32_t ResidualCount;
    uint16_t SenseLength;
    uint8_t  SenseData[UFS_MAX_SENSE_BYTES];
} UKE_UFS_DECODED_RESULT;

typedef struct _UKE_UFS_UIC_ERRORS {
    uint32_t Uecpa;
    uint32_t Uecdl;
    uint32_t Uecn;
    uint32_t Uect;
    uint32_t Uecdme;
} UKE_UFS_UIC_ERRORS;

typedef enum _UKE_UFS_ERROR_CLASS {
    UkeUfsNoError,
    UkeUfsRecoverable,
    UkeUfsFatal
} UKE_UFS_ERROR_CLASS;

#define UFS_UIC_STORM_THRESHOLD 4u
#define UFS_UIC_WINDOW_100NS    10000000ull

typedef struct _UKE_UFS_UIC_WINDOW {
    uint64_t Start;
    uint32_t Count;
} UKE_UFS_UIC_WINDOW;

uint32_t UkeUfsRecordUicEvent(UKE_UFS_UIC_WINDOW* window, uint64_t now);
UKE_UFS_ERROR_CLASS UkeUfsClassifyRuntimeErrors(uint32_t status, uint32_t hcs,
                                              const UKE_UFS_UIC_ERRORS* uic, uint32_t eventCount);

#define UFS_RECOVERY_ATTEMPTS 3u

typedef struct _UKE_UFS_RECOVERY_STEP {
    uint8_t DisableAhit;
    uint8_t SkipHsInit;
} UKE_UFS_RECOVERY_STEP;

UKE_UFS_RECOVERY_STEP UkeUfsRecoveryStep(uint32_t attempt, uint32_t configuredSkipHs, uint8_t fallbackDisabled);
uint32_t UkeUfsRuntimeAhit(uint32_t cap, uint32_t idleMs, uint8_t dumpMode, uint8_t fallbackDisabled);
void UkeUfsLatchAhitFallback(uint8_t armed, uint8_t* fallbackDisabled, uint64_t* errorCount);
int UkeUfsTransferListHealthy(uint32_t hcs, uint32_t isVal, uint32_t ieVal, uint32_t utrlrsr);

int UkeUfsShouldEscalateReset(
    uint32_t hcs,
    uint32_t isVal,
    uint32_t ieVal,
    uint32_t utrlrsr,
    uint32_t activeMask,
    uint32_t dbrBeforeClear,
    uint32_t consecutiveTimeouts
);

typedef struct _UKE_UFS_CAPTURED_SRBS {
    void* Srbs[UFS_MAX_TRD_SLOTS];
    uint32_t Count;
} UKE_UFS_CAPTURED_SRBS;

void UkeUfsCaptureResetSlots(void* slots[UFS_MAX_TRD_SLOTS], volatile uint32_t* activeMask,
                             volatile uint8_t* internalBusy, UKE_UFS_CAPTURED_SRBS* captured);

void UkeUfsEncodeUtrd(
    UKE_UFSHCI_UTRD* utrd,
    uint64_t ucdPhysAddr,
    uint32_t dataDirection,
    uint16_t respOffsetBytes,
    uint16_t respLenBytes,
    uint16_t prdtOffsetBytes,
    uint16_t prdtEntries
);

void UkeUfsEncodeNopOut(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag
);

void UkeUfsEncodeQueryFlagIndexed(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t isWrite,
    uint8_t opcode,
    uint8_t idn,
    uint8_t index
);

void UkeUfsEncodeQueryFlag(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t isWrite,
    uint8_t opcode,
    uint8_t idn
);

int UkeUfsParseWriteBoosterConfig(
    const uint8_t* devDesc,
    uint32_t devDescLen,
    const uint8_t* unitDesc,
    uint32_t unitDescLen,
    uint8_t targetLun,
    uint8_t* outWbType,
    uint8_t* outWbIndex,
    uint32_t* outAllocUnits
);

uint32_t UkeUfsEncodeUtriacr(uint32_t count, uint32_t timeout);

void UkeUfsEncodeQueryDesc(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t idn,
    uint8_t index,
    uint16_t length
);

void UkeUfsEncodeQueryWriteAttr(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t idn,
    uint32_t value
);

uint64_t UkeUfsParseUnitLogicalBlockCount(const uint8_t* unitDesc, uint32_t unitDescLen);

int UkeUfsIsGptMetadataRangeAllowed(
    uint8_t lun,
    uint64_t startLba,
    uint32_t blockCount,
    uint64_t lunTotalBlocks
);

/* Strictly read-only RPMB helpers (WLUN 0xC4, blocks all write/program-key opcodes) */
int UkeUfsRpmbIsReadOnlyFrame(const uint8_t* frame512);
void UkeUfsRpmbBuildSecOutCdb(uint8_t cdb12[12], uint32_t xferBytes);
void UkeUfsRpmbBuildSecInCdb(uint8_t cdb12[12], uint32_t xferBytes);
uint32_t UkeUfsRpmbCalcNumSectors(uint8_t specVerHi, const uint8_t* unitDesc, uint32_t unitDescLen);

void UkeUfsEncodeCommand(
    UKE_UFS_UCD_SLOT* slot,
    uint8_t taskTag,
    uint8_t lun,
    uint32_t dataDirection,
    uint32_t dataTransferLength,
    const uint8_t* cdb,
    uint8_t cdbLength
);

void UkeUfsEncodeTmRequest(
    UKE_UFSHCI_UTMRD* utmrd,
    uint8_t taskTag,
    uint8_t lun,
    uint8_t tmFunc,
    uint8_t targetTaskTag
);

void UkeUfsDecodeTmResponse(
    const UKE_UFSHCI_UTMRD* utmrd,
    uint8_t* outOcs,
    uint8_t* outSvcResp
);

uint16_t UkeUfsAppendPrdtSegment(
    UKE_UFSHCI_PRDT_ENTRY* prdt,
    uint16_t maxEntries,
    uint16_t currentCount,
    uint64_t physAddr,
    uint32_t length
);

uint16_t UkeUfsEncodePrdtFromFragments(
    UKE_UFSHCI_PRDT_ENTRY* prdt,
    uint16_t maxEntries,
    const UKE_UFS_SG_FRAGMENT* fragments,
    uint32_t fragmentCount,
    uint32_t* outTotalBytes
);

/*
 * Parse Storport HwStorFindAdapter ArgumentString for boot/dump/hiber tokens
 * ("dump=1", "dump=2", "hiber=1", "markdump=1", case-insensitive).
 * Returns 0 if normal mode, or non-zero dump mode (1=crash, 2=hiber, 3=mark).
 */
typedef struct _UKE_UFS_CONFIG {
    uint32_t HighSpeedGearMode;    /* 1..5 (default 3; 5 is opt-in, clamped by PA_MAXRXHSGEAR with step-down fallback) */
    uint32_t HSSeries;             /* 1=Rate-A, 2=Rate-B (default 2) */
    uint32_t NumLanes;             /* 1 or 2 (default 2) */
    uint32_t ReadOnlyMode;         /* 1=reject write commands with DATA_PROTECT, 0=windowed R/W */
    uint32_t SkipHsInit;           /* 1=stay in pre-negotiated PWM mode for debugging */
    uint32_t TimeoutMs;            /* Command/UIC polling timeout during init */
    uint32_t WriteAllowLun;        /* Pad 7 Windows user LUN (0) */
    uint32_t WriteAllowStartLba;   /* Inclusive start LBA for diagnostic write window (4 KiB blocks) */
    uint32_t WriteAllowEndLba;     /* Inclusive end LBA for diagnostic write window */
    uint32_t AutoHibern8IdleMs;    /* 0 disables the controller idle timer */
    uint32_t InterruptAggrCount;   /* 0 disables UTRIACR (default); 1..31 completions */
    uint32_t InterruptAggrTimeout; /* 0..255 ticks (40 us each) */
    uint32_t WriteBoosterEnable;   /* 0 disables WriteBooster (default); 1 enables when ReadOnlyMode=0 */
} UKE_UFS_CONFIG;

#define UKE_UFS_DUMP_DATA_MAGIC   0x44534655u /* 'UFSD' */
#define UKE_UFS_DUMP_DATA_VERSION 3u

typedef struct _UKE_UFS_DUMP_PRIVATE_DATA {
    uint32_t          Magic;
    uint32_t          Version;
    uint32_t          Size;
    UKE_UFS_CONFIG Config;
} UKE_UFS_DUMP_PRIVATE_DATA;

int UkeUfsCopyDumpConfig(const UKE_UFS_DUMP_PRIVATE_DATA* data, UKE_UFS_CONFIG* config);

uint8_t UkeUfsParseDumpArgumentString(const char* argString);

void UkeUfsDecodeResponse(
    const UKE_UFSHCI_UTRD* utrd,
    const UKE_UFS_UCD_SLOT* slot,
    UKE_UFS_DECODED_RESULT* outResult
);

uint32_t UkeUfsEncodeAhit(uint32_t cap, uint32_t idleMs);
int UkeUfsDmaRangeValid(uint64_t address, uint32_t length, uint32_t cap);
int UkeUfsUnitHasWriteGeometry(const uint8_t* desc, uint32_t length, uint64_t endLba);
int UkeUfsWriteWindowValid(uint32_t readOnlyMode, uint32_t lun, uint64_t start, uint64_t end);
int UkeUfsValidateWriteTransfer(const uint8_t* cdb, uint8_t length, uint32_t bytes, uint32_t direction);
uint32_t UkeUfsBuildDumpRwChunk(const uint8_t* cdb, uint8_t length, uint32_t totalBytes,
                                uint32_t offset, uint32_t direction, uint8_t* chunkCdb);
int UkeUfsIsSafeNonWriteCommand(uint8_t opcode);
int UkeUfsIsWriteCommand(uint8_t cdbOpcode);

int UkeUfsIsWriteAllowed(
    uint8_t readOnlyMode,
    uint8_t lun,
    const uint8_t* cdb,
    uint8_t cdbLength,
    uint8_t allowLun,
    uint64_t allowStartLba,
    uint64_t allowEndLba
);

int UkeUfsIsUnmapPayloadAllowed(
    uint8_t readOnlyMode,
    uint8_t lun,
    const uint8_t* cdb,
    uint8_t cdbLength,
    const uint8_t* payload,
    uint32_t payloadLen,
    uint8_t allowLun,
    uint64_t allowStartLba,
    uint64_t allowEndLba
);

#ifdef __cplusplus
}
#endif
