// SPDX-License-Identifier: MIT
#pragma once

/*
 * Pure-C SM7675 shared hardware protocol helpers for uke-soc-arb.sys:
 *   - AOP CmdDb (0x81C60000, 128 KiB) parser
 *   - APPS RSC v3 drv-2 (0x17A20000) synchronous AMC TCS 3/4 engine
 *   - AOSS QMP mailbox (0x0C300000) + IPCC (0x00406000) handshake & JSON TX
 *   - TCSR HW Spinlock 3 (0x01F43000) lock/unlock
 *
 * Zero OS/WDK dependencies; compiled into both uke_soc_arb.sys and x64 host tests.
 */

#include "../../common/tier0_hdr/uke_types.h"
#include "../../common/tier0_hdr/uke_status.h"
#include "../../common/tier1_proto/uke_rpmh_agg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_ARB_CMDDB_PHYS     0x81C60000ULL
#define UKE_ARB_CMDDB_SIZE     0x00020000U
#define UKE_ARB_RSC_PHYS       0x17A20000ULL
#define UKE_ARB_RSC_SIZE       0x00010000U
#define UKE_ARB_SMMU_PHYS      0x15000000ULL
#define UKE_ARB_SMMU_GR_SIZE   0x00002000U /* GR0 + GR1 only; NEVER map full 1 MiB covering TZ/HYP CBs! */
#define UKE_ARB_GCC_VOTE_PHYS  0x00152000ULL
#define UKE_ARB_GCC_VOTE_SIZE  0x00001000U
#define UKE_ARB_QMP_PHYS       0x0C300000ULL
#define UKE_ARB_QMP_SIZE       0x00001000U
#define UKE_ARB_IPCC_PHYS      0x00406000ULL
#define UKE_ARB_IPCC_SIZE      0x00001000U
#define UKE_ARB_TCSR3_PHYS     0x01F43000ULL
#define UKE_ARB_TCSR3_SIZE     0x00001000U

#define UKE_ARB_CMDDB_MAGIC       0x0C0330DBU
#define UKE_ARB_CMDDB_HDR_SIZE    0x0090U
#define UKE_ARB_CMDDB_SLV_ARC     3U
#define UKE_ARB_CMDDB_SLV_VRM     4U
#define UKE_ARB_CMDDB_SLV_BCM     5U

#define UKE_ARB_RSC_DRV_ID        0x0000U
#define UKE_ARB_RSC_TCS_BASE      0x0D00U
#define UKE_ARB_RSC_TCS_STRIDE    0x02A0U
#define UKE_ARB_RSC_IRQ_STATUS    0x0D04U
#define UKE_ARB_RSC_IRQ_CLEAR     0x0D08U
#define UKE_ARB_RSC_TCS_WAIT      0x0020U
#define UKE_ARB_RSC_TCS_CTRL      0x0024U
#define UKE_ARB_RSC_TCS_STATUS    0x0028U
#define UKE_ARB_RSC_TCS_CMD_EN    0x002CU
#define UKE_ARB_RSC_CMD_STRIDE    0x0018U
#define UKE_ARB_RSC_CMD_MSGID     0x0034U
#define UKE_ARB_RSC_CMD_ADDR      0x0038U
#define UKE_ARB_RSC_CMD_DATA      0x003CU
#define UKE_ARB_RSC_AMC_EN        (1U << 16)
#define UKE_ARB_RSC_AMC_TRIG      (1U << 24)
#define UKE_ARB_RSC_IDLE_BIT      (1U << 0)
#define UKE_ARB_RSC_MSGID_WR_RESP 0x00010108U
#define UKE_ARB_RSC_MSGID_WRITE   0x00010008U
#define UKE_ARB_RSC_TCS_COMMANDS  16U

/* Pad 7 stock DTB, apps_rsc_drv2/channel@0: sleep 0..2, active 3..4,
 * wake 5..6. Start with one unused slot from each non-AMC group. */
#define UKE_ARB_RSC_SLEEP_TCS     0U
#define UKE_ARB_RSC_WAKE_TCS      5U

#define UKE_ARB_QMP_MAGIC         0x4D41494CU
#define UKE_ARB_QMP_CONNECTED     0x0000FFFFU
#define UKE_ARB_QMP_MSG_BYTES     64U
#define UKE_ARB_IPCC_SEND_ID      0x000CU

#define UKE_ARB_TCSR_HOST_APPS    1U

typedef struct _UKE_ARB_CMDDB_ENTRY {
    uke_u32 Addr;
    uke_u32 SlvId;
    uke_u32 AuxLen;
    uke_u8  AuxData[64];
} UKE_ARB_CMDDB_ENTRY;

typedef struct _UKE_ARB_MMIO_OPS {
    void *Ctx;
    uke_u32 (*Read32)(void *ctx, uke_u32 off);
    void    (*Write32)(void *ctx, uke_u32 off, uke_u32 val);
    void    (*DelayUs)(void *ctx, uke_u32 us);
    void    (*Barrier)(void *ctx);
} UKE_ARB_MMIO_OPS;

/* Parse AOP CmdDb in memory (read-only). */
UKE_STATUS UkeArbCmdDbLookupRaw(
    const volatile uke_u8 *cmdDbBase,
    uke_u32 cmdDbSize,
    const char *name,
    UKE_ARB_CMDDB_ENTRY *outEntry
);

/* Bind all SM7675 VRM / ARC / BCM entries from CmdDb into UKE_RPMH_AGG. */
void UkeArbCmdDbBindAll(
    const volatile uke_u8 *cmdDbBase,
    uke_u32 cmdDbSize,
    UKE_RPMH_AGG *agg,
    uke_u32 *outVrmCount,
    uke_u32 *outArcCount,
    uke_u32 *outBcmCount
);

/* Execute a 1..16 command synchronous AMC batch on APPS RSC v3 TCS 3 or 4. */
UKE_STATUS UkeArbRscEmitBatch(
    const UKE_ARB_MMIO_OPS *rscOps,
    const UKE_RPMH_CMD *cmds,
    uke_u32 count,
    uke_u32 timeoutUs
);

typedef struct _UKE_ARB_SLEEP_TCS {
    uke_u32 SleepMask;
    uke_u32 WakeMask;
} UKE_ARB_SLEEP_TCS;

/* Both functions require the caller's RSC serialization lock. */
UKE_STATUS UkeArbRscProgramSleepSet(
    const UKE_ARB_MMIO_OPS *ops, UKE_ARB_SLEEP_TCS *set,
    const UKE_RPMH_CMD *sleep, const UKE_RPMH_CMD *wake, uke_u32 count);
UKE_STATUS UkeArbRscClearSleepSet(const UKE_ARB_MMIO_OPS *ops, UKE_ARB_SLEEP_TCS *set);

/* Mirror confirmed always-on ARC votes for initial TCS bring-up. */
uke_u32 UkeArbBuildRetainedVotes(const UKE_RPMH_AGG *agg, UKE_RPMH_CMD cmds[UKE_RPMH_MAX_ARC_RAILS]);

/* Ensure AOSS QMP channel is open and send a <= 64 B JSON command with AOP IPCC kick. */
UKE_STATUS UkeArbQmpSendJson(
    const UKE_ARB_MMIO_OPS *qmpOps,
    const UKE_ARB_MMIO_OPS *ipccOps,
    const char *jsonMsg,
    uke_u32 jsonLen,
    uke_u32 timeoutUs
);

/* Acquire / release TCSR HW Spinlock 3 (APPS host ID = 1) with bounded spin timeout. */
UKE_STATUS UkeArbTcsr3AcquireHw(const UKE_ARB_MMIO_OPS *tcsrOps, uke_u32 timeoutUs);
void       UkeArbTcsr3ReleaseHw(const UKE_ARB_MMIO_OPS *tcsrOps);

#ifdef __cplusplus
}
#endif
