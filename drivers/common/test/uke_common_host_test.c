// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "../tier0_hdr/uke_types.h"
#include "../tier0_hdr/uke_status.h"
#include "../tier0_hdr/uke_barrier.h"
#include "../tier0_hdr/uke_endian.h"
#include "../tier0_hdr/uke_buf.h"
#include "../tier0_hdr/uke_dma_quarantine.h"
#include "../tier1_proto/uke_rpmh_agg.h"
#include "../tier1_proto/uke_smmu_alloc.h"
#include "../tier1_proto/uke_clk_agg.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

/* ==================== Mock RPMh HW ==================== */
typedef struct _MOCK_RPMH {
    UKE_RPMH_CMD Log[128];
    uke_u32      LogCount;
    uke_u32      BatchCount;
    uke_bool     FailNext;
} MOCK_RPMH;

static UKE_STATUS MockRpmhEmit(void *ctx, const UKE_RPMH_CMD *cmds, uke_u32 count)
{
    MOCK_RPMH *m = (MOCK_RPMH *)ctx;
    uke_u32 i;
    if (m->FailNext) {
        m->FailNext = UKE_FALSE;
        return UKE_STATUS_HW_FAULT;
    }
    m->BatchCount++;
    for (i = 0U; i < count && m->LogCount < 128U; ++i) {
        m->Log[m->LogCount++] = cmds[i];
    }
    return UKE_STATUS_OK;
}

static void TestTier0(void)
{
    uke_u8 buf[8];
    uke_u8 copy[8];

    UkeWriteLe32(buf, 0x12345678U);
    UkeWriteLe16(buf + 4, 0xABCDU);
    CHECK(UkeReadLe32(buf) == 0x12345678U, "Tier0 LE32 roundtrip");
    CHECK(UkeReadLe16(buf + 4) == 0xABCDU, "Tier0 LE16 roundtrip");
    CHECK(UkeReadBe32(buf) == 0x78563412U, "Tier0 BE32 byte swap");

    UkeBufCopy(copy, buf, 6);
    CHECK(copy[0] == 0x78U && copy[5] == 0xABU, "Tier0 UkeBufCopy");
    UkeBufZero(copy, 8);
    CHECK(copy[0] == 0U && copy[5] == 0U, "Tier0 UkeBufZero");
    CHECK(UkeAsciiEq("smpb2", "smpb2") == UKE_TRUE, "Tier0 UkeAsciiEq match");
    CHECK(UkeAsciiEq("smpb2", "smpb3") == UKE_FALSE, "Tier0 UkeAsciiEq mismatch");
    UkeDmbSy();
    UkeDsbSy();
    UkeIsb();
    CHECK(UkeStatusOk(UKE_STATUS_OK) == UKE_TRUE, "Tier0 UkeStatusOk");
}

static void TestRpmhAggregator(void)
{
    MOCK_RPMH hw;
    UKE_RPMH_HW_OPS ops;
    UKE_RPMH_AGG agg;
    uke_u32 cWifi = 0, cBt = 0, cAud = 0, cCam = 0;
    const uke_u16 arcLut[4] = { 0x0000U, 0x0040U, 0x0080U, 0x0100U };

    memset(&hw, 0, sizeof(hw));
    ops.Ctx = &hw;
    ops.EmitBatch = MockRpmhEmit;
    CHECK(UkeRpmhInit(&agg, &ops) == UKE_STATUS_OK, "RPMh init");

    CHECK(UkeRpmhBindVrmAddr(&agg, "smpb2", 0x30100U) == UKE_STATUS_OK, "Bind smpb2");
    CHECK(UkeRpmhBindVrmAddr(&agg, "smpb3", 0x30200U) == UKE_STATUS_OK, "Bind smpb3");
    CHECK(UkeRpmhBindVrmAddr(&agg, "ldob7", 0x30300U) == UKE_STATUS_OK, "Bind ldob7");
    CHECK(UkeRpmhBindVrmAddr(&agg, "bobb1", 0x30400U) == UKE_STATUS_OK, "Bind bobb1");
    CHECK(UkeRpmhBindArcAddr(&agg, "xo.lvl", 0x31000U, arcLut, 4U) == UKE_STATUS_OK, "Bind xo.lvl");
    CHECK(UkeRpmhBindArcAddr(&agg, "mmcx.lvl", 0x31100U, arcLut, 4U) == UKE_STATUS_OK, "Bind mmcx.lvl");
    CHECK(UkeRpmhBindBcmAddr(&agg, "MM0", 0x32000U) == UKE_STATUS_OK, "Bind MM0");

    CHECK(UkeRpmhRegisterClient(&agg, &cWifi) == UKE_STATUS_OK, "Reg Wi-Fi");
    CHECK(UkeRpmhRegisterClient(&agg, &cBt) == UKE_STATUS_OK, "Reg BT");
    CHECK(UkeRpmhRegisterClient(&agg, &cAud) == UKE_STATUS_OK, "Reg Audio");
    CHECK(UkeRpmhRegisterClient(&agg, &cCam) == UKE_STATUS_OK, "Reg Camera");

    /* Typed mode allowlist checks (ADR-004) */
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "smpb2", 1256U, 1U, 1U, 1U) == UKE_STATUS_INVALID_PARAM,
          "Reject invalid DT enum smpb2 mode=1");
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "ldob7", 1800U, 1U, 2U, 1U) == UKE_STATUS_INVALID_PARAM,
          "Reject invalid LDO mode=2");
    CHECK(UkeRpmhVoteVrm(&agg, cWifi, "smpb3", 968U, 1U, 7U, 1U) == UKE_STATUS_INVALID_PARAM,
          "Reject mode vote on mode-less smpb3");
    CHECK(UkeRpmhVoteVrm(&agg, cWifi, "smpb2", 500U, 1U, 7U, 1U) == UKE_STATUS_OUT_OF_RANGE,
          "Reject out-of-range voltage");
    CHECK(UkeRpmhVoteVrm(&agg, cCam, "bobb1", 3296U, 1U, 2U, 1U) == UKE_STATUS_OK,
          "Preserve bobb1 mode=2 pending G-RPMH-BOB");

    /* Strict Power-ON order: [MV, MODE, EN=1] */
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "ldob7", 1800U, 1U, 4U, 1U) == UKE_STATUS_OK, "BT ldob7 LPM");
    CHECK(hw.LogCount == 3U &&
          hw.Log[0].Addr == 0x30300U && hw.Log[0].Data == 1800U &&
          hw.Log[1].Addr == 0x30308U && hw.Log[1].Data == 4U &&
          hw.Log[2].Addr == 0x30304U && hw.Log[2].Data == 1U,
          "VRM Power-ON emits MV -> MODE -> EN=1");

    /* Audio votes ldob7 HPM (7): MAX(4, 7) -> 7 */
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cAud, "ldob7", 1800U, 1U, 7U, 1U) == UKE_STATUS_OK, "Audio ldob7 HPM");
    CHECK(hw.Log[1].Data == 7U, "LDO mode aggregates MAX(4, 7) == 7");

    /* BT unvotes ldob7: Audio still active -> stays ON at mode 7 */
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "ldob7", 0U, 0U, 0U, 0U) == UKE_STATUS_OK, "BT unvotes ldob7");
    CHECK(hw.Log[2].Addr == 0x30304U && hw.Log[2].Data == 1U, "ldob7 stays ON while Audio holds vote");

    /* Audio unvotes ldob7: non-proxy refcount hits 0 -> Power-OFF [EN=0, MV=0] */
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cAud, "ldob7", 0U, 0U, 0U, 0U) == UKE_STATUS_OK, "Audio unvotes ldob7");
    CHECK(hw.LogCount == 2U &&
          hw.Log[0].Addr == 0x30304U && hw.Log[0].Data == 0U &&
          hw.Log[1].Addr == 0x30300U && hw.Log[1].Data == 0U,
          "Non-proxy VRM Power-OFF emits EN=0 -> MV=0");

    /* Shared smpb3 MAX(968, 984) == 984 + AlwaysOnProxy NEVER EN=0 */
    CHECK(UkeRpmhVoteVrm(&agg, cWifi, "smpb3", 968U, 0U, 0U, 1U) == UKE_STATUS_OK, "Wi-Fi smpb3 968");
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "smpb3", 984U, 0U, 0U, 1U) == UKE_STATUS_OK, "BT smpb3 984");
    CHECK(hw.LogCount == 2U && hw.Log[0].Data == 984U && hw.Log[1].Data == 1U, "smpb3 aggregates MAX=984");

    CHECK(UkeRpmhVoteVrm(&agg, cWifi, "smpb2", 1256U, 1U, 7U, 1U) == UKE_STATUS_OK, "Wi-Fi smpb2 ON");
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteVrm(&agg, cWifi, "smpb2", 0U, 0U, 0U, 0U) == UKE_STATUS_OK, "Wi-Fi smpb2 unvote");
    CHECK(hw.LogCount == 0U, "AlwaysOnProxy smpb2 NEVER emits EN=0");

    /* Partial HW emit failure rollback keeps previous state intact */
    hw.FailNext = UKE_TRUE;
    CHECK(UkeRpmhVoteVrm(&agg, cBt, "ldob7", 1800U, 1U, 7U, 1U) == UKE_STATUS_HW_FAULT, "Simulated HW fault");
    CHECK(agg.Vrm[7].Votes[cBt].Active == 0U, "Failed vote rolled back cleanly");

    /* ARC floors: xo.lvl AlwaysOnFloor=0x80 (hlvl 2), mmcx.lvl active floor=0x100 (hlvl 3) */
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteArc(&agg, cWifi, "xo.lvl", 0x0040U) == UKE_STATUS_OK, "xo.lvl below floor");
    CHECK(hw.Log[0].Data == 2U, "xo.lvl clamped to AlwaysOnFloor 0x80 (hlvl 2)");
    CHECK(UkeRpmhVoteArc(&agg, cCam, "mmcx.lvl", 0x0100U) == UKE_STATUS_OK, "mmcx.lvl active");
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteArc(&agg, cCam, "mmcx.lvl", 0U) == UKE_STATUS_OK, "mmcx.lvl drop request");
    CHECK(hw.Log[0].Data == 0U, "last mmcx vote collapses");
    CHECK(UkeRpmhBindArcAddr(&agg, "mxc.lvl", 0x31200U, arcLut, 4U) == UKE_STATUS_OK, "bind mxc");
    for (uke_u32 i = 3U; i <= 4U; ++i) {
        const char *name = UkeRpmhGetArcSpec(i)->Name;
        CHECK(UkeRpmhVoteArc(&agg, cCam, name, 0x40U) == UKE_STATUS_OK &&
              agg.Arc[i].HwHlvl == 3U, "NOM while multimedia client active");
        CHECK(UkeRpmhVoteArc(&agg, cAud, name, 0x80U) == UKE_STATUS_OK, "second client");
        CHECK(UkeRpmhVoteArc(&agg, cCam, name, 0U) == UKE_STATUS_OK &&
              agg.Arc[i].HwVlvl == 0x100U, "remaining client retains NOM");
        hw.FailNext = UKE_TRUE;
        CHECK(UkeRpmhVoteArc(&agg, cAud, name, 0U) == UKE_STATUS_HW_FAULT &&
              agg.Arc[i].ClientVlvl[cAud] == 0x80U && agg.Arc[i].HwHlvl == 3U, "failed release retained");
    }
    CHECK(UkeRpmhUnregisterClient(&agg, cAud) == UKE_STATUS_OK &&
          !agg.Arc[3].HwHlvl && !agg.Arc[4].HwHlvl, "unregister retires both NOM floors");

    /* BCM component-wise MAX(x), MAX(y) */
    CHECK(UkeRpmhVoteBcm(&agg, cCam, "MM0", 100U, 50U) == UKE_STATUS_OK, "MM0 client1");
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteBcm(&agg, cWifi, "MM0", 40U, 200U) == UKE_STATUS_OK, "MM0 client2");
    CHECK(hw.Log[0].Data == ((1U << 30) | (1U << 29) | (100U << 14) | 200U), "BCM component-wise MAX(x,y)");
    CHECK(UkeRpmhBindBcmAddr(&agg, "MC4", 0x50058U) == UKE_STATUS_OK, "Bind MC4");
    CHECK(UkeRpmhVoteBcm(&agg, cWifi, "MC4", 0U, 16091U) == UKE_STATUS_OK, "MC4 vote");
    CHECK(UkeRpmhFindBcmNameByAddr(&agg, 0x50058U) != NULL &&
          strcmp(UkeRpmhFindBcmNameByAddr(&agg, 0x50058U), "MC4") == 0, "FindBcmNameByAddr MC4");

    /* Reverse address lookup + direct hlvl ARC vote (used by Vote*ByAddr arbiter methods) */
    CHECK(UkeRpmhFindVrmNameByAddr(&agg, 0x30200U) != NULL &&
          strcmp(UkeRpmhFindVrmNameByAddr(&agg, 0x30200U), "smpb3") == 0, "FindVrmNameByAddr smpb3");
    CHECK(UkeRpmhFindArcNameByAddr(&agg, 0x31000U) != NULL &&
          strcmp(UkeRpmhFindArcNameByAddr(&agg, 0x31000U), "xo.lvl") == 0, "FindArcNameByAddr xo.lvl");
    CHECK(UkeRpmhFindBcmNameByAddr(&agg, 0x32000U) != NULL &&
          strcmp(UkeRpmhFindBcmNameByAddr(&agg, 0x32000U), "MM0") == 0, "FindBcmNameByAddr MM0");
    CHECK(UkeRpmhFindVrmNameByAddr(&agg, 0x99990U) == NULL, "FindVrmNameByAddr miss returns NULL");
    hw.LogCount = 0U;
    CHECK(UkeRpmhVoteArcHlvl(&agg, cWifi, "xo.lvl", 3U) == UKE_STATUS_OK, "VoteArcHlvl xo.lvl hlvl=3");
    CHECK(hw.LogCount == 1U && hw.Log[0].Data == 3U, "VoteArcHlvl emitted hlvl 3");

    /* Abnormal client unregister unwinds without breaking other clients */
    CHECK(UkeRpmhUnregisterClient(&agg, cBt) == UKE_STATUS_OK, "Unregister BT");
    CHECK(UkeRpmhUnregisterClient(&agg, cWifi) == UKE_STATUS_OK, "Unregister Wi-Fi");
}

/* ==================== Mock QSMMUv500 ==================== */
typedef struct _MOCK_SMMU {
    uke_u32 Gr0[0x1000];
    uke_u32 Gr1[0x1000];
    uke_u32 Cb[128][0x400];
    uke_u32 WriteSeq[64];
    uke_u32 WriteSeqCnt;
    UKE_STATUS MapStatus;
} MOCK_SMMU;

static uke_u32 MockReadGr0(void *ctx, uke_u32 off) { return ((MOCK_SMMU *)ctx)->Gr0[off / 4U]; }
static void MockWriteGr0(void *ctx, uke_u32 off, uke_u32 val)
{
    MOCK_SMMU *m = (MOCK_SMMU *)ctx;
    m->Gr0[off / 4U] = val;
    if (m->WriteSeqCnt < 64U) {
        m->WriteSeq[m->WriteSeqCnt++] = 0x10000000U | off;
    }
}
static uke_u32 MockReadGr1(void *ctx, uke_u32 off) { return ((MOCK_SMMU *)ctx)->Gr1[off / 4U]; }
static void MockWriteGr1(void *ctx, uke_u32 off, uke_u32 val)
{
    MOCK_SMMU *m = (MOCK_SMMU *)ctx;
    m->Gr1[off / 4U] = val;
    if (m->WriteSeqCnt < 64U) {
        m->WriteSeq[m->WriteSeqCnt++] = 0x20000000U | off;
    }
}
static UKE_STATUS MockMapCb(void *ctx, uke_u32 cb)
{
    (void)cb;
    return ((MOCK_SMMU *)ctx)->MapStatus;
}
static uke_u32 MockReadCb(void *ctx, uke_u32 cb, uke_u32 off) { return ((MOCK_SMMU *)ctx)->Cb[cb][off / 4U]; }
static void MockWriteCb(void *ctx, uke_u32 cb, uke_u32 off, uke_u32 val)
{
    MOCK_SMMU *m = (MOCK_SMMU *)ctx;
    m->Cb[cb][off / 4U] = val;
    if (m->WriteSeqCnt < 64U) {
        m->WriteSeq[m->WriteSeqCnt++] = 0x30000000U | off;
    }
}
static void MockBarrier(void *ctx) { (void)ctx; }

static void TestSmmuAllocator(void)
{
    static MOCK_SMMU hw;
    UKE_SMMU_HW_OPS ops;
    UKE_SMMU_ALLOC alloc;
    UKE_SMMU_ALLOC_REQ req;
    uke_u32 h1 = 0, h2 = 0, h3 = 0, smr1 = 0, smr2 = 0, smr3 = 0, cb1 = 0, cb2 = 0, cb3 = 0;
    uke_u8 sh1 = 0, sh2 = 0, sh3 = 0;
    uke_u32 i;
    int s2crPos = -1, smrPos = -1;

    memset(&hw, 0, sizeof(hw));
    hw.Gr0[UKE_SMMU_GR0_IDR0 / 4U] = 16U; /* 16 SMRs */
    hw.Gr0[UKE_SMMU_GR0_IDR1 / 4U] = 8U;  /* 8 CBs */
    /* Pre-existing active external S1-OFF bypass CB 3 (like Camera CB 70 with SCTLR.M == 0!) */
    hw.Gr0[UKE_SMMU_GR0_SMR(0) / 4U] = UKE_SMMU_SMR_VALID | 0x1800U;
    hw.Gr0[UKE_SMMU_GR0_S2CR(0) / 4U] = UKE_SMMU_S2CR_TYPE_TRANS | 3U;
    hw.Cb[3][UKE_SMMU_CB_SCTLR / 4U] = 0U;
    /* Simulate EL2 sticky non-zero CBAR on CB 1,2,4,5,6,7 to verify EL2 reclamation! */
    for (i = 1U; i < 8U; ++i) {
        hw.Gr1[UKE_SMMU_GR1_CBAR(i) / 4U] = 0x00010000U;
    }

    ops.Ctx = &hw;
    ops.ReadGr0 = MockReadGr0;
    ops.WriteGr0 = MockWriteGr0;
    ops.ReadGr1 = MockReadGr1;
    ops.WriteGr1 = MockWriteGr1;
    ops.MapCb = MockMapCb;
    ops.ReadCb = MockReadCb;
    ops.WriteCb = MockWriteCb;
    ops.Barrier = MockBarrier;

    CHECK(UkeSmmuAllocInit(&alloc, &ops, 0U) == UKE_STATUS_OK, "SMMU init");
    CHECK(alloc.CbReservedHw[0] == 1U, "Display CB 0 protected");

    /* Acquire with hint=3 must NOT steal CB 3; should reclaim free sticky CB 1 */
    memset(&req, 0, sizeof(req));
    req.ClientId = 1U;
    req.Sid = 0x0080U;
    req.SidMask = 0x0000U;
    req.TransMode = UKE_SMMU_ALLOC_STAGE1_LPAE;
    req.IovaBase = 0x10000000ULL;
    req.IovaSize = 0x01000000ULL;
    req.CbarAttr = 0x00010000U;
    req.MairAttr = 0xFFU;
    req.TlbDomain = 1U;
    req.AllowShare = 1U;
    req.PreferCbHint = 3U;

    hw.WriteSeqCnt = 0U;
    hw.MapStatus = UKE_STATUS_NO_RESOURCES;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h1, &smr1, &cb1, &sh1) == UKE_STATUS_NO_RESOURCES,
          "Failed CB mapping is reported before hardware programming");
    CHECK(hw.WriteSeqCnt == 0U && alloc.ActiveHandleCount == 0U, "No partial grant after mapping failure");
    hw.MapStatus = UKE_STATUS_OK;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h1, &smr1, &cb1, &sh1) == UKE_STATUS_OK, "Acquire h1");
    CHECK(cb1 != 0U && cb1 != 3U && sh1 == 0U, "CB 0 & CB 3 untouched; EL2 sticky CB reclaimed");
    for (i = 0U; i < hw.WriteSeqCnt; ++i) {
        if (hw.WriteSeq[i] == (0x10000000U | UKE_SMMU_GR0_S2CR(smr1))) s2crPos = (int)i;
        if (hw.WriteSeq[i] == (0x10000000U | UKE_SMMU_GR0_SMR(smr1)))  smrPos  = (int)i;
    }
    CHECK(s2crPos >= 0 && smrPos > s2crPos, "S2CR written strictly BEFORE SMR");

    /* 7-invariant sharing: overlapping IOVA must be REJECTED */
    req.ClientId = 2U;
    req.IovaBase = 0x10800000ULL;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_INCOMPATIBLE,
          "Reject overlapping IOVA share");

    /* Mismatched MAIR must be REJECTED */
    req.IovaBase = 0x20000000ULL;
    req.MairAttr = 0x44U;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_INCOMPATIBLE,
          "Reject mismatched MAIR share");

    /* All 7 invariants matching + disjoint IOVA -> shares CB cleanly */
    req.MairAttr = 0xFFU;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_OK, "Compatible share OK");
    CHECK(sh2 == 1U && cb2 == cb1 && smr2 == smr1, "Shared handle joined same CB/SMR");

    /* Clean release of h2 leaves h1 active; then unstopped release of h1 QUARANTINES CB (ADR-005)! */
    CHECK(UkeSmmuRelease(&alloc, 2U, h2, UKE_TRUE, 0U) == UKE_STATUS_OK, "Clean release h2");
    CHECK(alloc.CbRefCount[cb1] == 1U, "CB still refcounted by h1");
    CHECK(UkeSmmuRelease(&alloc, 1U, h1, UKE_FALSE, 4096U * 16U) == UKE_STATUS_QUARANTINED,
          "Unstopped DMA triggers ADR-005 quarantine");
    CHECK(alloc.CbQuarantined[cb1] == 1U && alloc.QuarantinedRegions == 1U &&
          alloc.QuarantinedBytes == 65536ULL, "Quarantine telemetry recorded");
    CHECK((hw.Gr0[UKE_SMMU_GR0_S2CR(smr1) / 4U] & UKE_SMMU_S2CR_TYPE_MASK) == UKE_SMMU_S2CR_TYPE_FAULT,
          "Quarantine forced S2CR=FAULT");

    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_QUARANTINED,
          "Quarantined SID cannot move to a new CB");
    req.SidMask = 1U;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_QUARANTINED,
          "A wildcard cannot overlap a quarantined SID");
    req.SidMask = 0U;
    hw.Gr0[UKE_SMMU_GR0_SMR(smr1) / 4U] = 0U;
    CHECK(UkeSmmuReplay(&alloc) == UKE_STATUS_OK, "S4 after quarantine");
    CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_QUARANTINED,
          "S4 loss of live SMR cannot erase quarantine");

    /* Subsequent acquire must NOT reuse quarantined CB cb1 */
    req.ClientId = 3U;
    req.Sid = 0x0081U;
    req.PreferCbHint = (uke_u8)cb1;
    CHECK(UkeSmmuAcquire(&alloc, &req, &h3, &smr3, &cb3, &sh3) == UKE_STATUS_OK, "Acquire h3");
    CHECK(cb3 != cb1, "Quarantined CB never reallocated");

    /* Multi-SID binding onto h3 (ADSP/Audio/WPSS pattern) */
    {
        uke_u32 extraSmr = 0U;
        CHECK(smr3 != smr1, "S4 does not free a quarantined SMR slot");
        CHECK(UkeSmmuBindExtraSid(&alloc, 3U, h3, 0x0080U, 0U, &extraSmr) == UKE_STATUS_QUARANTINED,
              "An extra binding cannot bypass quarantine");
        CHECK(UkeSmmuBindExtraSid(&alloc, 3U, h3, 0x0082U, 0x0000U, &extraSmr) == UKE_STATUS_OK,
              "BindExtraSid 0x0082 onto h3");
        CHECK(extraSmr != smr3 &&
              (hw.Gr0[UKE_SMMU_GR0_SMR(extraSmr) / 4U] & UKE_SMMU_SMR_VALID) != 0U &&
              (hw.Gr0[UKE_SMMU_GR0_S2CR(extraSmr) / 4U] & 0xFFU) == cb3,
              "Extra SMR points to same CB");
        {
            uke_u32 alias = 0U;
            CHECK(UkeSmmuBindExtraSid(&alloc, 3U, h3, 0x0082U, 0U, &alias) == UKE_STATUS_OK &&
                  alias == extraSmr && alloc.SmrRefCount[extraSmr] == 1U, "Repeated binding is idempotent");
            req.AllowReuseExisting = 1U;
            req.Sid = 0x0082U;
            CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_BUSY,
                  "Driver-owned secondary match cannot be adopted as firmware-owned");
            req.AllowReuseExisting = 0U;
            req.Sid = 0x0081U;
        }
        CHECK(UkeSmmuRelease(&alloc, 3U, h3, UKE_TRUE, 0U) == UKE_STATUS_OK, "Clean EL2 teardown h3 + extra");
        CHECK(hw.Gr0[UKE_SMMU_GR0_SMR(smr3) / 4U] == 0U &&
              hw.Gr0[UKE_SMMU_GR0_SMR(extraSmr) / 4U] == 0U &&
              hw.Gr1[UKE_SMMU_GR1_CBA2R(cb3) / 4U] == 0U,
              "EL2 teardown cleared primary SMR, extra SMR, and CBA2R");
    }

    /* AllowReuseExisting adopts pre-existing UEFI bypass SMR/CB (USB-PHY pattern) without mutating HW */
    {
        UKE_SMMU_ALLOC_REQ usbReq;
        uke_u32 hUsb = 0U, smrUsb = 0U, cbUsb = 0U;
        uke_u8 shUsb = 0U;
        memset(&usbReq, 0, sizeof(usbReq));
        usbReq.ClientId = 4U;
        usbReq.Sid = 0x1800U;
        usbReq.TransMode = UKE_SMMU_ALLOC_BYPASS_S1_OFF;
        usbReq.AllowReuseExisting = 1U;
        hw.WriteSeqCnt = 0U;
        CHECK(UkeSmmuAcquire(&alloc, &usbReq, &hUsb, &smrUsb, &cbUsb, &shUsb) == UKE_STATUS_OK,
              "AllowReuseExisting adopts pre-existing UEFI SMR/CB");
        CHECK(UkeSmmuTlbiSync(&alloc, 4U, hUsb) == UKE_STATUS_ACCESS_DENIED,
              "No invalidation of an externally owned bank");
        CHECK(smrUsb == 0U && cbUsb == 3U && hw.WriteSeqCnt == 0U,
              "Adopted UEFI SMR 0 / CB 3 with zero HW mutations");
        {
            uke_u32 alias = 0U;
            CHECK(UkeSmmuBindExtraSid(&alloc, 4U, hUsb, usbReq.Sid, 0U, &alias) == UKE_STATUS_OK &&
                  alias == smrUsb && alloc.SmrRefCount[smrUsb] == 1U,
                  "Adopted primary cannot be removed by an extra SID release");
        }
        CHECK(UkeSmmuRelease(&alloc, 4U, hUsb, UKE_TRUE, 0U) == UKE_STATUS_OK,
              "Release adopted UEFI handle cleanly");
        CHECK(UkeSmmuAcquire(&alloc, &usbReq, &hUsb, &smrUsb, &cbUsb, &shUsb) == UKE_STATUS_OK,
              "Readopt a clean firmware-owned route");
        CHECK(UkeSmmuRelease(&alloc, 4U, hUsb, UKE_FALSE, 256ULL) == UKE_STATUS_QUARANTINED,
              "Unstopped DMA on an adopted route cannot be reported clean");
        CHECK(hw.WriteSeqCnt == 0U && alloc.CbQuarantined[3U] && alloc.QuarantinedBytes == 65792ULL,
              "Quarantine preserves firmware-owned primary registers and accounts memory");
        CHECK(UkeSmmuAcquire(&alloc, &usbReq, &hUsb, &smrUsb, &cbUsb, &shUsb) == UKE_STATUS_QUARANTINED,
              "Adopted route remains unavailable");
    }

    {
        uke_u32 extra = 0U;
        req.Sid = 0x0090U;
        CHECK(UkeSmmuAcquire(&alloc, &req, &h3, &smr3, &cb3, &sh3) == UKE_STATUS_OK, "Acquire for timeout");
        CHECK(UkeSmmuBindExtraSid(&alloc, 3U, h3, 0x0092U, 1U, &extra) == UKE_STATUS_OK,
              "Attach a masked extra SID");
        hw.Cb[cb3][UKE_SMMU_CB_TLBSTATUS / 4U] = 1U;
        CHECK(UkeSmmuTlbiSync(&alloc, 3U, h3) == UKE_STATUS_TIMEOUT, "Busy TLB reported to caller");
        CHECK(UkeSmmuReleaseClient(&alloc, 3U, UKE_TRUE) == UKE_STATUS_TIMEOUT,
              "Unregister propagates a failed TLB sync");
        CHECK(alloc.CbQuarantined[cb3] && hw.Gr0[UKE_SMMU_GR0_S2CR(smr3) / 4U] == UKE_SMMU_S2CR_TYPE_FAULT,
              "A stale TLB prevents reusing the CB");
        CHECK(hw.Gr1[UKE_SMMU_GR1_CBA2R(cb3) / 4U] != 0U, "No clean teardown after a TLB timeout");
        req.Sid = 0x0093U;
        CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_QUARANTINED,
              "Quarantined masked extra SID is reserved too");
    }

    {
        req.Sid = 0x0094U;
        CHECK(UkeSmmuAcquire(&alloc, &req, &h3, &smr3, &cb3, &sh3) == UKE_STATUS_OK, "Shared quarantine primary");
        req.ClientId = 2U;
        req.IovaBase = 0x30000000ULL;
        CHECK(UkeSmmuAcquire(&alloc, &req, &h2, &smr2, &cb2, &sh2) == UKE_STATUS_OK, "Shared quarantine peer");
        CHECK(UkeSmmuRelease(&alloc, 3U, h3, UKE_FALSE, 256ULL) == UKE_STATUS_QUARANTINED,
              "Unconfirmed peer quarantines the bank");
        CHECK(hw.Gr0[UKE_SMMU_GR0_S2CR(smr3) / 4U] == cb3, "Keep the live peer route");
        CHECK(UkeSmmuRelease(&alloc, 2U, h2, UKE_TRUE, 0ULL) == UKE_STATUS_OK,
              "Last peer can close normally");
        CHECK(hw.Gr0[UKE_SMMU_GR0_S2CR(smr3) / 4U] == UKE_SMMU_S2CR_TYPE_FAULT,
              "Last peer must close the quarantined route");
    }
}

/* ==================== Mock GCC Clock Aggregator ==================== */
typedef struct _MOCK_CLK {
    uke_u32 Regs[UKE_CLK_VOTE_REGS];
} MOCK_CLK;

static uke_u32 MockClkRead(void *ctx, uke_u32 r) { return ((MOCK_CLK *)ctx)->Regs[r]; }
static void MockClkWrite(void *ctx, uke_u32 r, uke_u32 v) { ((MOCK_CLK *)ctx)->Regs[r] = v; }

static void TestClkAggregator(void)
{
    MOCK_CLK hw;
    UKE_CLK_HW_OPS ops;
    UKE_CLK_AGG agg;

    hw.Regs[0] = 0x80000001U; /* Pre-existing UEFI boot bits */
    hw.Regs[1] = 0x00000004U;
    hw.Regs[2] = 0x00000001U;
    ops.Ctx = &hw;
    ops.ReadReg = MockClkRead;
    ops.WriteReg = MockClkWrite;

    CHECK(UkeClkAggInit(&agg, &ops) == UKE_STATUS_OK, "Clk init");
    CHECK(UkeClkAggVote(&agg, 0U, 1U, 0x00000080U, UKE_TRUE) == UKE_STATUS_OK, "Client0 vote bit7");
    CHECK(UkeClkAggVote(&agg, 1U, 1U, 0x00000080U, UKE_TRUE) == UKE_STATUS_OK, "Client1 vote bit7");
    CHECK(hw.Regs[1] == 0x00000084U, "Bit7 set while preserving UEFI bit2");

    CHECK(UkeClkAggVote(&agg, 0U, 1U, 0x00000080U, UKE_FALSE) == UKE_STATUS_OK, "Client0 unvote bit7");
    CHECK(hw.Regs[1] == 0x00000084U, "Bit7 stays set while Client1 holds vote");

    CHECK(UkeClkAggUnregisterClient(&agg, 1U) == UKE_STATUS_OK, "Client1 unregister");
    CHECK(hw.Regs[1] == 0x00000004U, "Bit7 cleared after last client; UEFI bit2 preserved");

    /* BootMask floor: voting & unregistering a bit that was already set at boot must NEVER clear it. */
    CHECK(UkeClkAggVote(&agg, 0U, 0U, 0x00000011U, UKE_TRUE) == UKE_STATUS_OK, "Client0 vote boot bit0 + new bit4");
    CHECK(hw.Regs[0] == 0x80000011U, "Bit4 set alongside existing UEFI boot bit0");
    CHECK(UkeClkAggUnregisterClient(&agg, 0U) == UKE_STATUS_OK, "Client0 unregister overlapping boot bit");
    CHECK(hw.Regs[0] == 0x80000001U, "Bit4 cleared while UEFI boot bit0 preserved");
}

static uke_u32 g_qRelCount = 0U;
static uke_u64 g_qRelBytes = 0ULL;

static void MockQuarantineRelease(uke_u64 va, uke_u64 pa, uke_u64 sz, uke_u32 tag, void *ctx)
{
    (void)va;
    (void)pa;
    (void)tag;
    (void)ctx;
    g_qRelCount++;
    g_qRelBytes += sz;
}

static void TestDmaQuarantine(void)
{
    UKE_DMA_QUARANTINE_LEDGER q;
    UkeDmaQuarantineInit(&q, 1024U * 1024U);
    CHECK(q.QuarantinedRegions == 0U && q.Degraded == UKE_FALSE, "Quarantine init clean");

    CHECK(UkeDmaQuarantineAdd(&q, 0xFFFF0000ULL, 0x80000000ULL, 256U * 1024U, 1000ULL,
                              UKE_DMA_Q_REASON_STOP_TIMEOUT, 1U) == UKE_STATUS_QUARANTINED,
          "Quarantine region 1");
    CHECK(q.QuarantinedRegions == 1U && q.QuarantinedBytes == 256U * 1024U && q.Degraded == UKE_FALSE,
          "Quarantine accounting 1");
    CHECK(UkeDmaQuarantineOldestAgeMs(&q, 1550ULL) == 550ULL, "OldestAgeMs accurate");

    CHECK(UkeDmaQuarantineAdd(&q, 0xFFFF1000ULL, 0x80100000ULL, 800U * 1024U, 1200ULL,
                              UKE_DMA_Q_REASON_SURPRISE_REMOVE, 2U) == UKE_STATUS_QUARANTINED,
          "Quarantine region 2 triggers cap");
    CHECK(q.QuarantinedRegions == 2U && q.Degraded == UKE_TRUE, "Cap triggers degraded flag");

    g_qRelCount = 0U;
    g_qRelBytes = 0ULL;
    CHECK(UkeDmaQuarantineReclaimAll(&q, MockQuarantineRelease, NULL) == 2U, "ReclaimAll frees 2 regions");
    CHECK(g_qRelCount == 2U && g_qRelBytes == (256U + 800U) * 1024ULL, "Release callback got exact bytes");
    CHECK(q.QuarantinedRegions == 0U && q.QuarantinedBytes == 0ULL && q.Degraded == UKE_FALSE,
          "Reclaim clears degraded flag");
}

int main(void)
{
    TestTier0();
    TestRpmhAggregator();
    TestSmmuAllocator();
    TestClkAggregator();
    TestDmaQuarantine();
    printf("UKE_COMMON_HOST_TEST=%s (pass=%d fail=%d)\n",
           (g_fail == 0) ? "PASS" : "FAIL", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
