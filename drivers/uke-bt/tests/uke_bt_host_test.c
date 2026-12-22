// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uke_bt_proto.h"
#include "uke_qup_uart_hw.h"

typedef struct _TEST_CAP {
    int Count;
    int IbsCount;
    int WakeAcks;
    uke_bt_u8 Types[8];
    uke_bt_u32 Lens[8];
    uke_bt_u8 FirstByte[8];
    uke_bt_u8 LastByte[8];
} TEST_CAP;

static void TestPktCb(void *Ctx, uke_bt_u8 PktType, const uke_bt_u8 *Payload, uke_bt_u32 PayloadLen)
{
    TEST_CAP *c = (TEST_CAP *)Ctx;
    if (Payload == NULL || PayloadLen == 0U) {
        c->IbsCount++;
        if (PktType == UKE_BT_IBS_WAKE_ACK) {
            c->WakeAcks++;
        }
        return;
    }
    if (c->Count < 8) {
        c->Types[c->Count] = PktType;
        c->Lens[c->Count] = PayloadLen;
        c->FirstByte[c->Count] = Payload[0];
        c->LastByte[c->Count] = Payload[PayloadLen - 1U];
    }
    c->Count++;
}

static uke_bt_u8 *ReadFileAll(const char *Path, uke_bt_u32 *OutLen)
{
    FILE *f = fopen(Path, "rb");
    long sz;
    uke_bt_u8 *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    buf = (uke_bt_u8 *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *OutLen = (uke_bt_u32)sz;
    return buf;
}

typedef struct _TEST_RX_REFILL {
    uke_bt_u8 Bytes[2];
    uke_bt_u32 Length;
    int KeepMasked;
} TEST_RX_REFILL;

typedef struct _TEST_RX_DRAIN {
    UKE_BT_H4_PARSER Parser;
    TEST_CAP Capture;
    uke_bt_u8 Ring[UKE_BT_RX_RING_SIZE];
    uke_bt_u32 Read;
    uke_bt_u32 Write;
    int Masked;
    const TEST_RX_REFILL *Refills;
    uke_bt_u32 RefillCount;
    uke_bt_u32 RefillIndex;
    uke_bt_u32 Batches;
} TEST_RX_DRAIN;

static uke_bt_u32 TestRxDrainBatch(void *Context, int *Pending)
{
    TEST_RX_DRAIN *ctx = (TEST_RX_DRAIN *)Context;
    uke_bt_u32 bytes = UkeBtRxRingUsed(ctx->Write, ctx->Read);

    ctx->Batches++;
    while (ctx->Read != ctx->Write) {
        UkeBtH4ParserFeed(&ctx->Parser, &ctx->Ring[ctx->Read], 1U, TestPktCb, &ctx->Capture);
        ctx->Read = (ctx->Read + 1U) & (UKE_BT_RX_RING_SIZE - 1U);
    }
    if (ctx->Masked && ctx->RefillIndex < ctx->RefillCount) {
        const TEST_RX_REFILL *refill = &ctx->Refills[ctx->RefillIndex++];
        for (uke_bt_u32 i = 0U; i < refill->Length; ++i) {
            ctx->Ring[ctx->Write] = refill->Bytes[i];
            ctx->Write = (ctx->Write + 1U) & (UKE_BT_RX_RING_SIZE - 1U);
        }
        ctx->Masked = refill->KeepMasked;
    }
    *Pending = UkeBtRxWorkPending(ctx->Read, ctx->Write, ctx->Masked, 1);
    return bytes;
}

static int TestRxDrainContinuations(void)
{
    const TEST_RX_REFILL split[] = {{{0x01U, 0x00U}, 2U, 1}, {{UKE_BT_IBS_WAKE_ACK}, 1U, 0}};
    TEST_RX_REFILL burst[UKE_BT_RX_DRAIN_MAX_BATCHES + 1U] = {0};
    TEST_RX_DRAIN ctx = {0};
    int checks = 0;
    const uke_bt_u32 budget = UKE_BT_RX_DRAIN_MAX_BATCHES;

    UkeBtH4ParserInit(&ctx.Parser);
    ctx.Read = UKE_BT_RX_RING_SIZE - 1U;
    ctx.Write = 1U;
    ctx.Ring[ctx.Read] = UKE_BT_H4_EVT;
    ctx.Ring[0] = UKE_BT_EVT_CMD_COMPLETE;
    ctx.Masked = 1;
    ctx.Refills = split;
    ctx.RefillCount = 2U;
    assert(UkeBtRxDrainBatches(TestRxDrainBatch, &ctx) == 5U); checks++;
    assert(ctx.Batches == 3U && ctx.RefillIndex == 2U); checks++;
    assert(ctx.Capture.Count == 1 && ctx.Capture.WakeAcks == 1); checks++;
    assert(!UkeBtRxWorkPending(ctx.Read, ctx.Write, ctx.Masked, 1)); checks++;

    for (uke_bt_u32 i = 0U; i <= budget; ++i) {
        burst[i].Bytes[0] = UKE_BT_IBS_WAKE_ACK;
        burst[i].Length = 1U;
        burst[i].KeepMasked = 1;
    }
    burst[budget - 1U].KeepMasked = 0;
    memset(&ctx, 0, sizeof(ctx));
    UkeBtH4ParserInit(&ctx.Parser);
    ctx.Masked = 1;
    ctx.Refills = burst;
    ctx.RefillCount = budget;
    assert(UkeBtRxDrainBatches(TestRxDrainBatch, &ctx) == budget - 1U); checks++;
    assert(ctx.Batches == budget && !ctx.Masked && ctx.Read != ctx.Write); checks++;
    assert(UkeBtRxWorkPending(ctx.Read, ctx.Write, ctx.Masked, 1)); checks++;
    assert(UkeBtRxDrainBatches(TestRxDrainBatch, &ctx) == 1U && ctx.Batches == budget + 1U); checks++;
    assert(ctx.Capture.WakeAcks == (int)budget && ctx.Read == ctx.Write); checks++;

    burst[budget - 1U].Length = 0U;
    burst[budget - 1U].KeepMasked = 1;
    burst[budget].KeepMasked = 0;
    memset(&ctx, 0, sizeof(ctx));
    UkeBtH4ParserInit(&ctx.Parser);
    ctx.Masked = 1;
    ctx.Refills = burst;
    ctx.RefillCount = budget + 1U;
    assert(UkeBtRxDrainBatches(TestRxDrainBatch, &ctx) == budget - 1U); checks++;
    assert(ctx.Batches == budget && ctx.Masked && ctx.Read == ctx.Write); checks++;
    assert(UkeBtRxWorkPending(ctx.Read, ctx.Write, ctx.Masked, 1)); checks++;
    assert(!UkeBtRxWorkPending(ctx.Read, ctx.Write, ctx.Masked, 0)); checks++;
    assert(UkeBtRxDrainBatches(TestRxDrainBatch, &ctx) == 1U && ctx.Batches == budget + 2U); checks++;
    assert(ctx.Capture.WakeAcks == (int)budget && !UkeBtRxWorkPending(ctx.Read, ctx.Write, ctx.Masked, 1)); checks++;
    return checks;
}

typedef struct _TEST_GENI_RX {
    uke_bt_u32 Status;
    uke_bt_u32 Irq;
    uke_bt_u32 Enable;
    uke_bt_u32 Route;
    uke_bt_u32 Events;
    uke_bt_u32 MainEnable;
    uke_bt_u32 StuckRegister;
    unsigned RouteWrites;
    uke_bt_u32 Words[UKE_BT_RX_WORD_BUDGET + 1U];
    uke_bt_u32 Read;
    uke_bt_u32 Depth;
    uke_bt_u32 TailBytes;
    uke_bt_u32 Watermark;
    uke_bt_u32 FirstClear;
    unsigned Clears;
    unsigned EarlyWmClears;
    unsigned MaskReadbacks;
    unsigned Rearms;
    unsigned Stalls;
    unsigned Cancels;
    unsigned Aborts;
    unsigned Starts;
    int InjectAfterEmptyRead;
    int InjectOnUnmask;
    int InjectOnWmClear;
    int RelatchWmOnClear;
    int MaskReadbackPending;
    int NeedAbort;
    int StuckActive;
    int FailStart;
} TEST_GENI_RX;

static void TestInjectSleepInd(TEST_GENI_RX *Geni, int RaiseLast)
{
    assert(Geni->Depth < sizeof(Geni->Words) / sizeof(Geni->Words[0]));
    Geni->Words[Geni->Depth++] = UKE_BT_IBS_SLEEP_IND;
    Geni->TailBytes = 1U;
    if (RaiseLast) {
        Geni->Irq |= UKE_S_IRQ_RX_FIFO_LAST;
    }
}

static uke_bt_u32 TestGeniRead(void *Context, uke_bt_u32 Register)
{
    TEST_GENI_RX *geni = Context;
    uke_bt_u32 stuck = geni->StuckRegister == Register ? 1U : 0U;
    switch (Register) {
    case UKE_SE_IRQ_EN:
        return geni->Route | stuck;
    case UKE_SE_GSI_EVENT_EN:
        return geni->Events | stuck;
    case UKE_GENI_M_IRQ_EN:
        return geni->MainEnable | stuck;
    case UKE_GENI_STATUS:
        return geni->Status;
    case UKE_GENI_S_IRQ_STATUS:
        return geni->Irq;
    case UKE_GENI_S_IRQ_EN:
        if (geni->MaskReadbackPending) {
            assert(geni->Enable == 0U);
            geni->MaskReadbackPending = 0;
            ++geni->MaskReadbacks;
        }
        return geni->Enable | stuck;
    case UKE_GENI_RX_FIFO_STATUS: {
        uke_bt_u32 words = geni->Depth - geni->Read;
        if (words == 0U && geni->InjectAfterEmptyRead) {
            geni->InjectAfterEmptyRead = 0;
            TestInjectSleepInd(geni, 1);
        }
        if (words != 0U && geni->TailBytes != 0U) {
            return words | UKE_RX_FIFO_LAST_PARTIAL | (geni->TailBytes << UKE_RX_FIFO_LAST_VALID_SHIFT);
        }
        return words;
    }
    case UKE_GENI_RX_FIFO0:
        assert(geni->Read < geni->Depth);
        return geni->Words[geni->Read++];
    default:
        assert(0 && "Unexpected RX register read");
        return 0U;
    }
}

static void TestGeniWrite(void *Context, uke_bt_u32 Register, uke_bt_u32 Value)
{
    TEST_GENI_RX *geni = Context;
    switch (Register) {
    case UKE_SE_IRQ_EN:
        geni->Route = Value;
        ++geni->RouteWrites;
        break;
    case UKE_SE_GSI_EVENT_EN:
        assert(geni->Route == 0U);
        geni->Events = Value;
        break;
    case UKE_GENI_M_IRQ_EN:
        assert(geni->Route == 0U);
        geni->MainEnable = Value;
        break;
    case UKE_GENI_S_IRQ_CLEAR:
        if (geni->Clears++ == 0U) {
            geni->FirstClear = Value;
        }
        geni->Irq &= ~Value;
        if ((Value & UKE_S_IRQ_RX_FIFO_WM) != 0U) {
            if (geni->Watermark != 0U && geni->Depth - geni->Read >= geni->Watermark) {
                ++geni->EarlyWmClears;
            }
            if (geni->InjectOnWmClear) {
                geni->InjectOnWmClear = 0;
                TestInjectSleepInd(geni, 0);
            }
            if (geni->RelatchWmOnClear ||
                (geni->Watermark != 0U && geni->Depth - geni->Read >= geni->Watermark)) {
                geni->RelatchWmOnClear = 0;
                geni->Irq |= UKE_S_IRQ_RX_FIFO_WM;
            }
        }
        break;
    case UKE_GENI_S_IRQ_EN:
        geni->Enable = Value;
        if (Value == 0U) {
            geni->MaskReadbackPending = 1;
        } else {
            ++geni->Rearms;
        }
        if (Value != 0U && geni->InjectOnUnmask) {
            geni->InjectOnUnmask = 0;
            TestInjectSleepInd(geni, 0);
        }
        break;
    case UKE_GENI_S_CMD_CTRL:
        if (Value == UKE_CMD_CTRL_CANCEL) {
            ++geni->Cancels;
            geni->Irq |= UKE_S_IRQ_CMD_CANCEL;
            if (!geni->NeedAbort) {
                geni->Status &= ~UKE_GENI_S_ACTIVE;
            }
        } else {
            assert(Value == UKE_CMD_CTRL_ABORT);
            ++geni->Aborts;
            geni->Irq |= UKE_S_IRQ_CMD_ABORT;
            if (!geni->StuckActive) {
                geni->Status &= ~UKE_GENI_S_ACTIVE;
            }
        }
        break;
    case UKE_GENI_S_CMD0:
        assert(Value == UKE_BT_S_CMD_START_READ && geni->Read == geni->Depth);
        assert(geni->Enable == 0U && (geni->Status & UKE_GENI_S_ACTIVE) == 0U);
        ++geni->Starts;
        if (!geni->FailStart) {
            geni->Status |= UKE_GENI_S_ACTIVE;
        }
        break;
    default:
        assert(0 && "Unexpected RX register write");
        break;
    }
}

static void TestGeniStall(void *Context)
{
    TEST_GENI_RX *geni = Context;
    ++geni->Stalls;
}

static const UKE_BT_RX_IO g_TestGeniIo = {TestGeniRead, TestGeniWrite, TestGeniStall};

static int TestD0InterruptWindow(void)
{
    static const uke_bt_u32 gates[] = {
        UKE_SE_IRQ_EN, UKE_SE_GSI_EVENT_EN, UKE_GENI_M_IRQ_EN, UKE_GENI_S_IRQ_EN
    };
    TEST_GENI_RX geni = {0};
    uke_bt_u32 sources;
    int checks = 0;

    /* Simulate a warm reset with RX still active and a level held high.
     * Both the first boot and a subsequent D0 entry must isolate it before
     * KMDF connects the line, even if the async work item never runs. */
    TestInjectSleepInd(&geni, 1);
    geni.Status = UKE_GENI_S_ACTIVE;
    for (unsigned entry = 1U; entry <= 2U; ++entry) {
        geni.Route = UKE_SE_IRQ_EN_ALL;
        geni.Events = UKE_SE_IRQ_EN_ALL;
        geni.MainEnable = UKE_M_IRQ_DEFAULT_EN;
        geni.Enable = UKE_BT_RX_IRQ_MASK;
        assert((geni.Irq & geni.Enable) != 0U); checks++;
        assert(UkeBtQuiesceUartIrqs(&g_TestGeniIo, &geni)); checks++;
        assert(geni.Route == 0U && geni.Events == 0U && geni.MainEnable == 0U && geni.Enable == 0U); checks++;
        assert(geni.MaskReadbacks == entry && !geni.MaskReadbackPending); checks++;
        assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 0, &sources) == UkeBtIrqNotPending); checks++;
        assert(geni.RouteWrites == entry && sources == 0U); checks++;
        assert(geni.Clears == 0U && geni.Read == 0U && geni.Stalls == 0U); checks++;
    }

    /* An inherited route that reappears before RX is ready is masked on
     * the first delivery. A stale delivery cannot consume the byte. */
    geni.Route = UKE_SE_IRQ_EN_S_ONLY;
    geni.Enable = UKE_BT_RX_IRQ_MASK;
    assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 0, &sources) == UkeBtIrqQuiesced); checks++;
    assert(geni.Route == 0U && geni.Enable == 0U && geni.RouteWrites == 3U); checks++;
    assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 0, &sources) == UkeBtIrqNotPending); checks++;
    assert(geni.Read == 0U && geni.Clears == 0U && geni.Irq == UKE_S_IRQ_RX_FIFO_LAST); checks++;

    geni.Route = UKE_SE_IRQ_EN_S_ONLY;
    geni.Enable = UKE_BT_RX_IRQ_MASK;
    assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 1, &sources) == UkeBtIrqReceive); checks++;
    assert(sources == UKE_S_IRQ_RX_FIFO_LAST && geni.RouteWrites == 3U); checks++;
    geni.Irq = 0U;
    assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 1, &sources) == UkeBtIrqNotPending); checks++;
    assert(geni.RouteWrites == 3U && geni.Enable == UKE_BT_RX_IRQ_MASK); checks++;
    geni.Route = UKE_SE_IRQ_EN_ALL;
    assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 1, &sources) == UkeBtIrqQuiesced); checks++;
    assert(geni.Route == 0U && geni.Enable == 0U); checks++;

    for (unsigned i = 0U; i < sizeof(gates) / sizeof(gates[0]); ++i) {
        geni.StuckRegister = gates[i];
        assert(!UkeBtQuiesceUartIrqs(&g_TestGeniIo, &geni)); checks++;
        geni.Route = UKE_SE_IRQ_EN_S_ONLY;
        assert(UkeBtUartClaimIrq(&g_TestGeniIo, &geni, 0, &sources) == UkeBtIrqMaskFailed); checks++;
    }
    return checks;
}

static int TestGeniRxIrq(void)
{
    const uke_bt_u32 unmanaged = 1U << 15;
    TEST_GENI_RX geni = {
        .Status = UKE_GENI_S_ACTIVE,
        .Irq = UKE_S_IRQ_RX_FIFO_LAST | unmanaged,
        .Enable = UKE_BT_RX_IRQ_MASK,
        .Words = {0x00010E04U},
        .Depth = 1U,
        .InjectAfterEmptyRead = 1,
    };
    uke_bt_u8 ring[UKE_BT_RX_RING_SIZE] = {0};
    uke_bt_u32 write = 0U;
    int checks = 0;

    /* Inject a new sticky LAST immediately after the first drain samples an empty FIFO. */
    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, 1)); checks++;
    assert(geni.Clears == 1U && geni.FirstClear == UKE_S_IRQ_RX_FIFO_LAST); checks++;
    assert(geni.Irq == (UKE_S_IRQ_RX_FIFO_LAST | unmanaged) && geni.Depth - geni.Read == 1U); checks++;
    assert(geni.Enable == 0U && geni.MaskReadbacks == 1U); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, 1)); checks++;
    assert(write == 5U && ring[4] == UKE_BT_IBS_SLEEP_IND && geni.Read == geni.Depth); checks++;
    assert(geni.Irq == unmanaged); checks++;

    /* A watchdog sees a short tail even with no status bit and an already enabled IRQ. */
    geni.Irq = 0U;
    TestInjectSleepInd(&geni, 0);
    UKE_BT_RX_SNAPSHOT snapshot = {
        .GeniStatus = geni.Status,
        .SIrqEn = geni.Enable,
        .FifoStatus = TestGeniRead(&geni, UKE_GENI_RX_FIFO_STATUS),
    };
    assert(UkeBtRxNeedsService(&snapshot, 0, 1)); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, 0U, ring, 5U, &write, 1)); checks++;
    assert(write == 6U && ring[5] == UKE_BT_IBS_SLEEP_IND); checks++;
    snapshot.FifoStatus = 0U;
    assert(!UkeBtRxNeedsService(&snapshot, 0, 1) && UkeBtRxNeedsService(&snapshot, 1, 1)); checks++;
    snapshot.SIrqEn = 0U;
    assert(UkeBtRxNeedsService(&snapshot, 0, 1)); checks++;

    memset(&geni, 0, sizeof(geni));
    geni.Depth = 1U;
    geni.Enable = UKE_BT_RX_IRQ_MASK;
    write = UKE_BT_RX_RING_SIZE - 2U; /* One byte free, four-byte FIFO word. */
    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, 0U, ring, 0U, &write, 1)); checks++;
    assert(geni.Enable == 0U && geni.Read == 0U); checks++;
    geni.InjectOnUnmask = 1;
    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, 0U, ring, write, &write, 1)); checks++;
    assert(geni.Enable == 0U && geni.MaskReadbacks == 2U && geni.Read + 1U == geni.Depth); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, 0U, ring, write, &write, 1)); checks++;
    assert(geni.Enable == UKE_BT_RX_IRQ_MASK && write == 3U && ring[2] == UKE_BT_IBS_SLEEP_IND); checks++;

    memset(&geni, 0, sizeof(geni));
    geni.Depth = UKE_BT_RX_WORD_BUDGET + 1U;
    geni.Enable = UKE_BT_RX_IRQ_MASK;
    geni.Watermark = 1U;
    geni.Irq = UKE_S_IRQ_RX_FIFO_WM;
    write = 0U;
    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, 1)); checks++;
    assert(geni.Read == UKE_BT_RX_WORD_BUDGET && geni.Enable == 0U &&
           geni.Irq == UKE_S_IRQ_RX_FIFO_WM && geni.Clears == 0U && geni.MaskReadbacks == 1U); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, write, &write, 1)); checks++;
    assert(geni.Read == geni.Depth && geni.Enable == UKE_BT_RX_IRQ_MASK &&
           geni.Clears == 1U && geni.EarlyWmClears == 0U); checks++;
    return checks;
}

static int TestLevelLatchedWatermark(void)
{
    TEST_GENI_RX geni = {
        .Irq = UKE_S_IRQ_RX_FIFO_WM | UKE_S_IRQ_RX_FIFO_LAST,
        .Enable = UKE_BT_RX_IRQ_MASK,
        .Depth = 2U,
        .Watermark = 1U,
        .InjectOnWmClear = 1,
    };
    uke_bt_u8 ring[UKE_BT_RX_RING_SIZE] = {0};
    uke_bt_u32 write = 0U;
    int checks = 0;

    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, 1)); checks++;
    assert(geni.FirstClear == UKE_S_IRQ_RX_FIFO_LAST && geni.Clears == 2U &&
           geni.EarlyWmClears == 0U && write == 8U); checks++;
    assert(geni.Irq == UKE_S_IRQ_RX_FIFO_WM && geni.Read + 1U == geni.Depth &&
           geni.Enable == 0U && geni.MaskReadbacks == 1U && geni.Rearms == 0U); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, 1)); checks++;
    assert(geni.Irq == 0U && geni.Enable == UKE_BT_RX_IRQ_MASK &&
           geni.EarlyWmClears == 0U && ring[8] == UKE_BT_IBS_SLEEP_IND); checks++;

    /* A residual managed cause must mask the line even when the FIFO is empty. */
    geni.Irq = UKE_S_IRQ_RX_FIFO_WM;
    geni.RelatchWmOnClear = 1;
    assert(UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, write, &write, 1)); checks++;
    assert(geni.Read == geni.Depth && geni.Irq == UKE_S_IRQ_RX_FIFO_WM &&
           geni.Enable == 0U && geni.MaskReadbacks == 2U); checks++;
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, write, &write, 1)); checks++;
    assert(geni.Irq == 0U && geni.Enable == UKE_BT_RX_IRQ_MASK && write == 9U); checks++;
    return checks;
}

static int TestWatchdogPollFallback(void)
{
    TEST_GENI_RX geni = {
        .Status = UKE_GENI_S_ACTIVE,
        .Irq = UKE_S_IRQ_RX_FIFO_LAST,
        .Enable = UKE_BT_RX_IRQ_MASK,
        .Depth = 1U,
    };
    UKE_BT_RX_SNAPSHOT snapshot = {
        .GeniStatus = geni.Status,
        .SIrqStatus = geni.Irq,
        .SIrqEn = geni.Enable,
        .FifoStatus = 1U,
    };
    UKE_BT_RX_WATCHDOG_STATE watchdog = {0};
    uke_bt_u8 ring[UKE_BT_RX_RING_SIZE] = {0};
    uke_bt_u32 write = 0U;
    int checks = 0;

    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 538U)); checks++;
    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U)); checks++;
    snapshot.FifoStatus = 0U;
    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U)); checks++;
    snapshot.FifoStatus = 1U;
    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U)); checks++;
    snapshot.SIrqEn = 0U;
    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U)); checks++;
    snapshot.SIrqEn = geni.Enable;
    assert(!UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U)); checks++;
    int pollFallback = UkeBtRxWatchdogMissedIrq(&watchdog, &snapshot, 539U);
    assert(pollFallback); checks++;
    UkeBtRxMaskIrq(&g_TestGeniIo, &geni);
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, 0U, &write, !pollFallback)); checks++;
    assert(geni.Enable == 0U && geni.Rearms == 0U && geni.MaskReadbacks == 1U && write == 4U); checks++;

    TestInjectSleepInd(&geni, 1);
    assert(!UkeBtRxStageFifo(&g_TestGeniIo, &geni, geni.Irq, ring, write, &write, !pollFallback)); checks++;
    assert(geni.Enable == 0U && geni.Rearms == 0U && write == 5U && ring[4] == UKE_BT_IBS_SLEEP_IND); checks++;
    snapshot.FifoStatus = 0U;
    snapshot.SIrqStatus = 0U;
    snapshot.SIrqEn = 0U;
    assert(!UkeBtRxNeedsService(&snapshot, 0, !pollFallback)); checks++;
    return checks;
}

static int TestGeniRxRecovery(void)
{
    const uke_bt_u32 unmanaged = 1U << 15;
    TEST_GENI_RX geni = {
        .Status = UKE_GENI_M_ACTIVE,
        .Irq = unmanaged,
        .Depth = 1U,
    };
    uke_bt_u32 observed;
    int checks = 0;

    assert(!UkeBtRxNeedsRecovery(UKE_GENI_S_ACTIVE, UKE_S_IRQ_RX_FIFO_LAST)); checks++;
    assert(UkeBtRxNeedsRecovery(geni.Status, 0U)); checks++;
    assert(UkeBtRxNeedsRecovery(UKE_GENI_S_ACTIVE, UKE_S_IRQ_CMD_CANCEL)); checks++;
    assert(UkeBtRxStopAndFlush(&g_TestGeniIo, &geni, &observed) && observed == 0U); checks++;
    assert(UkeBtRxStartSequencer(&g_TestGeniIo, &geni)); checks++;
    assert(geni.Starts == 1U && geni.Cancels == 0U && geni.Irq == unmanaged); checks++;
    assert(geni.Status == (UKE_GENI_S_ACTIVE | UKE_GENI_M_ACTIVE)); checks++;

    assert(UkeBtRxNeedsRecovery(geni.Status, UKE_BT_S_IRQ_FIFO_WR_ERR)); checks++;
    geni.Irq |= UKE_BT_S_IRQ_FIFO_WR_ERR;
    geni.Depth++;
    assert(UkeBtRxStopAndFlush(&g_TestGeniIo, &geni, &observed)); checks++;
    assert((observed & UKE_BT_S_IRQ_FIFO_WR_ERR) != 0U); checks++;
    assert(UkeBtRxStartSequencer(&g_TestGeniIo, &geni)); checks++;
    assert(geni.Starts == 2U && geni.Cancels == 1U && geni.Read == geni.Depth); checks++;
    assert(geni.Irq == unmanaged && geni.Enable == 0U); checks++;

    geni.NeedAbort = 1;
    assert(UkeBtRxStopAndFlush(&g_TestGeniIo, &geni, &observed)); checks++;
    assert(UkeBtRxStartSequencer(&g_TestGeniIo, &geni)); checks++;
    assert(geni.Starts == 3U && geni.Stalls == 200U && geni.Aborts == 1U); checks++;
    geni.StuckActive = 1;
    assert(!UkeBtRxStopAndFlush(&g_TestGeniIo, &geni, &observed)); checks++;
    assert(geni.Starts == 3U && geni.Stalls == 600U && geni.Aborts == 2U && geni.Enable == 0U); checks++;
    geni.Status = UKE_GENI_M_ACTIVE;
    geni.FailStart = 1;
    assert(UkeBtRxStopAndFlush(&g_TestGeniIo, &geni, &observed)); checks++;
    assert(!UkeBtRxStartSequencer(&g_TestGeniIo, &geni)); checks++;
    assert(geni.Starts == 4U && geni.Stalls == 800U && geni.Enable == 0U); checks++;
    return checks;
}

static int TestIbsDirections(void)
{
    UKE_BT_IBS_STATE state = {UkeBtIbsHostAwake, 1};
    int checks = 0;

    assert(!UkeBtIbsWakeRequired(&state, 0) && UkeBtIbsWakeRequired(&state, 1)); checks++;
    UkeBtIbsReceive(&state, UKE_BT_IBS_SLEEP_IND);
    assert(!state.PeerTxAwake && UkeBtIbsWakeRequired(&state, 0)); checks++;
    state.HostTx = UkeBtIbsHostWaking;
    UkeBtIbsReceive(&state, UKE_BT_IBS_WAKE_IND);
    assert(state.PeerTxAwake && state.HostTx == UkeBtIbsHostWaking); checks++;
    assert(!UkeBtIbsFinishWake(&state) && state.HostTx == UkeBtIbsHostAsleep); checks++;
    UkeBtIbsReceive(&state, UKE_BT_IBS_WAKE_IND);
    assert(state.PeerTxAwake && UkeBtIbsWakeRequired(&state, 0)); checks++;
    UkeBtIbsReceive(&state, UKE_BT_IBS_WAKE_ACK); /* Late ACK can recover the host side. */
    assert(state.HostTx == UkeBtIbsHostAwake && UkeBtIbsFinishWake(&state)); checks++;
    state.HostTx = UkeBtIbsHostWaking;
    UkeBtIbsReceive(&state, UKE_BT_IBS_SLEEP_IND);
    assert(!state.PeerTxAwake && state.HostTx == UkeBtIbsHostWaking); checks++;
    UkeBtIbsReceive(&state, UKE_BT_IBS_WAKE_ACK);
    assert(!state.PeerTxAwake && UkeBtIbsFinishWake(&state)); checks++;
    return checks;
}

static int TestH4ResetFrame(void)
{
    static const uke_bt_u8 broken[] = {0xAAU, UKE_BT_IBS_WAKE_IND, UKE_BT_H4_EVT, 0x0EU};
    static const uke_bt_u8 ack[] = {UKE_BT_IBS_WAKE_ACK};
    UKE_BT_H4_PARSER parser;
    TEST_CAP capture = {0};

    UkeBtH4ParserInit(&parser);
    UkeBtH4ParserFeed(&parser, broken, sizeof(broken), TestPktCb, &capture);
    assert(parser.State == UkeBtH4Hdr && parser.SyncDrops == 1U && parser.IbsIgnored == 1U);
    UkeBtH4ParserResetFrame(&parser);
    UkeBtH4ParserFeed(&parser, ack, sizeof(ack), TestPktCb, &capture);
    assert(parser.SyncDrops == 1U && parser.IbsIgnored == 2U && capture.WakeAcks == 1);
    return 2;
}

typedef struct {
    uke_bt_s32 Results[2];
    unsigned int Starts;
    unsigned int Resets;
    int Powered;
} RESUME_FAKE;

static uke_bt_s32 TryResume(void *context)
{
    RESUME_FAKE *fake = (RESUME_FAKE*)context;
    fake->Powered = 1; /* A failed attempt can leave the radio powered. */
    return fake->Results[fake->Starts++];
}

static void ResetForResume(void *context)
{
    RESUME_FAKE *fake = (RESUME_FAKE*)context;
    ++fake->Resets;
    fake->Powered = 0;
}

static int TestD0Recovery(void)
{
    RESUME_FAKE recover = {{-1, 0}, 0U, 0U, 1};
    RESUME_FAKE fail = {{-1, -2}, 0U, 0U, 0};
    const uke_bt_s32 cancelled = -3;
    RESUME_FAKE cancel = {{-3, 0}, 0U, 0U, 0};
    RESUME_FAKE cancelRetry = {{-1, -3}, 0U, 0U, 0};
    RESUME_FAKE first = {{0, -1}, 0U, 0U, 0};
    UKE_BT_IBS_STATE ibs = {UkeBtIbsHostAsleep, 0};

    ResetForResume(&recover); /* D0Exit */
    assert(recover.Powered == 0 && recover.Resets == 1U);
    assert(UkeBtStartRadio(&recover, TryResume, ResetForResume, cancelled) == 0);
    assert(recover.Starts == 2U && recover.Resets == 2U && recover.Powered == 1);
    assert(UkeBtStartRadio(&fail, TryResume, ResetForResume, cancelled) == -2);
    assert(fail.Starts == 2U && fail.Resets == 2U && fail.Powered == 0);
    assert(UkeBtStartRadio(&first, TryResume, ResetForResume, cancelled) == 0);
    assert(first.Starts == 1U && first.Resets == 0U);
    assert(UkeBtStartRadio(&cancel, TryResume, ResetForResume, cancelled) == cancelled);
    assert(cancel.Starts == 1U && cancel.Resets == 0U);
    assert(UkeBtStartRadio(&cancelRetry, TryResume, ResetForResume, cancelled) == cancelled);
    assert(cancelRetry.Starts == 2U && cancelRetry.Resets == 1U);
    assert(UkeBtRxWatchdogDelay(&ibs, 1, 0) == 1500U);
    assert(UkeBtRxWatchdogDelay(&ibs, 0, 0) == 500U);
    assert(UkeBtRxWatchdogDelay(&ibs, 1, 1) == 500U);
    ibs.HostTx = UkeBtIbsHostWaking;
    assert(UkeBtRxWatchdogDelay(&ibs, 1, 0) == 500U);
    ibs.HostTx = UkeBtIbsHostAsleep;
    ibs.PeerTxAwake = 1;
    assert(UkeBtRxWatchdogDelay(&ibs, 1, 0) == 500U);
    return 12;
}

static int TestInitReplies(void)
{
    const uke_bt_u8 reset[] = {0x0E, 4, 1, 3, 0x0C, 0};
    const uke_bt_u8 noStatus[] = {0x0E, 3, 1, 3, 0x0C};
    const uke_bt_u8 sent[] = {0x0F, 4, 0, 1, 3, 0x0C};
    const uke_bt_u8 denied[] = {0x0F, 4, 0x0C, 1, 3, 0x0C};
    const uke_bt_u8 version[] = {0xFF, 14, 0, 2, 1, 2, 3, 4, 0, 0, 2, 1, 1, 0, 0, 0};
    const uke_bt_u8 tlv[] = {0x0E, 5, 1, 0, 0xFC, 0, 0x1E};
    const uke_bt_u8 failed[] = {0x0E, 5, 1, 0, 0xFC, 1, 0x1E};
    const uke_bt_u8 bd[] = {0x0E, 10, 1, 9, 0x10, 0, 1, 2, 3, 4, 5, 6};
    const uke_bt_u8 wrong[] = {6, 5, 4, 3, 2, 1};
    uke_bt_u8 malformed[sizeof(version)];
    uke_bt_u8 maxEvent[257] = {0x0E, 255, 1, 0x17, 0xFC, 0};
    uke_bt_u32 n;
    UKE_BT_SOC_VER ver;
    int asserts = 0;

    assert(UkeBtMatchReply(UKE_BT_OP_HCI_RESET, 0, sent, sizeof(sent)) == UkeBtReplyPending); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_HCI_RESET, 0, denied, sizeof(denied)) == UkeBtReplyRejected); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_READ_FEATURES, 0, denied, sizeof(denied)) == UkeBtReplyPending); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_HCI_RESET, 0, noStatus, sizeof(noStatus)) == UkeBtReplyRejected); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_HCI_RESET, 0, reset, sizeof(reset)) == UkeBtReplySuccess); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x28, tlv, sizeof(tlv)) == UkeBtReplyPending); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x1E, tlv, sizeof(tlv)) == UkeBtReplySuccess); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x1E, failed, sizeof(failed)) == UkeBtReplyRejected); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x19, version, sizeof(version)) == UkeBtReplySuccess); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x28, version, sizeof(version)) == UkeBtReplyPending); asserts++;
    assert(UkeBtMatchReply(UKE_BT_OP_QCA_DISABLE_LOG, 0, maxEvent, sizeof(maxEvent)) == UkeBtReplySuccess); asserts++;
    assert(UkeBtParseCmdComplete(maxEvent, sizeof(maxEvent), UKE_BT_OP_QCA_DISABLE_LOG, NULL, &n) && n == 252U); asserts++;
    assert(UkeBtVerifyAddress(bd, sizeof(bd), bd + 6) == 1); asserts++;
    assert(UkeBtVerifyAddress(bd, sizeof(bd), wrong) == 0); asserts++;
    assert(UkeBtVerifyAddress(bd, sizeof(bd) - 1U, bd + 6) == 0); asserts++;
    memcpy(malformed, version, sizeof(version));
    malformed[1] = 2U;
    assert(UkeBtParseSocVersionResp(malformed, sizeof(malformed), &ver) == 0); asserts++;
    memcpy(malformed, reset, sizeof(reset));
    for (n = 0U; n <= 255U; ++n) {
        malformed[1] = (uke_bt_u8)n;
        assert(UkeBtParseCmdComplete(malformed, sizeof(reset), UKE_BT_OP_HCI_RESET, NULL, NULL) == (n == 4U)); asserts++;
    }
    for (n = 0U; n < sizeof(tlv); ++n) {
        assert(UkeBtMatchReply(UKE_BT_OP_QCA_EDL, 0x1E, tlv, n) == UkeBtReplyPending); asserts++;
    }
    return asserts;
}

static int TestStartupDiagnostics(void)
{
    UKE_BT_STARTUP log = {0};
    const uke_bt_u8 features[] = {3, 0x10, 0};
    const uke_bt_u8 write[] = {0x6D, 0x0C, 2, 1, 0};
    const uke_bt_u8 success[] = {0x0E, 4, 1, 0x6D, 0x0C, 0};
    const uke_bt_u8 failure[] = {0x0F, 4, 0x0C, 1, 0x6D, 0x0C};
    uke_bt_u8 mask[] = {0x0E, 12, 1, 3, 0x10, 0, 0, 0, 0, 0, 0x40, 0, 0, 0};
    uke_bt_u32 i;
    int asserts = 0;

    UkeBtRecordCommand(&log, features, 2U);
    UkeBtRecordCommand(&log, write, 3U);
    assert(log.Count == 0U); asserts++;
    UkeBtRecordCommand(&log, features, sizeof(features));
    UkeBtRecordCommand(&log, write, sizeof(write));
    UkeBtRecordCommand(&log, write, sizeof(write));
    UkeBtRecordReply(&log, success, sizeof(success));
    UkeBtRecordReply(&log, failure, sizeof(failure));
    assert(log.Responses == 2U && log.Commands[0].Event == 0U); asserts++;
    assert(log.Commands[1].Opcode == UKE_BT_OP_WRITE_LE_HOST && log.Commands[1].Event == 0x0EU); asserts++;
    assert(log.Commands[2].Event == 0x0FU && log.Commands[2].Status == 0x0CU); asserts++;
    assert(log.LeFlags == (UKE_BT_LE_HOST_REQUESTED | UKE_BT_LE_HOST_ACCEPTED)); asserts++;
    assert(UkeBtHasLeController(mask, sizeof(mask) - 1U) == 0); asserts++;
    assert(UkeBtHasLeController(mask, sizeof(mask)) == 1); asserts++;
    UkeBtRecordReply(&log, mask, sizeof(mask));
    assert(log.Responses == 3U && (log.LeFlags & UKE_BT_LE_CONTROLLER) != 0U); asserts++;
    mask[10] = 0;
    assert(UkeBtHasLeController(mask, sizeof(mask)) == 0); asserts++;
    for (i = 0U; i <= UKE_BT_STARTUP_COMMANDS; ++i) {
        UkeBtRecordCommand(&log, features, sizeof(features));
        UkeBtRecordReply(&log, mask, sizeof(mask));
    }
    assert(log.Count == UKE_BT_STARTUP_COMMANDS && log.Responses == log.Count); asserts++;

    /* Capability discovery in a fresh D0 must not inherit a prior attempt.
     * Only a page-one reply carries the LE Host Supported flag. */
    {
        const uke_bt_u8 ext[] = {4, 0x10, 1, 1};
        const uke_bt_u8 le[] = {3, 0x20, 0};
        const uke_bt_u8 leReply[] = {0x0E, 12, 1, 3, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        uke_bt_u8 page[] = {0x0E, 14, 1, 4, 0x10, 0, 0, 2, 2, 0, 0, 0, 0, 0, 0, 0};
        memset(&log, 0, sizeof(log));
        UkeBtRecordCommand(&log, ext, sizeof(ext));
        UkeBtRecordReply(&log, page, sizeof(page));
        assert(log.LeFlags == 0U); asserts++;
        page[6] = 1;
        UkeBtRecordCommand(&log, ext, sizeof(ext));
        UkeBtRecordReply(&log, page, sizeof(page));
        assert(log.LeFlags == UKE_BT_LE_HOST_REPORTED); asserts++;
        UkeBtRecordCommand(&log, le, sizeof(le));
        UkeBtRecordReply(&log, success, sizeof(success));
        UkeBtRecordReply(&log, leReply, sizeof(leReply) - 1U);
        assert(log.Count == 3U && log.Responses == 2U && log.Commands[2].Event == 0U); asserts++;
        UkeBtRecordReply(&log, leReply, sizeof(leReply));
        assert(log.LeFlags == (UKE_BT_LE_HOST_REPORTED | UKE_BT_LE_FEATURES_READ)); asserts++;
        UkeBtRecordCommand(&log, write, sizeof(write));
        UkeBtRecordReply(&log, failure, sizeof(failure));
        assert((log.LeFlags & UKE_BT_LE_HOST_ACCEPTED) == 0U && log.Commands[3].Status == 0x0CU); asserts++;
    }
    return asserts;
}

static int TestLeAdvTxPowerProbe(void)
{
    uke_bt_u8 wire[16];
    uke_bt_u32 n;
    uke_bt_u8 status = 0xFFU;
    uke_bt_s32 dbm = 0;
    const uke_bt_u8 okPos[] = { 0x0E, 0x05, 0x01, 0x07, 0x20, 0x00, 0x04 };
    const uke_bt_u8 okNeg[] = { 0x0E, 0x05, 0x01, 0x07, 0x20, 0x00, 0xF4 }; /* -12 dBm */
    const uke_bt_u8 disallowed[] = { 0x0E, 0x04, 0x01, 0x07, 0x20, 0x0C };
    const uke_bt_u8 disallowed5[] = { 0x0E, 0x05, 0x01, 0x07, 0x20, 0x0C, 0x00 };
    const uke_bt_u8 badStatus[] = { 0x0E, 0x05, 0x01, 0x07, 0x20, 0x01, 0x00 };
    const uke_bt_u8 badRange[] = { 0x0E, 0x05, 0x01, 0x07, 0x20, 0x00, 0x7F };
    const uke_bt_u8 shortOk[] = { 0x0E, 0x04, 0x01, 0x07, 0x20, 0x00 };
    const uke_bt_u8 cmdStatusDisallowed[] = { 0x0F, 0x04, 0x0C, 0x01, 0x07, 0x20 };
    const uke_bt_u8 cmdStatusOther[] = { 0x0F, 0x04, 0x0C, 0x01, 0x03, 0x0C };
    const uke_bt_u8 otherEvt[] = { 0x0E, 0x04, 0x01, 0x6D, 0x0C, 0x00 };
    int asserts = 0;

    n = UkeBtBuildWriteLeHostCmd(1U, 0U, wire, sizeof(wire));
    assert(n == 6U && wire[0] == 0x01U && wire[1] == 0x6DU && wire[2] == 0x0CU &&
           wire[3] == 2U && wire[4] == 1U && wire[5] == 0U); asserts++;
    n = UkeBtBuildLeReadAdvTxPowerCmd(wire, sizeof(wire));
    assert(n == 4U && wire[0] == 0x01U && wire[1] == 0x07U && wire[2] == 0x20U && wire[3] == 0U); asserts++;
    assert(UkeBtIsAdvTxPowerCmd(wire + 1U, n - 1U) == 1); asserts++;
    assert(UkeBtIsAdvTxPowerCmd(wire + 1U, 2U) == 0); asserts++;

    assert(UkeBtParseLeAdvTxPower(okPos, sizeof(okPos), &status, &dbm) == 1 && status == 0U && dbm == 4); asserts++;
    assert(UkeBtParseLeAdvTxPower(okNeg, sizeof(okNeg), &status, &dbm) == 1 && status == 0U && dbm == -12); asserts++;
    assert(UkeBtParseLeAdvTxPower(disallowed, sizeof(disallowed), &status, &dbm) == 0 && status == 0x0CU); asserts++;
    assert(UkeBtParseLeAdvTxPower(disallowed5, sizeof(disallowed5), &status, &dbm) == 0 && status == 0x0CU); asserts++;
    assert(UkeBtParseLeAdvTxPower(badStatus, sizeof(badStatus), &status, &dbm) == 0 && status == 0x01U); asserts++;
    assert(UkeBtParseLeAdvTxPower(badRange, sizeof(badRange), &status, &dbm) == 0 && status == 0U); asserts++;
    assert(UkeBtParseLeAdvTxPower(shortOk, sizeof(shortOk), &status, &dbm) == 0 && status == 0U); asserts++;
    assert(UkeBtParseLeAdvTxPower(cmdStatusDisallowed, sizeof(cmdStatusDisallowed), &status, &dbm) == 0 && status == 0x0CU); asserts++;

    assert(UkeBtCheckAdvTxPowerReply(otherEvt, sizeof(otherEvt), 3U, &status) == UkeBtAdvTxPwrPass); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(cmdStatusOther, sizeof(cmdStatusOther), 3U, &status) == UkeBtAdvTxPwrPass); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(okPos, sizeof(okPos), 3U, &status) == UkeBtAdvTxPwrDeliver && status == 0U); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(disallowed, sizeof(disallowed), 3U, &status) == UkeBtAdvTxPwrRetry && status == 0x0CU); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(disallowed5, sizeof(disallowed5), 1U, &status) == UkeBtAdvTxPwrRetry && status == 0x0CU); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(disallowed, sizeof(disallowed), 0U, &status) == UkeBtAdvTxPwrDeliver && status == 0x0CU); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(badStatus, sizeof(badStatus), 3U, &status) == UkeBtAdvTxPwrDeliver && status == 0x01U); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(cmdStatusDisallowed, sizeof(cmdStatusDisallowed), 2U, &status) == UkeBtAdvTxPwrRetry && status == 0x0CU); asserts++;
    assert(UkeBtCheckAdvTxPowerReply(cmdStatusDisallowed, sizeof(cmdStatusDisallowed), 0U, &status) == UkeBtAdvTxPwrDeliver && status == 0x0CU); asserts++;
    return asserts;
}

#include "../../common/tier1_proto/uke_rail_group.h"

typedef struct {
    uke_u32 Fail;
    uke_u32 Calls;
    uke_u32 Live;
} TEST_RAILS;

static int32_t TestVote(void *context, uke_u32 index, uint32_t enable)
{
    TEST_RAILS *rails = (TEST_RAILS *)context;
    uke_u32 bit = 1U << index;
    ++rails->Calls;
    if (rails->Fail == bit) { return 0x102; }
    if (((rails->Live & bit) != 0U) == (enable != 0U)) { return -1; }
    rails->Live ^= bit;
    return 0;
}

int main(void)
{
    UKE_BT_H4_PARSER parser;
    TEST_CAP cap;
    uke_bt_u8 wire[260];
    uke_bt_u32 n;
    uke_bt_u8 code = 0xFFU;
    UKE_BT_SOC_VER ver;
    int asserts = 0;
    {
        const uke_u32 railCount = 5U, all = (1U << railCount) - 1U;
        uke_u32 held = 0U;
        TEST_RAILS rails = {1U << (railCount - 1U), 0U, 0U};
        assert(UkeRailAcquire(&rails, TestVote, railCount, &held) == 0x102 && !held && !rails.Live); ++asserts;
        rails.Fail = 0U;
        assert(UkeRailAcquire(&rails, TestVote, railCount, &held) == 0 && held == all); ++asserts;
        rails.Fail = 1U;
        assert(UkeRailDrop(&rails, TestVote, railCount, &held, all) == 0x102 && held == 1U && rails.Live == 1U); ++asserts;
        uke_u32 before = rails.Calls;
        rails.Fail = 0U;
        assert(UkeRailDrop(&rails, TestVote, railCount, &held, all) == 0 && !held && !rails.Live); ++asserts;
        assert(UkeRailDrop(&rails, TestVote, railCount, &held, all) == 0 && rails.Calls == before + 1U); ++asserts;
        assert(UkeRailAcquire(&rails, TestVote, railCount, &held) == 0 && held == all && rails.Live == all); ++asserts;
    }


    /* 1. H4 reassembler: IBS skip, split Event + back-to-back ACL + garbage sync recovery */
    UkeBtH4ParserInit(&parser);
    memset(&cap, 0, sizeof(cap));
    {
        /* IBS wake(0xFD) + Event(0x0E, len=4, 01 03 0C 00) + garbage(0xAA) + ACL(hdr=01 20 03 00, body=11 22 33) */
        const uke_bt_u8 stream[] = {
            0xFD,
            0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00,
            0xFE, 0xAA,
            0x02, 0x01, 0x20, 0x03, 0x00, 0x11, 0x22, 0x33
        };
        /* Feed byte-by-byte to stress all state transitions */
        for (size_t i = 0; i < sizeof(stream); ++i) {
            UkeBtH4ParserFeed(&parser, &stream[i], 1U, TestPktCb, &cap);
        }
        assert(cap.Count == 2); asserts++;
        assert(cap.IbsCount == 2); asserts++;
        assert(parser.IbsIgnored == 2U); asserts++;
        assert(parser.SyncDrops == 1U); asserts++;
        assert(cap.Types[0] == UKE_BT_H4_EVT && cap.Lens[0] == 6U && cap.FirstByte[0] == 0x0EU && cap.LastByte[0] == 0x00U); asserts++;
        assert(cap.Types[1] == UKE_BT_H4_ACL && cap.Lens[1] == 7U && cap.FirstByte[1] == 0x01U && cap.LastByte[1] == 0x33U); asserts++;
    }

    {
        /* WM delivers the first full word. LAST delivers IBS ACK and the packet type
         * across a software-ring wrap while the TX path still owns CMD_DONE. */
        const uke_u32 full = UkeUartDecodeRxFifoBytes(1U);
        const uke_u32 last = UkeUartDecodeRxFifoBytes(
            1U | UKE_RX_FIFO_LAST_PARTIAL | (2U << UKE_RX_FIFO_LAST_VALID_SHIFT));
        const uke_u8 eventHeader[] = { 0x0EU, 0x01U, 0x00U };
        uke_u8 pair[4] = {0};
        assert(full == 4U && last == 2U); asserts++;
        UkeUartExtractFifoWord(0x000004FCU, UkeBtRxWordBytes(last), pair);
        UkeBtH4ParserInit(&parser);
        memset(&cap, 0, sizeof(cap));
        UkeBtH4ParserFeed(&parser, pair, 1U, TestPktCb, &cap);
        UkeBtH4ParserFeed(&parser, pair + 1, 1U, TestPktCb, &cap);
        UkeBtH4ParserFeed(&parser, eventHeader, sizeof(eventHeader), TestPktCb, &cap);
        assert(cap.IbsCount == 1 && cap.Count == 1 && cap.LastByte[0] == 0x00U); asserts++;
        assert((UKE_M_IRQ_CMD_DONE & (UKE_S_IRQ_RX_DATA_MASK | UKE_S_IRQ_ERR_MASK)) == 0U); asserts++;
    }

    /* 2. Baudrate mapping & QUP1 SE2 clock planning for 115200 and 3200000 */
    assert(UkeBtBaudToQcaCode(115200U, &code) == 1 && code == 0x00U); asserts++;
    assert(UkeBtBaudToQcaCode(3200000U, &code) == 1 && code == 0x11U); asserts++;
    assert(UkeBtBaudToQcaCode(99999U, &code) == 0); asserts++;
    {
        UKE_UART_HW_CONFIG hw;
        UKE_UART_CLOCK_PLAN plan;
        assert(UkeUartLookupConfig(UKE_UART_BT_BASE_PHYS, &hw) == UKE_TRUE); asserts++;
        assert(hw.HasFlowPins == UKE_TRUE && hw.PinCount == 4U && hw.Pins[0].Pin == 40U && hw.Pins[3].Pin == 43U); asserts++;
        assert(UkeUartPlanBaudClock(3200000U, &plan) == UKE_TRUE && plan.ActualBaud == 3200000U); asserts++;
        assert(UkeUartPlanBaudClock(115200U, &plan) == UKE_TRUE && plan.ActualBaud == 115200U); asserts++;
    }

    /* 3. EDL command builders */
    n = UkeBtBuildEdlVerReq(wire, sizeof(wire));
    assert(n == 5U && wire[0] == 0x01U && wire[1] == 0x00U && wire[2] == 0xFCU && wire[3] == 0x01U && wire[4] == 0x19U); asserts++;
    n = UkeBtBuildSetBaudCmd(UKE_BT_QCA_BAUD_3200000, wire, sizeof(wire));
    assert(n == 5U && wire[1] == 0x48U && wire[2] == 0xFCU && wire[4] == 0x11U); asserts++;
    n = UkeBtBuildPatchConfigCmd(wire, sizeof(wire));
    assert(n == 9U && wire[3] == 5U && wire[4] == 0x28U && wire[5] == 0x01U); asserts++;
    n = UkeBtBuildDisableLogCmd(wire, sizeof(wire));
    assert(n == 6U && wire[1] == 0x17U && wire[2] == 0xFCU && wire[4] == 0x14U && wire[5] == 0x00U); asserts++;
    n = UkeBtBuildHciResetCmd(wire, sizeof(wire));
    assert(n == 4U && wire[1] == 0x03U && wire[2] == 0x0CU && wire[3] == 0x00U); asserts++;
    {
        const uke_bt_u8 bd[6] = { 0x02, 0x00, 0x00, 0x75, 0x67, 0x50 };
        n = UkeBtBuildWriteBdAddrCmd(bd, wire, sizeof(wire));
        assert(n == 10U && wire[1] == 0x14U && wire[2] == 0xFCU && wire[4] == 0x50U && wire[9] == 0x02U); asserts++;
    }
    {
        uke_bt_u8 seg[243];
        memset(seg, 0x5AU, sizeof(seg));
        n = UkeBtBuildTlvSegCmd(seg, 243U, wire, sizeof(wire));
        assert(n == 249U && wire[3] == 245U && wire[4] == 0x1EU && wire[5] == 243U && wire[6] == 0x5AU && wire[248] == 0x5AU); asserts++;
    }

    /* 4. Parse WCN6750 Command Complete version response */
    {
        /* CC evt: 0E len=18 ncmd=01 op=00 FC status=00 rtype=19 pad=00 prod=0x00000015 patch=0x0000 rom=0x0102 soc=0x400C0200 */
        const uke_bt_u8 evt[] = {
            0x0E, 18, 0x01, 0x00, 0xFC,
            0x00, 0x19, 0x00,
            0x15, 0x00, 0x00, 0x00,
            0x00, 0x00,
            0x02, 0x01,
            0x00, 0x02, 0x0C, 0x40
        };
        memset(&ver, 0, sizeof(ver));
        assert(UkeBtParseSocVersionResp(evt, sizeof(evt), &ver) == 1); asserts++;
        assert(ver.ProductId == 0x15U && ver.RomVer == 0x0102U && ver.RomVerByte == 0x12U); asserts++;
    }

    /* 5. Real extracted WCN6750 firmware & NVM validation */
    {
        uke_bt_u32 fwLen = 0U, nvmLen = 0U, patched = 0U;
        uke_bt_u8 isElf = 0U, dlMode = 0U;
        uke_bt_u8 nvmBd[6] = {0};
        uke_bt_u8 *mbn = ReadFileAll("../../firmware/msbtfw12.mbn", &fwLen);
        if (mbn != NULL) {
            assert(UkeBtInspectRampatch(mbn, fwLen, &isElf, &dlMode) == 1 && isElf == 1U && dlMode == UKE_BT_DL_MODE_SKIP_VSE_CC); asserts++;
            free(mbn);
        }
        uke_bt_u8 *tlv = ReadFileAll("../../firmware/msbtfw12.tlv", &fwLen);
        if (tlv != NULL) {
            assert(UkeBtInspectRampatch(tlv, fwLen, &isElf, &dlMode) == 1 && isElf == 0U && dlMode == UKE_BT_DL_MODE_SKIP_VSE_CC); asserts++;
            free(tlv);
        }
        uke_bt_u8 *nvm = ReadFileAll("../../firmware/msnv12.bin", &nvmLen);
        if (nvm != NULL) {
            assert(UkeBtPatchNvmBuffer(nvm, nvmLen, UKE_BT_QCA_BAUD_3200000, 1, nvmBd, &patched) == 1 && patched == 2U); asserts++;
            assert(nvmBd[0] == 0xADU && nvmBd[1] == 0x5AU); asserts++;
            free(nvm);
        }
    }

    assert(UkeBtRxRingUsed(0U, UKE_BT_RX_RING_SIZE - 1U) == 1U);
    assert(UkeBtRxRingUsed(UKE_BT_RX_RING_SIZE - 1U, 0U) == UKE_BT_RX_RING_SIZE - 1U);
    assert(UkeBtRxWordBytes(1U) == 1U && UkeBtRxWordBytes(3U) == 3U);
    assert(UkeBtRxWordBytes(8U) == 4U);
    assert(UkeBtRxUsesIrq(1) && !UkeBtRxUsesIrq(0));
    asserts += 5;
    asserts += TestRxDrainContinuations();
    asserts += TestD0InterruptWindow();
    asserts += TestGeniRxIrq();
    asserts += TestLevelLatchedWatermark();
    asserts += TestWatchdogPollFallback();
    asserts += TestGeniRxRecovery();
    asserts += TestIbsDirections();
    asserts += TestH4ResetFrame();
    asserts += TestD0Recovery();
    asserts += TestInitReplies();
    asserts += TestStartupDiagnostics();
    asserts += TestLeAdvTxPowerProbe();
    printf("UKE_BT_HOST_TEST=PASS (%d assertions passed)\n", asserts);
    return 0;
}
