// SPDX-License-Identifier: MIT
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uke_adsp_idle.h"
#include "uke_adsp_proto.h"
#include "uke_adsp_fastrpc.h"
#include "uke_adsp_recovery.h"

static int gPass = 0;
static int gFail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { gPass++; } \
    else { gFail++; fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static UINT8 *ReadWholeFile(const char *path, UINT32 *outLen)
{
    FILE *f = fopen(path, "rb");
    long sz;
    UINT8 *buf;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    buf = (UINT8 *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *outLen = (UINT32)sz;
    return buf;
}

static void Wr32(UINT8 *b, UINT32 off, UINT32 v)
{
    b[off + 0] = (UINT8)(v & 0xFFU);
    b[off + 1] = (UINT8)((v >> 8U) & 0xFFU);
    b[off + 2] = (UINT8)((v >> 16U) & 0xFFU);
    b[off + 3] = (UINT8)((v >> 24U) & 0xFFU);
}

static UINT32 Rd32(const UINT8 *b, UINT32 off)
{
    return (UINT32)b[off] | ((UINT32)b[off + 1] << 8U) |
           ((UINT32)b[off + 2] << 16U) | ((UINT32)b[off + 3] << 24U);
}

/* Build a mock 256 KiB SMEM image with TOC + (APPS=0, ADSP=2) partition + Global partition */
static void InitMockSmem(UINT8 *smem, UINT32 smemSize)
{
    UINT32 tocOff = smemSize - 0x1000U;
    memset(smem, 0, smemSize);
    Wr32(smem, tocOff + 0U, 0x434F5424U); /* $TOC */
    Wr32(smem, tocOff + 4U, 1U);
    Wr32(smem, tocOff + 8U, 2U); /* 2 partitions */

    /* Entry 0: APPS(0) <-> ADSP(2) at 0x1000, size 0x20000 */
    Wr32(smem, tocOff + 32U + 0U, 0x1000U);
    Wr32(smem, tocOff + 32U + 4U, 0x20000U);
    Wr32(smem, tocOff + 32U + 12U, 0U | (2U << 16U));
    Wr32(smem, tocOff + 32U + 16U, 64U);
    Wr32(smem, 0x1000U + 0U, 0x54525024U); /* $PRT */
    Wr32(smem, 0x1000U + 4U, 0U | (2U << 16U));
    Wr32(smem, 0x1000U + 8U, 0x20000U);
    Wr32(smem, 0x1000U + 12U, 32U);
    Wr32(smem, 0x1000U + 16U, 0x20000U);

    /* Entry 1: Global(0xFFFE, 0xFFFE) at 0x21000, size 0x10000 */
    Wr32(smem, tocOff + 32U + 48U + 0U, 0x21000U);
    Wr32(smem, tocOff + 32U + 48U + 4U, 0x10000U);
    Wr32(smem, tocOff + 32U + 48U + 12U, 0xFFFEFFFEU);
    Wr32(smem, tocOff + 32U + 48U + 16U, 64U);
    Wr32(smem, 0x21000U + 0U, 0x54525024U);
    Wr32(smem, 0x21000U + 4U, 0xFFFEFFFEU);
    Wr32(smem, 0x21000U + 8U, 0x10000U);
    Wr32(smem, 0x21000U + 12U, 32U);
    Wr32(smem, 0x21000U + 16U, 0x10000U);
}

static UINT32 gIpccKicks = 0U;
static void MockIpccKick(void *ctx, UINT16 client, UINT16 sig)
{
    (void)ctx; (void)client; (void)sig;
    gIpccKicks++;
}

static UINT32 gChUpMask = 0U;
static UINT32 gLastRxCh = 0xFFFFFFFFU;
static UINT32 gLastRxLen = 0U;
static UINT8  gLastRxBuf[1024];

static void OnChState(void *ctx, UINT32 chIdx, UINT32 isUp)
{
    (void)ctx;
    if (isUp) gChUpMask |= (1U << chIdx);
    else      gChUpMask &= ~(1U << chIdx);
}

static void OnChRx(void *ctx, UINT32 chIdx, const UINT8 *data, UINT32 len)
{
    (void)ctx;
    gLastRxCh  = chIdx;
    gLastRxLen = len;
    if (len <= sizeof(gLastRxBuf)) memcpy(gLastRxBuf, data, len);
}

static UINT8  gQrtrLastTx[1024];
static UINT32 gQrtrLastTxLen = 0U;
static UINT32 gQrtrTxCount = 0U;

static UINT32 MockQrtrTx(void *ctx, const UINT8 *wire, UINT32 len)
{
    (void)ctx;
    gQrtrTxCount++;
    gQrtrLastTxLen = len;
    if (len <= sizeof(gQrtrLastTx)) memcpy(gQrtrLastTx, wire, len);
    return UKE_ADSP_OK;
}

static void TestRealMdtFiles(void)
{
    UINT32 dtbLen = 0U, adspLen = 0U;
    UINT8 *dtbData = ReadWholeFile("../../firmware/adsp_dtb.mdt", &dtbLen);
    UINT8 *adspData = ReadWholeFile("../../firmware/adsp.mdt", &adspLen);
    UKE_ADSP_ELF_PLAN plan;

    if (dtbData != NULL) {
        UINT32 err;
        CHECK(dtbLen > 52U, "Load real adsp_dtb.mdt");
        err = UkeAdspParseMdt(dtbData, dtbLen, UKE_ADSP_DTB_CARVEOUT_BASE, UKE_ADSP_DTB_CARVEOUT_SIZE, &plan);
        CHECK(err == UKE_ADSP_OK, "Parse real adsp_dtb.mdt");
        CHECK(plan.PhNum == 3U && plan.LoadableCount == 1U, "adsp_dtb has 3 phdrs, 1 loadable seg");
        CHECK(plan.RelocSize <= UKE_ADSP_DTB_CARVEOUT_SIZE, "adsp_dtb fits in 512 KiB carveout");
        free(dtbData);
    } else {
        printf("  [SKIP] optional user-supplied ../../firmware/adsp_dtb.mdt not present\n");
    }

    if (adspData != NULL) {
        UINT32 err;
        CHECK(adspLen > 52U, "Load real adsp.mdt");
        err = UkeAdspParseMdt(adspData, adspLen, UKE_ADSP_CARVEOUT_BASE, UKE_ADSP_CARVEOUT_SIZE, &plan);
        CHECK(err == UKE_ADSP_OK, "Parse real adsp.mdt (53 phdrs)");
        CHECK(plan.PhNum == 53U && plan.LoadableCount == 51U, "adsp.mdt has 53 phdrs, 51 loadable segs");
        CHECK(plan.MinPa == 0x9D400000U, "adsp.mdt MinPa == 0x9D400000");
        CHECK(plan.RelocSize <= UKE_ADSP_CARVEOUT_SIZE, "adsp.mdt fits in 69 MiB carveout");
        /* Segment 51 is BSS (filesz == 0, NeedsFile == 0) */
        {
            UINT32 i, foundBss = 0U;
            for (i = 0U; i < plan.LoadableCount; ++i) {
                if (plan.Segments[i].Index == 51U && plan.Segments[i].NeedsFile == 0U) {
                    foundBss = 1U;
                }
            }
            CHECK(foundBss == 1U, "adsp.mdt segment 51 detected as BSS (NeedsFile=0)");
        }
        free(adspData);
    } else {
        printf("  [SKIP] optional user-supplied ../../firmware/adsp.mdt not present\n");
    }
}

static void TestSmp2pAndGlink(void)
{
    static UINT8 smem[0x40000];
    UINT8 tcsr[16];
    UKE_ADSP_PROTO_OPS ops = { 0, MockIpccKick, 0, 0, 0 };
    UKE_ADSP_SMP2P_CTX p2p;
    UKE_ADSP_GLINK_CTX glink;
    static UINT8 pool0[4 * 256];
    static UINT8 pool1[4 * 256];
    UINT32 found = 0U, slaveVal = 0U;
    UINT32 rxOff = 0U, rxSz = 0U, existed = 0U;

    memset(tcsr, 0, sizeof(tcsr));
    InitMockSmem(smem, sizeof(smem));

    /* SMP2P outbound */
    CHECK(UkeAdspSmp2pInit(&p2p, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK, "SMP2P init out 429");
    CHECK(Rd32(smem, p2p.OutOffset) == UKE_ADSP_SMP2P_MAGIC, "SMP2P magic $SMP");
    CHECK(UkeAdspSmp2pPollIn(&p2p, &found, &slaveVal) == UKE_ADSP_OK && found == 0U, "SMP2P in absent initially");

    /* Simulate ADSP creating inbound SMP2P 443 with READY|HANDOVER (0x6) */
    CHECK(UkeAdspSmemAllocUncached(smem, sizeof(smem), tcsr, sizeof(tcsr), &ops,
                                   UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_SMP2P_IN,
                                   UKE_ADSP_SMP2P_ITEM_BYTES, &rxOff, &rxSz, &existed) == UKE_ADSP_OK, "Alloc mock SMP2P in 443");
    Wr32(smem, rxOff + 0x00U, UKE_ADSP_SMP2P_MAGIC);
    Wr32(smem, rxOff + 0x04U, 1U | (1U << 8U));
    Wr32(smem, rxOff + 0x08U, 2U | (0U << 16U));
    Wr32(smem, rxOff + 0x0CU, 16U | (1U << 16U));
    memcpy(smem + rxOff + 0x14U, "slave-kernel", 13);
    Wr32(smem, rxOff + 0x24U, UKE_ADSP_SMP2P_BIT_READY | UKE_ADSP_SMP2P_BIT_HANDOVER);

    CHECK(UkeAdspSmp2pPollIn(&p2p, &found, &slaveVal) == UKE_ADSP_OK, "SMP2P poll in");
    CHECK(found == 1U && slaveVal == 6U, "SMP2P detects READY|HANDOVER (0x6)");

    /* Multi-channel GLINK init */
    CHECK(UkeAdspGlinkInit(&glink, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK, "GLINK init");
    CHECK(UkeAdspGlinkRegisterChannel(&glink, 0U, "IPCRTR", 0U, 256U, 4U, pool0, OnChState, OnChRx, 0) == UKE_ADSP_OK, "Reg IPCRTR");
    CHECK(UkeAdspGlinkRegisterChannel(&glink, 1U, "adsp_apps", 1U, 256U, 4U, pool1, OnChState, OnChRx, 0) == UKE_ADSP_OK, "Reg adsp_apps");

    /* Create mock ADSP RX FIFO 480 and inject VERSION + OPEN("IPCRTR") + OPEN_ACK(2) + OPEN("adsp_apps") + RX_INTENT */
    CHECK(UkeAdspSmemAllocUncached(smem, sizeof(smem), tcsr, sizeof(tcsr), &ops,
                                   UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_GLINK_RX,
                                   0x4000U, &rxOff, &rxSz, &existed) == UKE_ADSP_OK, "Alloc mock GLINK RX 480");
    {
        UINT32 pos = 0U;
        /* CMD_VERSION(1, 0x9) */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_VERSION | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0x9U);
        pos += 8U;
        /* CMD_OPEN(rcid=5, "IPCRTR") */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (5U << 16U));
        Wr32(smem, rxOff + pos + 4U, 7U);
        memcpy(smem + rxOff + pos + 8U, "IPCRTR\0", 7);
        pos += 16U;
        /* CMD_OPEN_ACK(lcid=1) */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN_ACK | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        /* CMD_OPEN(rcid=6, "adsp_apps") */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (6U << 16U));
        Wr32(smem, rxOff + pos + 4U, 10U);
        memcpy(smem + rxOff + pos + 8U, "adsp_apps\0", 10);
        pos += 24U;
        /* CMD_OPEN_ACK(lcid=2) */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN_ACK | (2U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        /* CMD_RX_INTENT(rcid=6, count=1, size=512, riid=10) */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_RX_INTENT | (6U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        Wr32(smem, rxOff + pos + 8U, 512U);
        Wr32(smem, rxOff + pos + 12U, 10U);
        pos += 16U;
        /* CMD_TX_DATA(rcid=6, liid=1, len=4, left=0, "ABCD") */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_TX_DATA | (6U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        Wr32(smem, rxOff + pos + 8U, 4U);
        Wr32(smem, rxOff + pos + 12U, 0U);
        memcpy(smem + rxOff + pos + 16U, "ABCD", 4);
        pos += 24U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);
    }

    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK, "GLINK PollRx");
    CHECK(glink.VersionAgreed == 1U, "GLINK version agreed");
    CHECK(UkeAdspGlinkGetUpMask(&glink) == 0x3U, "Both IPCRTR & adsp_apps UP (mask 0x3)");
    CHECK(gLastRxCh == 1U && gLastRxLen == 4U && memcmp(gLastRxBuf, "ABCD", 4) == 0, "GLINK TX_DATA callback delivered");
    {
        const UINT8 testMsg[8] = { 1,2,3,4,5,6,7,8 };
        CHECK(UkeAdspGlinkTrySend(&glink, 1U, testMsg, 8U) == UKE_ADSP_OK, "GLINK TrySend on adsp_apps");
    }
}

static void TestGprAndQrtrServloc(void)
{
    UKE_GPR_PACKET txp, rxp;
    UINT8 buf[64];
    UINT32 n;
    UKE_ADSP_QRTR_CTX qrtr;
    UKE_ADSP_QRTR_SVC_ENTRY ent;

    memset(&txp, 0, sizeof(txp));
    txp.DstDomain = UKE_GPR_DOMAIN_ADSP;
    txp.SrcDomain = UKE_GPR_DOMAIN_APPS;
    txp.SrcPort   = 0x2000U;
    txp.DstPort   = UKE_GPR_PORT_APM;
    txp.Token     = 42U;
    txp.Opcode    = UKE_GPR_OP_APM_GET_SPF_STATE;
    n = UkeGprEncode(buf, sizeof(buf), &txp, 0, 0);
    CHECK(n == 24U, "GPR encode GET_SPF_STATE == 24 B");
    CHECK(UkeGprDecode(buf, n, &rxp) == UKE_ADSP_OK, "GPR decode roundtrip");
    CHECK(rxp.Opcode == UKE_GPR_OP_APM_GET_SPF_STATE && rxp.Token == 42U && rxp.DstDomain == 2U, "GPR fields match");

    /* QRTR + QCOM_SERVLOC + TFTP(4096) */
    UkeAdspQrtrInit(&qrtr, MockQrtrTx, 0, 0);
    CHECK(UkeAdspQrtrStart(&qrtr) == UKE_ADSP_OK, "QRTR start sends HELLO + SERVLOC(64) + TFTP(4096)");
    CHECK(gQrtrTxCount == 3U, "QRTR start emitted 3 packets");

    /* Inject ADSP HELLO + NEW_SERVER(SSC=400, inst=1, node=5, port=17) */
    {
        UINT8 pkt[52];
        memset(pkt, 0, sizeof(pkt));
        Wr32(pkt, 0, 1U); Wr32(pkt, 4, UKE_ADSP_QRTR_TYPE_HELLO);
        Wr32(pkt, 8, 5U); Wr32(pkt, 12, UKE_ADSP_QRTR_PORT_CTRL);
        Wr32(pkt, 20, 20U); Wr32(pkt, 24, UKE_ADSP_QRTR_NODE_BCAST); Wr32(pkt, 28, UKE_ADSP_QRTR_PORT_CTRL);
        Wr32(pkt, 32, UKE_ADSP_QRTR_TYPE_HELLO);
        CHECK(UkeAdspQrtrReceive(&qrtr, pkt, 52U) == UKE_ADSP_OK && qrtr.HelloReceived == 1U && qrtr.RemoteNode == 5U, "QRTR HELLO rx");

        Wr32(pkt, 4, UKE_ADSP_QRTR_TYPE_NEW_SERVER);
        Wr32(pkt, 32, UKE_ADSP_QRTR_TYPE_NEW_SERVER);
        Wr32(pkt, 36, 400U); /* SSC QMI 400 */
        Wr32(pkt, 40, 1U);
        Wr32(pkt, 44, 5U);
        Wr32(pkt, 48, 17U);
        CHECK(UkeAdspQrtrReceive(&qrtr, pkt, 52U) == UKE_ADSP_OK, "QRTR NEW_SERVER(400) rx");
        CHECK(UkeAdspQrtrLookup(&qrtr, 400U, 0xFFFFFFFFU, &ent) == UKE_ADSP_OK && ent.Node == 5U && ent.Port == 17U, "QRTR lookup SSC 400");
    }

    /* Inject SERVREG_LOC GET_DOMAIN_LIST("avs/audio") to port 1 */
    {
        UINT8 qmiReq[32];
        UINT8 qrtrPkt[64];
        const char *svc = "avs/audio";
        UINT32 slen = (UINT32)strlen(svc);
        UINT32 qmiLen = 7U + 3U + slen;
        UINT32 wireLen = 32U + ((qmiLen + 3U) & ~3U);
        memset(qmiReq, 0, sizeof(qmiReq));
        qmiReq[0] = 0U; /* QMI_REQUEST */
        qmiReq[1] = 7U; qmiReq[2] = 0U; /* txn = 7 */
        qmiReq[3] = 0x21U; qmiReq[4] = 0U; /* GET_DOMAIN_LIST */
        qmiReq[5] = (UINT8)(3U + slen); qmiReq[6] = 0U;
        qmiReq[7] = 0x01U; qmiReq[8] = (UINT8)slen; qmiReq[9] = 0U;
        memcpy(qmiReq + 10U, svc, slen);

        memset(qrtrPkt, 0, sizeof(qrtrPkt));
        Wr32(qrtrPkt, 0, 1U); Wr32(qrtrPkt, 4, UKE_ADSP_QRTR_TYPE_DATA);
        Wr32(qrtrPkt, 8, 5U); Wr32(qrtrPkt, 12, 99U);
        Wr32(qrtrPkt, 20, qmiLen);
        Wr32(qrtrPkt, 24, 1U); Wr32(qrtrPkt, 28, UKE_ADSP_QRTR_SERVLOC_PORT);
        memcpy(qrtrPkt + 32U, qmiReq, qmiLen);

        CHECK(UkeAdspQrtrReceive(&qrtr, qrtrPkt, wireLen) == UKE_ADSP_OK, "QRTR SERVLOC request rx");
        CHECK(qrtr.ServlocReqs == 1U && qrtr.ServlocAnswers == 1U, "SERVLOC answered avs/audio");
        CHECK(gQrtrLastTxLen > 50U && gQrtrLastTx[32] == 2U && gQrtrLastTx[33] == 7U, "SERVLOC QMI response hdr valid");
    }
}

static void TestFastRpcSmq(void)
{
    static UINT8 dma[16384];
    UINT8 msgWire[UKE_FASTRPC_SMQ_MSG_BYTES];
    UKE_FASTRPC_PACK_PLAN plan;
    UINT32 bufLen[UKE_FASTRPC_MAX_BUFS] = { 0 };
    UINT32 bufOff[UKE_FASTRPC_MAX_BUFS] = { 0 };
    UINT8  ioData[256];
    UINT64 baseIova = (4ULL << 32) | 0x10000000ULL;
    UINT64 ctx = UkeFastRpcMakeCtx(7U, 1U, UKE_FASTRPC_PD_SENSORS);
    UINT32 sc  = UKE_FASTRPC_SCALARS(4U, 2U, 2U); /* adsp_listener_next2 */

    memset(ioData, 0, sizeof(ioData));
    Wr32(ioData, 0U, 0x11223344U);
    memcpy(ioData + 16U, "HELLO", 5U);
    bufLen[0] = 16U; bufOff[0] = 0U;
    bufLen[1] = 5U;  bufOff[1] = 16U;
    bufLen[2] = 16U; bufOff[2] = 32U;
    bufLen[3] = 32U; bufOff[3] = 48U;

    CHECK(ctx == ((7ULL << 16U) | (1ULL << 8U) | 2ULL), "FastRPC ctx encodes seq|idx|SENSORS_PD(2)");
    CHECK(UkeFastRpcPackInvoke(dma, baseIova, sizeof(dma), 1, 2348, ctx, UKE_FASTRPC_STATIC_HANDLE_LISTENER, sc,
                               bufLen, bufOff, ioData, sizeof(ioData), msgWire, &plan) == 1, "FastRPC pack succeeds");
    CHECK(plan.InBufs == 2U && plan.OutBufs == 2U && plan.PktSize == 4096U, "FastRPC plan 2in/2out 4KiB page");
    CHECK(Rd32(msgWire, 0U) == 1U && Rd32(msgWire, 16U) == 3U && Rd32(msgWire, 20U) == sc, "FastRPC msg header fields");
    CHECK(Rd32(msgWire, 4U) == 2348U, "SMQ keeps the issuing thread separate from the attached client ID");
    CHECK(Rd32(msgWire, 24U) == 0x10000000U && Rd32(msgWire, 28U) == 4U && Rd32(msgWire, 32U) == 4096U, "FastRPC msg IOVA+size");
    CHECK(Rd32(dma, plan.DmaOff[0]) == 0x11223344U, "FastRPC inbuf[0] copied at 128B aligned offset");
    CHECK(memcmp(dma + plan.DmaOff[1], "HELLO", 5U) == 0, "FastRPC inbuf[1] copied");

    /* Simulate DSP writing output buffers & returning response */
    Wr32(dma, plan.DmaOff[2], 0xAABBCCDDU);
    memcpy(dma + plan.DmaOff[3], "WORLD!", 6U);
    CHECK(UkeFastRpcUnpackOutbufs(dma, sizeof(dma), &plan, bufOff, ioData, sizeof(ioData)) == 1, "FastRPC unpack succeeds");
    CHECK(Rd32(ioData, 32U) == 0xAABBCCDDU && memcmp(ioData + 48U, "WORLD!", 6U) == 0, "FastRPC outbufs copied back");

    /* Response parser + PD exit notification sentinel filter */
    {
        UINT8 rspWire[12];
        UKE_FASTRPC_SMQ_RSP rsp;
        Wr32(rspWire, 0U, (UINT32)(UKE_FASTRPC_PD_NOTIFY_CTX & 0xFFFFFFFFULL));
        Wr32(rspWire, 4U, 0U);
        Wr32(rspWire, 8U, 0U);
        CHECK(UkeFastRpcParseRsp(rspWire, sizeof(rspWire), &rsp) == 1 && rsp.IsPdNotify == 1U, "FastRPC detects 0xABCDABCD sentinel");

        Wr32(rspWire, 0U, (UINT32)(ctx & 0xFFFFFFFFULL));
        Wr32(rspWire, 4U, (UINT32)(ctx >> 32U));
        Wr32(rspWire, 8U, 0U);
        CHECK(UkeFastRpcParseRsp(rspWire, sizeof(rspWire), &rsp) == 1 && rsp.IsPdNotify == 0U && rsp.Ctx == ctx && rsp.Retval == 0, "FastRPC parses normal rsp");
    }
}

static void TestFastRpcConcurrentListener(void)
{
    UKE_FASTRPC_SLOT slots[UKE_FASTRPC_SLOT_COUNT] = {0};
    UINT32 listenerLens[UKE_FASTRPC_MAX_BUFS] = {16U, 10000U, 16U, 4096U};
    UINT32 bytes = UkeFastRpcPacketBytes(UKE_FASTRPC_SCALARS(4U, 2U, 2U), listenerLens);
    UKE_FASTRPC_SMQ_RSP rsp = {0};
    int listener = UkeFastRpcReserve(slots, bytes, 11U, UKE_FASTRPC_PD_SENSORS);
    int peer = UkeFastRpcReserve(slots, UKE_FASTRPC_PAGE_SIZE, 12U, UKE_FASTRPC_PD_ROOT);
    CHECK(bytes == 16384U && listener >= 0 && peer >= 0 && listener != peer,
          "Pending sensors next2 leaves a peer invoke slot available");
    if (listener < 0 || peer < 0) return;
    CHECK(slots[peer].Offset >= slots[listener].Offset + bytes, "Peer uses disjoint DMA pages");
    rsp.Ctx = slots[peer].Ctx;
    rsp.Retval = 77;
    {
        UINT8 wire[24] = {0};
        Wr32(wire, 0U, (UINT32)rsp.Ctx);
        Wr32(wire, 4U, (UINT32)(rsp.Ctx >> 32U));
        Wr32(wire, 8U, 77U);
        Wr32(wire, 12U, 1U);
        Wr32(wire, 20U, 2U);
        CHECK(UkeFastRpcParseRsp(wire, sizeof(wire), &rsp) && UkeFastRpcDeliver(slots, &rsp) == peer &&
              !slots[peer].Done, "Early response preserves DSP ownership");
        Wr32(wire, 12U, 3U);
        CHECK(UkeFastRpcParseRsp(wire, sizeof(wire), &rsp) && rsp.Flags == 3U,
              "v2 COMPLETE_SIGNAL decoded");
    }
    CHECK(UkeFastRpcDeliver(slots, &rsp) == peer && slots[peer].Retval == 77 && !slots[listener].Done,
          "Peer reply completes while listener has no reply");
    UkeFastRpcRelease(&slots[peer], 1);
    UkeFastRpcRelease(&slots[listener], 1);
    CHECK(slots[listener].Abandoned && slots[listener].Ctx != 0ULL,
          "Cancel does not reuse DSP-owned listener buffer");
    peer = UkeFastRpcReserve(slots, UKE_FASTRPC_PAGE_SIZE, 13U, UKE_FASTRPC_PD_ROOT);
    if (peer < 0) { CHECK(0, "Peer can run after another caller cancels"); return; }
    CHECK(slots[peer].Offset >= bytes && UkeFastRpcDeliver(slots, &rsp) == -1,
          "Late duplicate from previous peer cannot complete replacement");
    rsp.Ctx = slots[listener].Ctx;
    CHECK(UkeFastRpcDeliver(slots, &rsp) == listener && !slots[listener].Ctx && !slots[peer].Done,
          "Late response releases only the abandoned listener");
    UkeFastRpcRelease(&slots[peer], 0);
    CHECK(UkeFastRpcReserve(slots, UKE_FASTRPC_DMA_BYTES, 14U, UKE_FASTRPC_PD_ROOT) >= 0 &&
          UkeFastRpcReserve(slots, UKE_FASTRPC_PAGE_SIZE, 15U, UKE_FASTRPC_PD_ROOT) < 0,
          "Full-size single-call ABI works and rejects overlapping allocations");
    listenerLens[0] = 0xFFFFFFFFU;
    CHECK(!UkeFastRpcPacketBytes(UKE_FASTRPC_SCALARS(4U, 2U, 2U), listenerLens),
          "Oversized packet cannot wrap the DMA range check");
}

static void TestP1W2Hardening(void)
{
    static UINT8 smem[0x40000];
    UINT8 tcsr[16];
    UKE_ADSP_PROTO_OPS ops = { 0, MockIpccKick, 0, 0, 0 };
    UKE_ADSP_GLINK_CTX glink;
    static UINT8 pool0[4 * 64];
    UINT32 rxOff = 0U, rxSz = 0U, existed = 0U;

    memset(tcsr, 0, sizeof(tcsr));
    InitMockSmem(smem, sizeof(smem));

    /* ADSP-F1: reject Sc >> 29 bits and pre-validate outBufs bounds */
    {
        UINT32 bufLen[UKE_FASTRPC_MAX_BUFS] = { 16U, 0U, 32U, 0U };
        UINT32 bufOff[UKE_FASTRPC_MAX_BUFS] = { 0U, 0U, 64U, 0U };
        UINT32 validSc = UKE_FASTRPC_SCALARS(1U, 1U, 1U);
        UINT32 badTopSc = validSc | (1U << 29U);
        CHECK(UkeFastRpcPacketBytes(badTopSc, bufLen) == 0U, "ADSP-F1 rejects Sc bits [31:29]");
        CHECK(UkeFastRpcValidateOutbufs(badTopSc, bufLen, bufOff, 256U) == 0, "ADSP-F1 ValidateOutbufs rejects Sc[31:29]");
        bufLen[1] = 32U; bufOff[1] = 64U; /* outbuf[0] is index 1 for 1in/1out */
        CHECK(UkeFastRpcValidateOutbufs(validSc, bufLen, bufOff, 96U) == 1, "ADSP-F1 accepts valid outBufs");
        CHECK(UkeFastRpcValidateOutbufs(validSc, bufLen, bufOff, 95U) == 0, "ADSP-F1 rejects outBufs exceeding cap");
        bufOff[1] = 0xFFFFFFF0U;
        CHECK(UkeFastRpcValidateOutbufs(validSc, bufLen, bufOff, 256U) == 0, "ADSP-F1 rejects wrapping outBufs offset");
    }

    /* Setup GLINK with RX FIFO 480 already present before init (tests ADSP-G6 + ADSP-G3 reload CLOSE ch 4) */
    CHECK(UkeAdspGlinkInit(&glink, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK, "P1-W2 GLINK init");
    CHECK(UkeAdspSmemAllocUncached(smem, sizeof(smem), tcsr, sizeof(tcsr), &ops,
                                   UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_GLINK_RX,
                                   0x4000U, &rxOff, &rxSz, &existed) == UKE_ADSP_OK, "P1-W2 alloc RX 480");
    /* Simulate live reload with tx_tail=8: should emit CMD_CLOSE for LocalCid 1..4 including FastRPC ch 4 */
    Wr32(smem, glink.DescOffset + 0x00U, 8U);
    Wr32(smem, glink.DescOffset + 0x04U, 8U);
    CHECK(UkeAdspGlinkInit(&glink, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK, "P1-W2 GLINK live reload");
    CHECK(glink.RxFifoSize == 0x4000U, "ADSP-G6 queries item 480 size during init");
    CHECK(glink.TxMsgs >= 5U, "ADSP-G3 reload sends CMD_CLOSE(1..4) + CMD_VERSION");
    {
        /* 4th CMD_CLOSE starts at tx offset 8 + 3*8 = 32 */
        UINT32 w0 = Rd32(smem, glink.TxFifoOffset + 32U);
        CHECK((w0 & 0xFFFFU) == UKE_ADSP_GLINK_CMD_CLOSE && ((w0 >> 16U) & 0xFFFFU) == 4U,
              "ADSP-G3 reload emits CMD_CLOSE for LocalCid 4 (FastRPC)");
    }

    /* ADSP-G6: GlinkTxAvail returns 0 when tx_tail >= TxFifoSize */
    Wr32(smem, glink.DescOffset + 0x00U, 0xFFFF0000U);
    CHECK(UkeAdspGlinkRegisterChannel(&glink, 0U, "testch", 0U, 64U, 4U, pool0, OnChState, OnChRx, 0) == UKE_ADSP_OK, "P1-W2 reg testch");
    /* Restore tx_tail = tx_head so subsequent commands can transmit */
    Wr32(smem, glink.DescOffset + 0x00U, Rd32(smem, glink.DescOffset + 0x04U));

    /* Bring up channel 0, then send count=70 RX_INTENT followed by valid CMD_TX_DATA, then oversized TX_DATA */
    {
        UINT32 pos = 0U;
        UINT32 k;
        Wr32(smem, glink.DescOffset + 0x08U, 0U);
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_VERSION | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0x9U);
        pos += 8U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 7U);
        memcpy(smem + rxOff + pos + 8U, "testch\0", 7);
        pos += 16U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN_ACK | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        /* ADSP-G4: CMD_RX_INTENT with count=70 (> 64) must skip full 8 + 70*8 = 568 bytes */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_RX_INTENT | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 70U);
        for (k = 0U; k < 70U; ++k) {
            Wr32(smem, rxOff + pos + 8U + (k * 8U), 128U);
            Wr32(smem, rxOff + pos + 12U + (k * 8U), 100U + k);
        }
        pos += 8U + (70U * 8U);
        /* Immediately follow with valid TX_DATA "OK!" to verify FIFO stayed aligned */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_TX_DATA | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        Wr32(smem, rxOff + pos + 8U, 3U);
        Wr32(smem, rxOff + pos + 12U, 0U);
        memcpy(smem + rxOff + pos + 16U, "OK!", 3);
        pos += 24U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);

        gLastRxLen = 0U;
        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK, "ADSP-G4 PollRx after count=70 RX_INTENT");
        CHECK(gLastRxLen == 3U && memcmp(gLastRxBuf, "OK!", 3) == 0,
              "ADSP-G4 FIFO stayed aligned after count>64 RX_INTENT");
    }

    /* ADSP-G5: Oversized TX_DATA (80 B > 64 B intent) must NOT deliver truncated data to OnRx */
    {
        UINT32 pos = Rd32(smem, glink.DescOffset + 0x0CU);
        UINT8 big[80];
        memset(big, 0x5A, sizeof(big));
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_TX_DATA | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        Wr32(smem, rxOff + pos + 8U, 80U);
        Wr32(smem, rxOff + pos + 12U, 0U);
        memcpy(smem + rxOff + pos + 16U, big, 80U);
        pos += 16U + 80U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);

        gLastRxLen = 0U;
        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK, "ADSP-G5 PollRx on oversized TX_DATA");
        CHECK(gLastRxLen == 0U, "ADSP-G5 dropped oversized TX_DATA instead of delivering truncated payload");
    }

    /* ADSP-G2: Corrupt CMD_TX_DATA chunkSz=0xFFFFFFF0 must return ERR_CORRUPT (no 32-bit wrap) */
    {
        UINT32 pos = Rd32(smem, glink.DescOffset + 0x0CU);
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_TX_DATA | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        Wr32(smem, rxOff + pos + 8U, 0xFFFFFFF0U);
        Wr32(smem, rxOff + pos + 12U, 0U);
        pos += 16U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);

        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_ERR_CORRUPT, "ADSP-G2 rejects 32-bit wrapping chunkSz");
        CHECK(glink.InPollRx == 0U, "ADSP-G1 clears InPollRx on error exit");
    }
}

static void TestP3W2Maturation(void)
{
    /* 1. FastRPC per-client quotas (ADSP-F4), DspEpoch (ADSP-F5), flags/dup checks (ADSP-F6) */
    {
        UKE_FASTRPC_SLOT slots[UKE_FASTRPC_SLOT_COUNT];
        UKE_FASTRPC_ALLOC_STATS stats;
        UKE_FASTRPC_SMQ_RSP rsp;
        int s0, s1, s2, wasAb = 0;

        memset(slots, 0, sizeof(slots));
        memset(&stats, 0, sizeof(stats));

        s0 = UkeFastRpcReserveEx(slots, 4096U, 1U, 2U, 1U, 42U, 2U, 8192U, &stats);
        s1 = UkeFastRpcReserveEx(slots, 4096U, 2U, 2U, 1U, 42U, 2U, 8192U, &stats);
        s2 = UkeFastRpcReserveEx(slots, 4096U, 3U, 2U, 1U, 42U, 2U, 8192U, &stats);
        CHECK(s0 >= 0 && s1 >= 0 && s2 == -2 && stats.QuotaRejects == 1U,
              "ADSP-F4 enforces per-client slot/DMA quota");

        /* Different client handle (99) still gets a slot cleanly */
        s2 = UkeFastRpcReserveEx(slots, 4096U, 4U, 2U, 1U, 99U, 2U, 8192U, &stats);
        CHECK(s2 >= 0 && stats.ActiveSlots == 3U && stats.PeakActiveSlots == 3U,
              "ADSP-F4 isolates quotas across clients");

        /* Early/non-final Flags != 0 && != 3 matches slot without setting Done */
        memset(&rsp, 0, sizeof(rsp));
        rsp.Ctx = slots[s0].Ctx;
        rsp.Retval = 0;
        rsp.Flags = 1U;
        CHECK(UkeFastRpcDeliverEx(slots, &rsp, 1U, &stats, &wasAb) == s0 && slots[s0].Done == 0U,
              "ADSP-F6 early response preserves DSP ownership without setting Done");

        /* Stale DspEpoch (current=2, slot=1) must be dropped */
        rsp.Flags = 0U;
        CHECK(UkeFastRpcDeliverEx(slots, &rsp, 2U, &stats, &wasAb) == -1 && stats.StaleEpochDrops == 1U,
              "ADSP-F5 drops stale-epoch replies");

        /* Valid epoch delivers once; duplicate reply dropped */
        CHECK(UkeFastRpcDeliverEx(slots, &rsp, 1U, &stats, &wasAb) == s0 && slots[s0].Done == 1U,
              "ADSP-F5 delivers matching-epoch reply");
        CHECK(UkeFastRpcDeliverEx(slots, &rsp, 1U, &stats, &wasAb) == -1 && stats.DuplicateReplies == 1U,
              "ADSP-F6 drops duplicate reply");
    }

    /* 2. 4-Tier ADSP Recovery State Machine & Zero DMA-UAF Invariant */
    {
        UKE_ADSP_RECOVERY_CTX rec;
        UKE_FASTRPC_SLOT slots[UKE_FASTRPC_SLOT_COUNT];
        UKE_FASTRPC_ALLOC_STATS stats;
        UKE_FASTRPC_SMQ_RSP rsp;
        int s0, wasAb = 0;

        memset(slots, 0, sizeof(slots));
        memset(&stats, 0, sizeof(stats));
        UkeAdspRecoveryInit(&rec);
        CHECK(rec.State == UKE_ADSP_REC_HEALTHY && rec.DspEpoch == 1U && UkeAdspRecoveryAllowsNewIoctl(&rec) == 1,
              "Recovery starts HEALTHY epoch 1");

        /* Tier 1: Abandon slot -> DMA stays quarantined -> late reply reclaims -> HEALTHY */
        s0 = UkeFastRpcReserveEx(slots, 4096U, 10U, 2U, rec.DspEpoch, 7U, 4U, 65536U, &stats);
        UkeFastRpcReleaseEx(&slots[s0], 1, 1000ULL);
        UkeAdspRecoveryOnInvokeAbandoned(&rec, slots, 1050ULL);
        CHECK(rec.State == UKE_ADSP_REC_TIER1_REQ_RECOVER && rec.ActiveAbandoned == 1U && rec.OldestAbandonedMs == 50ULL,
              "Tier 1 tracks abandoned slot & age");
        CHECK(slots[s0].Ctx != 0ULL && slots[s0].Abandoned == 1U, "Zero DMA-UAF: abandoned slot stays reserved");

        memset(&rsp, 0, sizeof(rsp));
        rsp.Ctx = slots[s0].Ctx;
        rsp.Retval = 0;
        CHECK(UkeFastRpcDeliverEx(slots, &rsp, rec.DspEpoch, &stats, &wasAb) == s0 && wasAb == 1 && slots[s0].Ctx == 0ULL,
              "Late DSP reply safely reclaims abandoned slot");
        UkeAdspRecoveryOnLateReplyReclaimed(&rec, slots, 1100ULL);
        CHECK(rec.State == UKE_ADSP_REC_HEALTHY && rec.ActiveAbandoned == 0U, "Reclaimed late reply restores HEALTHY");

        /* Tier 3 PD crash blocks new IOCTLs; Tier 4 SSR without DMA isolation -> DEGRADED_SAFE (slots NOT freed!) */
        s0 = UkeFastRpcReserveEx(slots, 4096U, 11U, 2U, rec.DspEpoch, 7U, 4U, 65536U, &stats);
        UkeFastRpcReleaseEx(&slots[s0], 1, 2000ULL);
        UkeAdspRecoveryOnGlinkDisconnect(&rec, 1U);
        CHECK(rec.State == UKE_ADSP_REC_TIER3_GLINK_RECOVER && UkeAdspRecoveryAllowsNewIoctl(&rec) == 0,
              "Tier 3 PD crash blocks new IOCTLs");

        UkeAdspRecoveryBeginSsr(&rec);
        CHECK(UkeAdspRecoveryCompleteSsr(&rec, slots, 0U) == 0 && rec.State == UKE_ADSP_REC_DEGRADED_SAFE &&
              slots[s0].Ctx != 0ULL,
              "Zero DMA-UAF: SSR without DMA isolation enters DEGRADED_SAFE and retains quarantined slot");

        CHECK(UkeAdspRecoveryCompleteSsr(&rec, slots, 1U) == 1 && rec.State == UKE_ADSP_REC_HEALTHY &&
              slots[s0].Ctx == 0ULL && rec.DspEpoch == 2U,
              "SSR with confirmed SMMU/DSP isolation reclaims slots and bumps DspEpoch");
    }

    /* 3. GLINK intent ACK routing, CLOSE state reset and OPEN deduplication. */
    {
        static UINT8 smem[0x40000];
        UINT8 tcsr[16];
        static UINT8 pool[4 * 64];
        UKE_ADSP_GLINK_CTX glink;
        UKE_ADSP_PROTO_OPS ops = { 0, MockIpccKick, 0, 0, 0 };
        UINT32 rxOff = 0U, rxSz = 0U, existed = 0U, pos = 0U;

        memset(tcsr, 0, sizeof(tcsr));
        InitMockSmem(smem, sizeof(smem));
        CHECK(UkeAdspGlinkInit(&glink, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK,
              "P3W2 GlinkInit");
        CHECK(UkeAdspSmemAllocUncached(smem, sizeof(smem), tcsr, sizeof(tcsr), &ops,
                                       UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_GLINK_RX,
                                       0x4000U, &rxOff, &rxSz, &existed) == UKE_ADSP_OK, "P3W2 alloc RX 480");
        CHECK(UkeAdspGlinkInit(&glink, smem, sizeof(smem), tcsr, sizeof(tcsr), 0, 0, &ops) == UKE_ADSP_OK,
              "P3W2 GlinkInit with RX");
        CHECK(UkeAdspGlinkRegisterChannel(&glink, 0U, "testch", 1U, 64U, 4U, pool, OnChState, OnChRx, 0) == UKE_ADSP_OK,
              "P3W2 RegisterChannel");

        rxOff = glink.RxFifoOffset;
        pos = 0U;
        Wr32(smem, glink.DescOffset + 0x08U, 0U);
        /* Open channel (RemoteCid=9, LocalCid=1) + OPEN_ACK -> posts local intents */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_VERSION_ACK | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, UKE_ADSP_GLINK_LOCAL_FEATS);
        pos += 8U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 7U);
        memcpy(smem + rxOff + pos + 8U, "testch\0", 7);
        pos += 16U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN_ACK | (1U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        /* Duplicate unknown opens should dedup in UnknownNames */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (12U << 16U));
        Wr32(smem, rxOff + pos + 4U, 4U);
        memcpy(smem + rxOff + pos + 8U, "PMI\0", 4);
        pos += 16U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_OPEN | (13U << 16U));
        Wr32(smem, rxOff + pos + 4U, 4U);
        memcpy(smem + rxOff + pos + 8U, "PMI\0", 4);
        pos += 16U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);
        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK, "P3W2 PollRx open+dedup");
        CHECK(glink.Channels[0].Up == 1U && glink.Channels[0].LocalIntents[3].State == UKE_ADSP_INTENT_POSTED,
              "P3W2 channel UP and initial credits posted");
        CHECK(strcmp(glink.UnknownNames, "PMI") == 0, "ADSP-G11 deduplicates repeated unknown names");

        /* ADSP-G7: RX_INTENT_ACK matches RemoteCid */
        glink.Channels[0].IntentReqPending = 1U;
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_RX_INTENT_ACK | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 1U);
        pos += 8U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);
        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK &&
              glink.Channels[0].IntentReqAck == UKE_ADSP_INTENT_ACK_GRANTED,
              "ADSP-G7 RX_INTENT_ACK matches RemoteCid and waits for the advertisement");

        /* ADSP-G8: CMD_CLOSE resets full channel state so clean reopen works */
        Wr32(smem, rxOff + pos + 0U, (UINT32)UKE_ADSP_GLINK_CMD_CLOSE | (9U << 16U));
        Wr32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        Wr32(smem, glink.DescOffset + 0x0CU, pos);
        CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK, "ADSP-G8 PollRx CMD_CLOSE");
        CHECK(glink.Channels[0].Up == 0U && glink.Channels[0].LocalOpenSent == 0U &&
              glink.Channels[0].LocalIntents[0].State == UKE_ADSP_INTENT_UNPOSTED && glink.Channels[0].RemoteCid == 0U,
              "ADSP-G8 CMD_CLOSE resets full per-channel state");
    }

    /* QRTR HELLO recovery: if initial UkeAdspQrtrStart failed (no intents yet), peer HELLO triggers HELLO send */
    {
        UKE_ADSP_QRTR_CTX qrtr;
        UINT8 peerHello[52];
        UINT32 txBefore;

        UkeAdspQrtrInit(&qrtr, 0, 0, 0);
        CHECK(UkeAdspQrtrStart(&qrtr) != UKE_ADSP_OK && qrtr.HelloSent == 0U,
              "QRTR start fails cleanly when TX unavailable");

        /* Now attach live TX callback and deliver peer HELLO (node=5) */
        qrtr.TxFn = MockQrtrTx;
        txBefore = gQrtrTxCount;
        memset(peerHello, 0, sizeof(peerHello));
        Wr32(peerHello, 0U, 1U);
        Wr32(peerHello, 4U, UKE_ADSP_QRTR_TYPE_HELLO);
        Wr32(peerHello, 8U, 5U);
        Wr32(peerHello, 12U, UKE_ADSP_QRTR_PORT_CTRL);
        Wr32(peerHello, 20U, UKE_ADSP_QRTR_CTRL_BYTES);
        Wr32(peerHello, 24U, UKE_ADSP_QRTR_NODE_BCAST);
        Wr32(peerHello, 28U, UKE_ADSP_QRTR_PORT_CTRL);
        Wr32(peerHello, 32U, UKE_ADSP_QRTR_TYPE_HELLO);
        CHECK(UkeAdspQrtrReceive(&qrtr, peerHello, sizeof(peerHello)) == UKE_ADSP_OK, "QRTR peer HELLO rx");
        CHECK(qrtr.HelloReceived == 1U && qrtr.RemoteNode == 5U && qrtr.HelloSent == 1U,
              "QRTR peer HELLO retries local UkeAdspQrtrStart so peer broadcasts NEW_SERVER");
        CHECK(gQrtrTxCount >= txBefore + 3U, "QRTR sent HELLO + SERVLOC + TFTP announcements");
    }
}

#include "../../common/include/uke/ipcc_lpass.h"

enum { TEST_TX = 32, TEST_RX = 1056, TEST_FIFO = 1024, TEST_FASTRPC = 3, TEST_REMOTE_CID = 9 };

static UINT64 MockNowMs(void *ctx)
{
    return *(const UINT64 *)ctx;
}

static void TestGlinkProgressAndFatal(void)
{
    UINT8 smem[TEST_RX + TEST_FIFO] = { 0 };
    UINT8 pool[64];
    const UINT8 request[24] = { 0 };
    UKE_ADSP_GLINK_CTX glink = { 0 };
    UINT64 now = 0U;
    UINT32 pos = 0U, i, head, txCount;
    UKE_ADSP_GLINK_CH *ch = &glink.Channels[TEST_FASTRPC];

    glink.SmemBase = smem;
    glink.TxFifoOffset = TEST_TX;
    glink.RxFifoOffset = TEST_RX;
    glink.TxFifoSize = glink.RxFifoSize = TEST_FIFO;
    glink.Ops.NowMs = MockNowMs;
    glink.Ops.UserCtx = &now;
    CHECK(UkeAdspGlinkRegisterChannel(&glink, TEST_FASTRPC, "fastrpcglink-apps-dsp",
              0U, sizeof(pool), 1U, pool, OnChState, OnChRx, NULL) == UKE_ADSP_OK, "register FastRPC");
    ch->RemoteCid = TEST_REMOTE_CID;
    ch->Up = ch->RemoteOpen = ch->LocalOpenAcked = 1U;
    OnChState(NULL, TEST_FASTRPC, 1U);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && ch->LocalIntents[0].State == UKE_ADSP_INTENT_POSTED,
          "initial local intent posted");

    for (i = 0U; i < UKE_ADSP_GLINK_RX_BATCH; ++i) {
        Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_SIGNALS);
        pos += 8U;
    }
    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_TX_DATA | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 1U);
    Wr32(smem, TEST_RX + pos + 8U, 16U);
    smem[TEST_RX + pos + 16U] = 0x55U;
    pos += 32U;
    Wr32(smem, 12U, pos);
    gLastRxLen = 0U;
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && glink.MoreRxPending == 1U &&
          Rd32(smem, 8U) == pos - 32U && gLastRxLen == 0U, "yield after 64 frames with FastRPC data pending");

    /* Leave space for DONE, but not for the 16-byte non-reuse advertisement. */
    head = Rd32(smem, 4U);
    Wr32(smem, 0U, head + UKE_ADSP_GLINK_FIFO_RESERVE + 8U);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && glink.MoreRxPending == 0U &&
          Rd32(smem, 8U) == pos && gLastRxCh == TEST_FASTRPC && gLastRxLen == 16U && gLastRxBuf[0] == 0x55U,
          "worker continuation delivers frame 65");
    CHECK((Rd32(smem, TEST_TX + head) & 0xFFFFU) == UKE_ADSP_GLINK_CMD_RX_DONE &&
          ch->LocalIntents[0].State == UKE_ADSP_INTENT_UNPOSTED, "DONE commits while re-post stays pending");
    head = Rd32(smem, 4U);
    Wr32(smem, 0U, head);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && ch->LocalIntents[0].State == UKE_ADSP_INTENT_POSTED &&
          (Rd32(smem, TEST_TX + head) & 0xFFFFU) == UKE_ADSP_GLINK_CMD_RX_INTENT,
          "re-post retried when FIFO space returns");

    head = Rd32(smem, 4U);
    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_RX_INTENT_REQ | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, sizeof(request));
    pos += 8U;
    Wr32(smem, 12U, pos);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK &&
          (Rd32(smem, TEST_TX + head) & 0xFFFFU) == UKE_ADSP_GLINK_CMD_RX_INTENT_ACK &&
          Rd32(smem, TEST_TX + head + 4U) == 0U, "already advertised local credit cannot satisfy a new request");

    txCount = glink.TxMsgs;
    CHECK(UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_AGAIN &&
          ch->IntentReqPending && ch->IntentReqSize == sizeof(request) && glink.TxMsgs == txCount + 1U,
          "no remote credit starts one bounded request");
    now = UKE_ADSP_GLINK_INTENT_WAIT_MS - 1U;
    CHECK(UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_AGAIN &&
          glink.TxMsgs == txCount + 1U, "no duplicate request before deadline");
    ++now;
    CHECK(UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_AGAIN &&
          glink.TxMsgs == txCount + 2U, "retry after missing ACK");

    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_RX_INTENT_ACK | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 0U);
    pos += 8U;
    Wr32(smem, 12U, pos);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && ch->IntentReqAck == UKE_ADSP_INTENT_ACK_REJECTED,
          "peer denial recorded");
    now += UKE_ADSP_GLINK_INTENT_RETRY_MS - 1U;
    CHECK(UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_AGAIN &&
          glink.TxMsgs == txCount + 2U, "rejected request observes short backoff");
    ++now;
    CHECK(UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_AGAIN &&
          glink.TxMsgs == txCount + 3U, "rejected request retries");

    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_RX_INTENT_ACK | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 1U);
    pos += 8U;
    Wr32(smem, 12U, pos);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && ch->IntentReqPending &&
          ch->IntentReqAck == UKE_ADSP_INTENT_ACK_GRANTED, "positive ACK alone does not supply a credit");
    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_RX_INTENT | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 1U);
    Wr32(smem, TEST_RX + pos + 8U, sizeof(request));
    Wr32(smem, TEST_RX + pos + 12U, 42U);
    pos += 16U;
    Wr32(smem, 12U, pos);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && !ch->IntentReqPending &&
          UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_OK,
          "adequate remote advertisement resumes sending");

    glink.NegotiatedFeatures = UKE_ADSP_GLINK_FEAT_REUSE;
    head = Rd32(smem, 4U);
    Wr32(smem, 0U, head + UKE_ADSP_GLINK_FIFO_RESERVE);
    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_TX_DATA | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 1U);
    Wr32(smem, TEST_RX + pos + 8U, 16U);
    pos += 32U;
    Wr32(smem, 12U, pos);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && Rd32(smem, 4U) == head &&
          ch->LocalIntents[0].State == UKE_ADSP_INTENT_DONE_REUSE,
          "full TX FIFO retains reusable completion without dropping it");
    Wr32(smem, 0U, head);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && Rd32(smem, 4U) == head + 8U &&
          (Rd32(smem, TEST_TX + head) & 0xFFFFU) == UKE_ADSP_GLINK_CMD_RX_DONE_REUSE &&
          ch->LocalIntents[0].State == UKE_ADSP_INTENT_POSTED,
          "reusable completion returns one credit after pressure clears");

    Wr32(smem, 8U, 0U);
    pos = UKE_ADSP_GLINK_RX_BATCH * 8U;
    Wr32(smem, TEST_RX + pos, UKE_ADSP_GLINK_CMD_TX_DATA | (TEST_REMOTE_CID << 16));
    Wr32(smem, TEST_RX + pos + 4U, 1U);
    Wr32(smem, TEST_RX + pos + 8U, 16U);
    Wr32(smem, 12U, pos + 16U);
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_OK && Rd32(smem, 8U) == pos &&
          glink.MoreRxPending == 0U, "a partial frame after a full batch does not busy-loop");

    txCount = glink.TxMsgs;
    CHECK(UkeAdspGlinkObserveFatal(&glink, UKE_ADSP_SMP2P_BIT_READY | UKE_ADSP_SMP2P_BIT_HANDOVER) == 0U &&
          UkeAdspGlinkGetUpMask(&glink) != 0U, "ready and handover leave transport available");
    CHECK(UkeAdspIsNonFatalUserPdCrash(
              0x107U,
              "err_qdi.c:1204:EF:qsh_process:0x4:sns_registry_4:0x105:sns_registry_sensor.c:279:SNS_RC_SUCCESS") == 1U,
          "qsh_process / sns_registry user-PD crash with READY set does not kill GLINK");
    CHECK(UkeAdspIsNonFatalUserPdCrash(0x107U, "err_qdi.c:1204:EF:audio_pd:0x4:fatal") == 0U &&
          UkeAdspIsNonFatalUserPdCrash(0x107U, "") == 0U &&
          UkeAdspIsNonFatalUserPdCrash(0x107U, NULL) == 0U &&
          UkeAdspIsNonFatalUserPdCrash(0x105U, "EF:qsh_process:sns_registry") == 0U &&
          UkeAdspIsNonFatalUserPdCrash(0x106U, "EF:qsh_process:sns_registry") == 0U,
          "root-kernel, audio_pd, empty-reason, or non-READY fatals still latch");
    CHECK(UkeAdspGlinkObserveFatal(&glink, 0x107U) == 1U && UkeAdspGlinkObserveFatal(&glink, 0x107U) == 0U,
          "SMP2P fatal wins over stale READY and is latched only once");
    CHECK(glink.Fatal && UkeAdspGlinkGetUpMask(&glink) == 0U && !(gChUpMask & (1U << TEST_FASTRPC)) &&
          !ch->RemoteIntents[0].InUse && ch->LocalIntents[0].State == UKE_ADSP_INTENT_UNPOSTED,
          "fatal invalidates channels and all protocol credits");
    CHECK(UkeAdspGlinkPollRx(&glink) == UKE_ADSP_ERR_LINK_LOST &&
          UkeAdspGlinkTrySend(&glink, TEST_FASTRPC, request, sizeof(request)) == UKE_ADSP_ERR_LINK_LOST &&
          glink.TxMsgs == txCount, "fatal terminates retries without transmitting more commands");
}

int main(void)
{
    {
        unsigned char battery[] = {0x0a, 0x80, 0, 0, 2, 0, 0, 0, 7, 0, 0, 0};
        const unsigned char ucsi[] = {0x0b, 0x80, 0, 0, 1, 0, 0, 0, 0x13, 0, 0, 0};
        const unsigned char pan[] = {0x0c, 0x80, 0, 0, 1, 0, 0, 0, 0x16, 0, 1, 0};
        CHECK(UkeAdspIdleWaitMs(25U, 20000ULL, 1, 0) == 25U, "unproven IPCC retains fallback");
        CHECK(UkeAdspIdleWaitMs(5U, 20000ULL, 1, 1) == 5U, "active IO retains fast poll");
        CHECK(UkeAdspIdleWaitMs(25U, 1999ULL, 1, 1) == 25U, "recent doorbell restores fast poll");
        CHECK(UkeAdspIdleWaitMs(25U, 2000ULL, 0, 1) == 250U, "idle display-on first backoff");
        CHECK(UkeAdspIdleWaitMs(25U, 2000ULL, 1, 1) == 1000U, "idle screen-off safety net");
        CHECK(UkeAdspIdleWaitMs(25U, 10000ULL, 0, 1) == 1000U, "sustained quiet safety net");
        CHECK(UkeAdspPmicUnsolicited(battery, sizeof(battery)) == 32778U, "battery callback route");
        CHECK(UkeAdspPmicUnsolicited(ucsi, sizeof(ucsi)) == 32779U, "UCSI callback route");
        CHECK(UkeAdspPmicUnsolicited(pan, sizeof(pan)) == 32780U, "PAN callback route");
        battery[4] = 1;
        CHECK(!UkeAdspPmicUnsolicited(battery, sizeof(battery)), "battery reply does not queue work");
        CHECK(!UkeAdspPmicUnsolicited(pan, 11U), "truncated alert is ignored");
        CHECK(UkeAdspIsTftpPort(0x1000U) && UkeAdspIsTftpPort(0x1001U) &&
              UkeAdspIsTftpPort(0x10ffU) && !UkeAdspIsTftpPort(0x1100U),
              "TFTP listener and transfer ports share one event");
    }

    CHECK(UkeIpccLpassWaitMs(0, 0, 1) == 2U, "IRQ subscription keeps boot cadence");
    CHECK(UkeIpccLpassWaitMs(1, 1, 1) == 5U, "resident FastRPC listener or QRTR/GLINK waiter keeps short cadence");
    CHECK(UkeIpccLpassWaitMs(1, 1, 0) == 5U, "active callers keep cadence when provider goes offline");
    CHECK(UkeIpccLpassWaitMs(1, 0, 1) == 25U, "online idle keepalive remains bounded");
    CHECK(UkeIpccLpassWaitMs(1, 0, 0) == 50U, "provider disappearance resumes safe polling");

    TestRealMdtFiles();
    TestSmp2pAndGlink();
    CHECK(gIpccKicks != 0U, "the protocol rings the mock IPCC");
    CHECK(gChUpMask != 0U, "the mock channel callback reports a live channel");
    TestGprAndQrtrServloc();
    TestFastRpcSmq();
    TestFastRpcConcurrentListener();
    TestP1W2Hardening();
    TestP3W2Maturation();
    TestGlinkProgressAndFatal();
    if (gFail == 0) {
        printf("UKE_ADSP_HOST_TEST=PASS (%d assertions passed)\n", gPass);
        return 0;
    }
    fprintf(stderr, "UKE_ADSP_HOST_TEST=FAIL (%d passed, %d failed)\n", gPass, gFail);
    return 1;
}
