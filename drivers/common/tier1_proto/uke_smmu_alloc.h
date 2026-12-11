// SPDX-License-Identifier: MIT
#pragma once

/*
 * Tier 1 freestanding QSMMUv500 (apps_smmu @ 0x15000000) Allocator (ADR-005, ADR-006).
 * Zero OS / WDK / CRT dependencies; 100% host-testable on x64 and ARM64.
 *
 * Enforces:
 *   - Hardware discovery of live SMR/S2CR/CBAR/CB_SCTLR state (protects Display CB 0 and
 *     any active pre-existing CB such as USB/Camera/Audio).
 *   - 7-invariant sharing validation before allowing two handles onto the same CB:
 *       (1) TransMode, (2) IOVA window disjointness (Stage-1 LPAE), (3) CbarAttr,
 *       (4) exact (Sid, SidMask), (5) MairAttr, (6) TlbDomain, (7) owner tracking.
 *   - Strict S2CR-before-SMR programming order.
 *   - EL2-safe teardown: CB_SCTLR=0 -> TLBIALL -> TLBSYNC -> S2CR=FAULT -> SMR=0 -> CBA2R=0.
 *   - EL2 CB reclamation: reclaims unused CBs (!usedByValidS2cr && SCTLR.M==0 && !quarantined).
 *   - Mandatory ADR-005 DMA Quarantine when DmaConfirmedStopped == 0 (S2CR=FAULT + TLBIALL+SYNC,
 *     CB locked out of reallocation with telemetry counters).
 */

#include "../tier0_hdr/uke_types.h"
#include "../tier0_hdr/uke_status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_SMMU_MAX_SMRS    128U
#define UKE_SMMU_MAX_CBS     128U
#define UKE_SMMU_MAX_HANDLES  64U
#define UKE_SMMU_INVALID_IDX 0xFFFFFFFFU

/* QSMMUv500 Global Register Space 0 / 1 offsets */
#define UKE_SMMU_GR0_IDR0    0x0020U
#define UKE_SMMU_GR0_IDR1    0x0024U
#define UKE_SMMU_GR0_SMR(n)  (0x0800U + ((n) * 4U))
#define UKE_SMMU_GR0_S2CR(n) (0x0C00U + ((n) * 4U))

/* GR1 starts at +PageSize (0x10000 on 64K-page QSMMUv500) */
#define UKE_SMMU_GR1_CBAR(c)  (0x0000U + ((c) * 4U))
#define UKE_SMMU_GR1_CBA2R(c) (0x0800U + ((c) * 4U))

/* Context Bank register offsets */
#define UKE_SMMU_CB_SCTLR     0x0000U
#define UKE_SMMU_CB_FSR       0x0058U
#define UKE_SMMU_CB_TLBIALL   0x0618U
#define UKE_SMMU_CB_TLBSYNC   0x07F0U
#define UKE_SMMU_CB_TLBSTATUS 0x07F4U

#define UKE_SMMU_SMR_VALID       (1U << 31)
#define UKE_SMMU_S2CR_TYPE_TRANS (0U << 16)
#define UKE_SMMU_S2CR_TYPE_FAULT (2U << 16)
#define UKE_SMMU_S2CR_TYPE_MASK  (3U << 16)
#define UKE_SMMU_S2CR_CBNDX_MASK 0xFFU
#define UKE_SMMU_CB_SCTLR_M      (1U << 0)

typedef enum _UKE_SMMU_ALLOC_MODE {
    UKE_SMMU_ALLOC_BYPASS_S1_OFF = 0,
    UKE_SMMU_ALLOC_STAGE1_LPAE   = 1
} UKE_SMMU_ALLOC_MODE;

typedef struct _UKE_SMMU_HW_OPS {
    void *Ctx;
    uke_u32 (*ReadGr0)(void *ctx, uke_u32 off);
    void    (*WriteGr0)(void *ctx, uke_u32 off, uke_u32 val);
    uke_u32 (*ReadGr1)(void *ctx, uke_u32 off);
    void    (*WriteGr1)(void *ctx, uke_u32 off, uke_u32 val);
    uke_u32 (*ReadCb)(void *ctx, uke_u32 cbIdx, uke_u32 off);
    void    (*WriteCb)(void *ctx, uke_u32 cbIdx, uke_u32 off, uke_u32 val);
    void    (*Barrier)(void *ctx);
} UKE_SMMU_HW_OPS;

typedef struct _UKE_SMMU_ALLOC_REQ {
    uke_u32             ClientId;
    uke_u16             Sid;
    uke_u16             SidMask;
    UKE_SMMU_ALLOC_MODE TransMode;
    uke_u64             IovaBase;
    uke_u64             IovaSize;
    uke_u32             CbarAttr;
    uke_u32             MairAttr;
    uke_u32             TlbDomain;
    uke_u8              AllowShare;
    uke_u8              PreferCbHint; /* 0xFF = auto */
    uke_u8              AllowReuseExisting; /* 1 to adopt pre-existing UEFI SMR/CB for same SID */
    uke_u8              Reserved;
} UKE_SMMU_ALLOC_REQ;

typedef struct _UKE_SMMU_HANDLE_REC {
    uke_u8              Active;
    uke_u8              Shared;
    uke_u16             Sid;
    uke_u16             SidMask;
    uke_u8              ExternalOwned; /* Adopted UEFI CB; never torn down */
    uke_u8              ExtraSmrCount;
    uke_u32             HandleId;
    uke_u32             ClientId;
    uke_u32             SmrIdx;
    uke_u32             ExtraSmrIdx[4];
    uke_u32             CbIdx;
    UKE_SMMU_ALLOC_MODE TransMode;
    uke_u64             IovaBase;
    uke_u64             IovaSize;
    uke_u32             CbarAttr;
    uke_u32             MairAttr;
    uke_u32             TlbDomain;
} UKE_SMMU_HANDLE_REC;

typedef struct _UKE_SMMU_ALLOC {
    UKE_SMMU_HW_OPS     Ops;
    uke_u32             NumSmrs;
    uke_u32             NumCbs;
    uke_u32             DisplayHandoffCb;
    uke_u32             NextHandleId;
    uke_u8              CbReservedHw[UKE_SMMU_MAX_CBS]; /* Boot/UEFI/external CBs */
    uke_u8              CbExternalOwned[UKE_SMMU_MAX_CBS]; /* Adopted UEFI CBs; never torn down */
    uke_u8              CbQuarantined[UKE_SMMU_MAX_CBS];
    uke_u8              CbRefCount[UKE_SMMU_MAX_CBS];
    uke_u8              SmrRefCount[UKE_SMMU_MAX_SMRS];
    UKE_SMMU_HANDLE_REC Handles[UKE_SMMU_MAX_HANDLES];
    uke_u32             ActiveHandleCount;
    uke_u32             QuarantinedRegions;
    uke_u64             QuarantinedBytes;
} UKE_SMMU_ALLOC;

UKE_STATUS UkeSmmuAllocInit(UKE_SMMU_ALLOC *alloc, const UKE_SMMU_HW_OPS *ops, uke_u32 displayCbIdx);

UKE_STATUS UkeSmmuAcquire(
    UKE_SMMU_ALLOC *alloc,
    const UKE_SMMU_ALLOC_REQ *req,
    uke_u32 *outHandleId,
    uke_u32 *outSmrIdx,
    uke_u32 *outCbIdx,
    uke_u8  *outShared
);

UKE_STATUS UkeSmmuBindExtraSid(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_u32 primaryHandleId,
    uke_u16 extraSid,
    uke_u16 extraSidMask,
    uke_u32 *outExtraSmrIdx
);

UKE_STATUS UkeSmmuRelease(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_u32 handleId,
    uke_bool dmaConfirmedStopped,
    uke_u64 quarantinedBytesIfUnstopped
);

UKE_STATUS UkeSmmuTlbiSync(UKE_SMMU_ALLOC *alloc, uke_u32 clientId, uke_u32 handleId);

/* Release all SMMU handles owned by a departing client (quarantines if unstopped). */
UKE_STATUS UkeSmmuReleaseClient(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_bool dmaConfirmedStopped
);

#ifdef __cplusplus
}
#endif
