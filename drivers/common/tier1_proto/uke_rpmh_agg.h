// SPDX-License-Identifier: MIT
#pragma once

/*
 * Tier 1 freestanding SM7675 Typed RPMh Aggregator (ADR-004).
 * Zero OS / WDK / CRT dependencies; 100% host-testable on x64 and ARM64.
 *
 * Enforces:
 *   - Typed per-PMIC-class VRM mode allowlists (rejects Linux DT enums 0/1/2/5/6 on LDO/SMPS).
 *   - Mode-less VRM enforcement (smpb1, smpb3, smpe3 reject HasMode=1).
 *   - AlwaysOnProxy protection (smpb2, bobb1, ldoc3, ldob2, ldob4, smpb1, smpb3, smpe3 NEVER EN=0).
 *   - Strict VRM ordering: Power-ON = [MV, (MODE), EN=1]; Power-OFF = [EN=0, MV=0].
 *   - ARC MAX(hlvl, AlwaysOnFloor) and BCM component-wise MAX(vote_x), MAX(vote_y).
 *   - Per-client lifecycle tracking with atomic UnregisterClient unwind and partial failure rollback.
 */

#include "../tier0_hdr/uke_types.h"
#include "../tier0_hdr/uke_status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_RPMH_MAX_CLIENTS   24U
#define UKE_RPMH_MAX_VRM_RAILS 12U
#define UKE_RPMH_MAX_ARC_RAILS  7U
#define UKE_RPMH_MAX_BCM_NODES  7U

#define UKE_RPMH_VRM_OFF_VOLTAGE 0x00U
#define UKE_RPMH_VRM_OFF_ENABLE  0x04U
#define UKE_RPMH_VRM_OFF_MODE    0x08U

typedef enum _UKE_PMIC_CLASS {
    UKE_PMIC_CLASS_LDO    = 0, /* Valid HW modes: {3=RET, 4=LPM, 7=HPM/NPM} */
    UKE_PMIC_CLASS_FTSMPS = 1, /* Valid HW modes: {3=RET, 4=PFM, 6=AUTO, 7=PWM/HPM} */
    UKE_PMIC_CLASS_HFSMPS = 2, /* Valid HW modes: {3=RET, 4=PFM, 6=AUTO, 7=PWM/HPM} */
    UKE_PMIC_CLASS_BOB    = 3  /* Valid HW modes: {2=PASS/PMIC4_AUTO, 4=PFM, 6=AUTO, 7=PWM} */
} UKE_PMIC_CLASS;

typedef struct _UKE_RPMH_VRM_SPEC {
    const char    *Name;
    UKE_PMIC_CLASS PmicClass;
    uke_u32        MinMv;
    uke_u32        MaxMv;
    uke_u8         SupportsMode;
    uke_u8         AlwaysOnProxy;
    uke_u16        Reserved;
} UKE_RPMH_VRM_SPEC;

typedef struct _UKE_RPMH_ARC_SPEC {
    const char *Name;
    uke_u32     AlwaysOnFloorVlvl;
    uke_u32     ActiveFloorVlvl;
} UKE_RPMH_ARC_SPEC;

typedef struct _UKE_RPMH_BCM_SPEC {
    const char *Name;
} UKE_RPMH_BCM_SPEC;

typedef struct _UKE_RPMH_CMD {
    uke_u32 Addr;
    uke_u32 Data;
} UKE_RPMH_CMD;

/* Hardware emission callback table supplied by kernel arbiter or host test mock. */
typedef struct _UKE_RPMH_HW_OPS {
    void *Ctx;
    /* Emit an ordered batch of 1..4 AMC commands atomically on serialized RSC TCS. */
    UKE_STATUS (*EmitBatch)(void *ctx, const UKE_RPMH_CMD *cmds, uke_u32 count);
} UKE_RPMH_HW_OPS;

typedef struct _UKE_RPMH_CLIENT_VRM_VOTE {
    uke_u32 VoltageMv;
    uke_u8  HasMode;
    uke_u8  Mode;
    uke_u8  Enabled;
    uke_u8  Active;
} UKE_RPMH_CLIENT_VRM_VOTE;

typedef struct _UKE_RPMH_CLIENT_BCM_VOTE {
    uke_u32 VoteX;
    uke_u32 VoteY;
    uke_u8  Active;
    uke_u8  Reserved[3];
} UKE_RPMH_CLIENT_BCM_VOTE;

typedef struct _UKE_RPMH_VRM_STATE {
    uke_u32                  CmdDbAddr;
    uke_u8                   Resolved;
    uke_u8                   HwEnabled;
    uke_u8                   HwMode;
    uke_u8                   Reserved;
    uke_u32                  HwVoltageMv;
    UKE_RPMH_CLIENT_VRM_VOTE Votes[UKE_RPMH_MAX_CLIENTS];
} UKE_RPMH_VRM_STATE;

typedef struct _UKE_RPMH_ARC_STATE {
    uke_u32 CmdDbAddr;
    uke_u8  Resolved;
    uke_u8  Reserved[3];
    uke_u32 HwVlvl;
    uke_u32 HwHlvl;
    uke_u32 AuxLevelCount;
    uke_u16 AuxVlvlLut[16];
    uke_u32 ClientVlvl[UKE_RPMH_MAX_CLIENTS];
} UKE_RPMH_ARC_STATE;

typedef struct _UKE_RPMH_BCM_STATE {
    uke_u32                  CmdDbAddr;
    uke_u8                   Resolved;
    uke_u8                   Reserved[3];
    uke_u32                  HwVoteX;
    uke_u32                  HwVoteY;
    UKE_RPMH_CLIENT_BCM_VOTE Votes[UKE_RPMH_MAX_CLIENTS];
} UKE_RPMH_BCM_STATE;

typedef struct _UKE_RPMH_AGG {
    UKE_RPMH_HW_OPS    Ops;
    uke_u8             ClientUsed[UKE_RPMH_MAX_CLIENTS];
    UKE_RPMH_VRM_STATE Vrm[UKE_RPMH_MAX_VRM_RAILS];
    UKE_RPMH_ARC_STATE Arc[UKE_RPMH_MAX_ARC_RAILS];
    UKE_RPMH_BCM_STATE Bcm[UKE_RPMH_MAX_BCM_NODES];
    uke_u32            VrmVoteOps;
    uke_u32            ArcVoteOps;
    uke_u32            BcmVoteOps;
} UKE_RPMH_AGG;

/* Read-only static SM7675 tables */
const UKE_RPMH_VRM_SPEC *UkeRpmhGetVrmSpec(uke_u32 idx);
const UKE_RPMH_ARC_SPEC *UkeRpmhGetArcSpec(uke_u32 idx);
const UKE_RPMH_BCM_SPEC *UkeRpmhGetBcmSpec(uke_u32 idx);

/* Lifecycle */
UKE_STATUS UkeRpmhInit(UKE_RPMH_AGG *agg, const UKE_RPMH_HW_OPS *ops);

/* CmdDb address registration (called during arbiter BringUp from live CmdDb) */
UKE_STATUS UkeRpmhBindVrmAddr(UKE_RPMH_AGG *agg, const char *name, uke_u32 cmdDbAddr);
UKE_STATUS UkeRpmhBindArcAddr(
    UKE_RPMH_AGG *agg,
    const char *name,
    uke_u32 cmdDbAddr,
    const uke_u16 *vlvlLut,
    uke_u32 lutCount
);
UKE_STATUS UkeRpmhBindBcmAddr(UKE_RPMH_AGG *agg, const char *name, uke_u32 cmdDbAddr);

/* Client management (clientId in 0..UKE_RPMH_MAX_CLIENTS-1) */
UKE_STATUS UkeRpmhRegisterClient(UKE_RPMH_AGG *agg, uke_u32 *outClientId);
UKE_STATUS UkeRpmhUnregisterClient(UKE_RPMH_AGG *agg, uke_u32 clientId);

/* Mode validation helper */
uke_bool UkeRpmhIsValidMode(UKE_PMIC_CLASS pmicClass, uke_u8 hwMode);

/* Reverse CmdDbAddr lookup for existing callers passing resolved CmdDb addresses */
const char *UkeRpmhFindVrmNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr);
const char *UkeRpmhFindArcNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr);
const char *UkeRpmhFindBcmNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr);

/* Typed voting APIs */
UKE_STATUS UkeRpmhVoteVrm(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *railName,
    uke_u32 voltageMv,
    uke_u8 hasMode,
    uke_u8 hwMode,
    uke_u8 enable
);

UKE_STATUS UkeRpmhVoteArc(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *arcName,
    uke_u32 minVlvl
);

UKE_STATUS UkeRpmhVoteArcHlvl(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *arcName,
    uke_u32 minHlvl
);

UKE_STATUS UkeRpmhVoteBcm(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *bcmName,
    uke_u32 voteX,
    uke_u32 voteY
);

/* Replay all active VRM, ARC, and BCM votes to hardware (e.g., after S4 D3cold -> D0). */
UKE_STATUS UkeRpmhReplay(UKE_RPMH_AGG *agg);

#ifdef __cplusplus
}
#endif
