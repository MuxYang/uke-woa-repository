// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "../src/uke_soc_arb_hw.h"
#include "../../common/tier0_hdr/uke_endian.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

static void TestCmdDbParsing(void)
{
    static uke_u8 db[4096];
    UKE_ARB_CMDDB_ENTRY ent;
    UKE_RPMH_AGG agg;
    UKE_RPMH_HW_OPS ops;
    uke_u32 vrmCnt = 0, arcCnt = 0, bcmCnt = 0;

    memset(db, 0, sizeof(db));
    UkeWriteLe32(db + 0, 1U);
    UkeWriteLe32(db + 4, UKE_ARB_CMDDB_MAGIC);

    /* Slave 0: VRM (4), hdrOffset=0, dataOffset=0x200, cnt=1 ("smpb2" @ 0x30100) */
    UkeWriteLe16(db + 0x08 + 0, UKE_ARB_CMDDB_SLV_VRM);
    UkeWriteLe16(db + 0x08 + 2, 0x0000U);
    UkeWriteLe16(db + 0x08 + 4, 0x0200U);
    UkeWriteLe16(db + 0x08 + 6, 1U);
    memcpy(db + UKE_ARB_CMDDB_HDR_SIZE + 0x00, "smpb2", 5);
    UkeWriteLe32(db + UKE_ARB_CMDDB_HDR_SIZE + 0x10, 0x30100U);

    /* Slave 1: ARC (3), hdrOffset=0x18, dataOffset=0x220, cnt=1 ("xo.lvl" @ 0x31000, 3 levels) */
    UkeWriteLe16(db + 0x18 + 0, UKE_ARB_CMDDB_SLV_ARC);
    UkeWriteLe16(db + 0x18 + 2, 0x0018U);
    UkeWriteLe16(db + 0x18 + 4, 0x0220U);
    UkeWriteLe16(db + 0x18 + 6, 1U);
    memcpy(db + UKE_ARB_CMDDB_HDR_SIZE + 0x18, "xo.lvl", 6);
    UkeWriteLe32(db + UKE_ARB_CMDDB_HDR_SIZE + 0x18 + 0x10, 0x31000U);
    UkeWriteLe16(db + UKE_ARB_CMDDB_HDR_SIZE + 0x18 + 0x14, 6U);
    UkeWriteLe16(db + UKE_ARB_CMDDB_HDR_SIZE + 0x18 + 0x16, 0x0000U);
    UkeWriteLe16(db + UKE_ARB_CMDDB_HDR_SIZE + 0x220 + 0, 0x0000U);
    UkeWriteLe16(db + UKE_ARB_CMDDB_HDR_SIZE + 0x220 + 2, 0x0040U);
    UkeWriteLe16(db + UKE_ARB_CMDDB_HDR_SIZE + 0x220 + 4, 0x0080U);

    /* Slave 2: BCM (5), hdrOffset=0x30, dataOffset=0x240, cnt=1 ("MM0" @ 0x32000) */
    UkeWriteLe16(db + 0x28 + 0, UKE_ARB_CMDDB_SLV_BCM);
    UkeWriteLe16(db + 0x28 + 2, 0x0030U);
    UkeWriteLe16(db + 0x28 + 4, 0x0240U);
    UkeWriteLe16(db + 0x28 + 6, 1U);
    memcpy(db + UKE_ARB_CMDDB_HDR_SIZE + 0x30, "MM0", 3);
    UkeWriteLe32(db + UKE_ARB_CMDDB_HDR_SIZE + 0x30 + 0x10, 0x32000U);

    CHECK(UkeArbCmdDbLookupRaw(db, sizeof(db), "smpb2", &ent) == UKE_STATUS_OK &&
          ent.Addr == 0x30100U && ent.SlvId == UKE_ARB_CMDDB_SLV_VRM, "CmdDb lookup smpb2");
    CHECK(UkeArbCmdDbLookupRaw(db, sizeof(db), "xo.lvl", &ent) == UKE_STATUS_OK &&
          ent.AuxLen == 6U && UkeReadLe16(ent.AuxData + 4) == 0x0080U, "CmdDb lookup xo.lvl aux LUT");
    CHECK(UkeArbCmdDbLookupRaw(db, sizeof(db), "missing", &ent) == UKE_STATUS_NOT_FOUND, "CmdDb missing returns NOT_FOUND");

    ops.Ctx = NULL;
    ops.EmitBatch = (UKE_STATUS (*)(void *, const UKE_RPMH_CMD *, uke_u32))1;
    CHECK(UkeRpmhInit(&agg, &ops) == UKE_STATUS_OK, "RPMh init for bind");
    UkeArbCmdDbBindAll(db, sizeof(db), &agg, &vrmCnt, &arcCnt, &bcmCnt);
    CHECK(vrmCnt == 1U && arcCnt == 1U && bcmCnt == 1U, "CmdDbBindAll bound 1 VRM, 1 ARC, 1 BCM");
}

typedef struct _MOCK_MMIO {
    uke_u32 Regs[0x1000];
    uke_u32 Kicks;
    uke_u32 RejectedWrite;
    uke_u32 EnableTrace[4];
    uke_u32 EnableWrites;
} MOCK_MMIO;

static uke_u32 MockRead(void *ctx, uke_u32 off) { return ((MOCK_MMIO *)ctx)->Regs[off / 4U]; }
static void MockWrite(void *ctx, uke_u32 off, uke_u32 val)
{
    MOCK_MMIO *m = (MOCK_MMIO *)ctx;
    const uke_u32 sleepEn = UKE_ARB_RSC_TCS_BASE +
        UKE_ARB_RSC_SLEEP_TCS * UKE_ARB_RSC_TCS_STRIDE + UKE_ARB_RSC_TCS_CMD_EN;
    const uke_u32 wakeEn = UKE_ARB_RSC_TCS_BASE +
        UKE_ARB_RSC_WAKE_TCS * UKE_ARB_RSC_TCS_STRIDE + UKE_ARB_RSC_TCS_CMD_EN;
    if (off == m->RejectedWrite && off != 0U) {
        return;
    }
    m->Regs[off / 4U] = val;
    if ((off == sleepEn || off == wakeEn) && m->EnableWrites < 4U) {
        m->EnableTrace[m->EnableWrites++] = off;
    }
    /* Simulate RSC AMC trigger immediately setting IRQ_STATUS bit 3 */
    if (off == (UKE_ARB_RSC_TCS_BASE + (3U * UKE_ARB_RSC_TCS_STRIDE) + UKE_ARB_RSC_TCS_CTRL) &&
        val == (UKE_ARB_RSC_AMC_EN | UKE_ARB_RSC_AMC_TRIG)) {
        m->Regs[UKE_ARB_RSC_IRQ_STATUS / 4U] |= (1U << 3);
    }
    /* Simulate exact SM7675 QMP AOP acks on MCORE_LINK_ACK(0x24), MCORE_CH_ACK(0x2C), MCORE_CH_STATE(0x18) */
    if (off == 0x24U && val == UKE_ARB_QMP_CONNECTED) m->Regs[0x28U / 4U] = UKE_ARB_QMP_CONNECTED;
    if (off == 0x2CU && val == UKE_ARB_QMP_CONNECTED) m->Regs[0x14U / 4U] = UKE_ARB_QMP_CONNECTED;
    if (off == 0x18U && val == UKE_ARB_QMP_CONNECTED) m->Regs[0x30U / 4U] = UKE_ARB_QMP_CONNECTED;
    if (off == UKE_ARB_IPCC_SEND_ID) {
        m->Kicks++;
    }
}
static void MockQmpIpccWrite(void *ctx, uke_u32 off, uke_u32 val)
{
    MOCK_MMIO *m = (MOCK_MMIO *)ctx;
    (void)val;
    if (off == UKE_ARB_IPCC_SEND_ID) {
        m->Kicks++;
        /* AOP consumes message at mboxOff (0x80) */
        m->Regs[0x80U / 4U] = 0U;
    }
}
static void MockDelay(void *ctx, uke_u32 us) { (void)ctx; (void)us; }
static void MockBar(void *ctx) { (void)ctx; }

static void TestRscQmpTcsr(void)
{
    static MOCK_MMIO rsc, qmp, tcsr;
    UKE_ARB_MMIO_OPS rscOps = { &rsc, MockRead, MockWrite, MockDelay, MockBar };
    UKE_ARB_MMIO_OPS qmpOps = { &qmp, MockRead, MockWrite, MockDelay, MockBar };
    UKE_ARB_MMIO_OPS ipccOps = { &qmp, MockRead, MockQmpIpccWrite, MockDelay, MockBar };
    UKE_ARB_MMIO_OPS tcsrOps = { &tcsr, MockRead, MockWrite, MockDelay, MockBar };
    UKE_RPMH_CMD cmds[2] = { { 0x30100U, 1256U }, { 0x30104U, 1U } };
    const char *msg = "{class: image, res: wpss, val: on}";

    memset(&rsc, 0, sizeof(rsc));
    rsc.Regs[UKE_ARB_RSC_DRV_ID / 4U] = 0x00030200U; /* RSC v3.2 */
    rsc.Regs[(UKE_ARB_RSC_TCS_BASE + (3U * UKE_ARB_RSC_TCS_STRIDE) + UKE_ARB_RSC_TCS_STATUS) / 4U] = 1U;
    CHECK(UkeArbRscEmitBatch(&rscOps, cmds, 2U, 10000U) == UKE_STATUS_OK, "RSC v3 AMC batch OK");
    CHECK(rsc.Regs[(UKE_ARB_RSC_TCS_BASE + (3U * UKE_ARB_RSC_TCS_STRIDE) + UKE_ARB_RSC_CMD_ADDR) / 4U] == 0x30100U,
          "RSC wrote cmd[0].Addr to TCS 3");

    memset(&qmp, 0, sizeof(qmp));
    qmp.Regs[0x00U / 4U] = UKE_ARB_QMP_MAGIC;
    qmp.Regs[0x0CU / 4U] = UKE_ARB_QMP_CONNECTED; /* UCORE_LINK_STATE */
    qmp.Regs[0x10U / 4U] = UKE_ARB_QMP_CONNECTED; /* MCORE_LINK_STATE */
    qmp.Regs[0x14U / 4U] = UKE_ARB_QMP_CONNECTED; /* UCORE_CH_STATE */
    qmp.Regs[0x18U / 4U] = UKE_ARB_QMP_CONNECTED; /* MCORE_CH_STATE */
    qmp.Regs[0x24U / 4U] = 0xFFFF0000U;           /* MCORE_LINK_ACK (unacked) */
    qmp.Regs[0x28U / 4U] = 0xFFFF0000U;           /* UCORE_LINK_ACK (unacked) */
    qmp.Regs[0x2CU / 4U] = 0xFFFF0000U;           /* MCORE_CH_ACK (Pad 7 cold boot) */
    qmp.Regs[0x30U / 4U] = 0xFFFF0000U;           /* UCORE_CH_ACK (Pad 7 cold boot) */
    qmp.Regs[0x34U / 4U] = 0x60U;
    qmp.Regs[0x38U / 4U] = 0x80U;
    CHECK(UkeArbQmpSendJson(&qmpOps, &ipccOps, msg, (uke_u32)strlen(msg), 10000U) == UKE_STATUS_OK,
          "QMP handshake + JSON TX OK");
    CHECK(qmp.Kicks == 4U, "QMP rang IPCC doorbell for link, ch_ack, ch_state, and TX");

    memset(&tcsr, 0, sizeof(tcsr));
    CHECK(UkeArbTcsr3AcquireHw(&tcsrOps, 1000U) == UKE_STATUS_OK, "TCSR3 acquire OK");
    CHECK(tcsr.Regs[0] == UKE_ARB_TCSR_HOST_APPS, "TCSR3 holds APPS host ID 1");
    UkeArbTcsr3ReleaseHw(&tcsrOps);
    CHECK(tcsr.Regs[0] == 0U, "TCSR3 released to 0");
}

static void TestSleepWakeProgramming(void)
{
    static MOCK_MMIO rsc;
    UKE_ARB_MMIO_OPS ops = { &rsc, MockRead, MockWrite, MockDelay, MockBar };
    UKE_ARB_SLEEP_TCS set = {0};
    const uke_u32 sleepBase = UKE_ARB_RSC_TCS_BASE + UKE_ARB_RSC_SLEEP_TCS * UKE_ARB_RSC_TCS_STRIDE;
    const uke_u32 wakeBase = UKE_ARB_RSC_TCS_BASE + UKE_ARB_RSC_WAKE_TCS * UKE_ARB_RSC_TCS_STRIDE;
    const uke_u32 sleepEn = sleepBase + UKE_ARB_RSC_TCS_CMD_EN;
    const uke_u32 wakeEn = wakeBase + UKE_ARB_RSC_TCS_CMD_EN;
    UKE_RPMH_CMD sleep[] = { {0x31000U, 1U}, {0x31010U, 2U} };
    UKE_RPMH_CMD wake[] = { {0x31000U, 3U}, {0x31010U, 4U} };

    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 2U) == UKE_STATUS_NOT_SUPPORTED,
          "unrecognized RSC version rejected");
    rsc.Regs[UKE_ARB_RSC_DRV_ID / 4U] = 0x00030200U;
    rsc.Regs[(sleepBase + UKE_ARB_RSC_TCS_STATUS) / 4U] = 1U;
    rsc.Regs[(wakeBase + UKE_ARB_RSC_TCS_STATUS) / 4U] = 1U;
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 0U) == UKE_STATUS_INVALID_PARAM,
          "empty set rejected");
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 17U) == UKE_STATUS_INVALID_PARAM,
          "oversized set rejected");
    rsc.Regs[sleepEn / 4U] = 8U;
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 2U) == UKE_STATUS_BUSY &&
          rsc.Regs[sleepEn / 4U] == 8U && rsc.EnableWrites == 0U, "firmware-owned slot untouched");
    rsc.Regs[sleepEn / 4U] = 0U;
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 2U) == UKE_STATUS_OK, "sleep/wake committed");
    CHECK(rsc.EnableWrites == 2U && rsc.EnableTrace[0] == wakeEn && rsc.EnableTrace[1] == sleepEn,
          "wake published before sleep");
    CHECK(set.SleepMask == 3U && set.WakeMask == 3U, "command mask covers both commands");
    CHECK(rsc.Regs[(sleepBase + UKE_ARB_RSC_CMD_MSGID) / 4U] == UKE_ARB_RSC_MSGID_WRITE &&
          rsc.Regs[(sleepBase + UKE_ARB_RSC_CMD_DATA + UKE_ARB_RSC_CMD_STRIDE) / 4U] == 2U &&
          rsc.Regs[(wakeBase + UKE_ARB_RSC_CMD_DATA + UKE_ARB_RSC_CMD_STRIDE) / 4U] == 4U,
          "non-AMC message ID and distinct sleep/wake payloads");
    CHECK(rsc.Regs[(sleepBase + UKE_ARB_RSC_TCS_CTRL) / 4U] == 0U &&
          rsc.Regs[(wakeBase + UKE_ARB_RSC_TCS_CTRL) / 4U] == 0U &&
          rsc.Regs[UKE_ARB_RSC_IRQ_STATUS / 4U] == 0U, "no software trigger");
    CHECK(UkeArbRscClearSleepSet(&ops, &set) == UKE_STATUS_OK &&
          rsc.EnableTrace[2] == sleepEn && rsc.EnableTrace[3] == wakeEn &&
          set.SleepMask == 0U && set.WakeMask == 0U, "sleep disabled before wake");
    CHECK(UkeArbRscClearSleepSet(&ops, &set) == UKE_STATUS_OK, "clear is idempotent");

    rsc.RejectedWrite = sleepEn;
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 2U) == UKE_STATUS_HW_FAULT &&
          set.SleepMask == 0U && set.WakeMask == 0U && rsc.Regs[wakeEn / 4U] == 0U,
          "sleep mask readback fault rolls back both slots");
    rsc.RejectedWrite = sleepBase + UKE_ARB_RSC_CMD_DATA;
    sleep[0].Data = 5U;
    CHECK(UkeArbRscProgramSleepSet(&ops, &set, sleep, wake, 2U) == UKE_STATUS_HW_FAULT &&
          rsc.Regs[wakeEn / 4U] == 0U && rsc.Regs[sleepEn / 4U] == 0U,
          "payload readback failure never publishes a partial batch");
}

static void TestRetainedVotes(void)
{
    UKE_RPMH_AGG agg = {0};
    UKE_RPMH_CMD cmds[UKE_RPMH_MAX_ARC_RAILS];
    UKE_RPMH_ARC_STATE *xo = &agg.Arc[0];

    CHECK(UkeArbBuildRetainedVotes(&agg, cmds) == 0U, "unconfirmed hardware votes omitted");
    xo->Resolved = 1U;
    xo->CmdDbAddr = 0x31000U;
    xo->AuxLevelCount = 2U;
    xo->AuxVlvlLut[1] = 0x80U;
    CHECK(UkeArbBuildRetainedVotes(&agg, cmds) == 0U, "no vote merely from a binding");
    xo->HwVlvl = 0x80U;
    xo->HwHlvl = 1U;
    CHECK(UkeArbBuildRetainedVotes(&agg, cmds) == 1U &&
          cmds[0].Addr == 0x31000U && cmds[0].Data == 1U, "mirror confirmed XO active vote");
    xo->HwHlvl = 2U;
    CHECK(UkeArbBuildRetainedVotes(&agg, cmds) == 0U, "reject out-of-range hardware level");
}

int main(void)
{
    TestCmdDbParsing();
    TestRscQmpTcsr();
    TestSleepWakeProgramming();
    TestRetainedVotes();
    printf("UKE_SOC_ARB_HOST_TEST=%s (pass=%d fail=%d)\n",
           (g_fail == 0) ? "PASS" : "FAIL", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
