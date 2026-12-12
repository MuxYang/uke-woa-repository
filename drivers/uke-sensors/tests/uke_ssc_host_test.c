// SPDX-License-Identifier: MIT
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "uke_ssc_proto.h"
#include "uke_tftp.h"
#include "uke_fastrpc.h"
#include "uke_sensors_telemetry.h"

typedef struct _MOCK_FILE {
    const uint8_t *Data;
    uint32_t       Len;
    uint32_t       Pos;
} MOCK_FILE;

static MOCK_FILE g_MockFile;
static int g_MockDirIdx = 0;

static void *MockOpenFile(void *Ctx, const char *Env, const char *Path, const char *Mode)
{
    static const uint8_t kJson[] = "{\"sensor\":\"bmi323\",\"rate\":50}";
    (void)Ctx; (void)Env; (void)Mode;
    if (strstr(Path, "sns_reg_config") != NULL) {
        g_MockFile.Data = kJson;
        g_MockFile.Len  = (uint32_t)(sizeof(kJson) - 1U);
        g_MockFile.Pos  = 0U;
        return &g_MockFile;
    }
    return NULL;
}

static int32_t MockReadFile(void *Ctx, void *Fh, uint8_t *Buf, uint32_t Len)
{
    MOCK_FILE *f = (MOCK_FILE *)Fh;
    uint32_t rem = (f->Pos < f->Len) ? (f->Len - f->Pos) : 0U;
    uint32_t n = (Len < rem) ? Len : rem;
    (void)Ctx;
    if (n > 0U) { memcpy(Buf, f->Data + f->Pos, n); f->Pos += n; }
    return (int32_t)n;
}

static int64_t MockSeekFile(void *Ctx, void *Fh, int64_t Off, int Whence)
{
    MOCK_FILE *f = (MOCK_FILE *)Fh;
    int64_t base = (Whence == 1) ? (int64_t)f->Pos : ((Whence == 2) ? (int64_t)f->Len : 0LL);
    int64_t np = base + Off;
    (void)Ctx;
    if (np < 0 || np > (int64_t)f->Len) return -1;
    f->Pos = (uint32_t)np;
    return np;
}

static int64_t MockFileLen(void *Ctx, void *Fh)
{
    (void)Ctx;
    return (int64_t)((MOCK_FILE *)Fh)->Len;
}

static void MockCloseFile(void *Ctx, void *Fh) { (void)Ctx; (void)Fh; }

static void *MockOpenDir(void *Ctx, const char *Path)
{
    (void)Ctx; (void)Path;
    g_MockDirIdx = 0;
    return &g_MockDirIdx;
}

static int MockReadDir(void *Ctx, void *Dh, char *OutName, uint32_t Cap)
{
    int *idx = (int *)Dh;
    (void)Ctx;
    if (*idx == 0) {
        static const char name[] = "bmi323.json";
        if (OutName == NULL || Cap < sizeof(name)) { return 0; }
        memcpy(OutName, name, sizeof(name));
        (*idx)++;
        return 1;
    }
    if (OutName != NULL && Cap > 0U) {
        OutName[0] = '\0';
    }
    return 0;
}

static void MockCloseDir(void *Ctx, void *Dh) { (void)Ctx; (void)Dh; }

static int MockStatPath(void *Ctx, const char *Path, UKE_FRPC_STAT *St)
{
    (void)Ctx;
    if (strstr(Path, "sns_reg_config") != NULL) {
        St->Size = 29ULL; St->IsDir = 0U; St->Mode = 0100644U; St->MtimeSec = 1700000000LL;
        return 0;
    }
    return -1;
}

static int g_Fail = 0;
static int g_Pass = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); g_Fail++; } \
    else { g_Pass++; } \
} while (0)

typedef struct _MOCK_TFTP {
    unsigned DataAttempts;
    unsigned Closed;
    int FailData;
} MOCK_TFTP;

static void *MockTftpOpenRead(void *Ctx, const char *Path, uint32_t *OutSize)
{
    (void)Path;
    *OutSize = 3U;
    return Ctx;
}

static int32_t MockTftpReadAt(void *Ctx, void *File, uint32_t Offset, uint8_t *Buf, uint32_t Len)
{
    (void)Ctx;
    (void)File;
    if (Offset != 0U || Len < 3U) { return -1; }
    memcpy(Buf, "ssc", 3U);
    return 3;
}

static void MockTftpClose(void *Ctx, void *File)
{
    MOCK_TFTP *mock = (MOCK_TFTP *)Ctx;
    (void)File;
    ++mock->Closed;
}

static int MockTftpSend(void *Ctx, uint32_t LocalPort, uint32_t RemoteNode, uint32_t RemotePort,
                        const uint8_t *Data, uint32_t Len)
{
    MOCK_TFTP *mock = (MOCK_TFTP *)Ctx;
    (void)LocalPort;
    (void)RemoteNode;
    (void)RemotePort;
    if (Len >= 4U && Data[1] == UKE_TFTP_OP_DATA) {
        ++mock->DataAttempts;
        return mock->FailData ? -1 : 0;
    }
    return 0;
}

static void TestTftpSendFailure(void)
{
    static const uint8_t rrq[] = "\0\1registry\0octet";
    static const uint8_t rrqWithOptions[] = "\0\1registry\0octet\0blksize\0" "512";
    static const uint8_t ack0[] = { 0U, UKE_TFTP_OP_ACK, 0U, 0U };
    static const uint8_t ack1[] = { 0U, UKE_TFTP_OP_ACK, 0U, 1U };
    MOCK_TFTP mock = { 0 };
    UKE_TFTP_OPS ops = { MockTftpOpenRead, NULL, MockTftpReadAt, NULL, MockTftpClose, MockTftpSend, NULL, &mock };
    UKE_TFTP_SERVER server;
    uint32_t tid;

    UkeTftpInit(&server, 0x1000U, &ops);
    mock.FailData = 1;
    UkeTftpHandlePacket(&server, 0x1000U, 5U, 20U, rrq, sizeof(rrq));
    CHECK(mock.DataAttempts == 1U && server.BytesSent == 0U && server.ErrCount == 1U,
          "failed initial DATA is not counted as sent");
    CHECK(mock.Closed == 1U && !server.Sessions[0].Active && !server.Sessions[0].LastCompleted,
          "failed initial DATA closes the session without completion");

    UkeTftpHandlePacket(&server, 0x1000U, 5U, 20U, rrqWithOptions, sizeof(rrqWithOptions));
    CHECK(mock.DataAttempts == 1U && server.Sessions[0].Active, "option negotiation waits for ACK 0");
    tid = server.Sessions[0].LocalPort;
    UkeTftpHandlePacket(&server, tid, 5U, 20U, ack0, sizeof(ack0));
    CHECK(mock.DataAttempts == 2U && server.BytesSent == 0U && server.ErrCount == 2U && mock.Closed == 2U &&
          !server.Sessions[0].Active && !server.Sessions[0].LastCompleted,
          "failed final DATA after OACK does not complete or count bytes");

    mock.FailData = 0;
    UkeTftpHandlePacket(&server, 0x1000U, 5U, 20U, rrq, sizeof(rrq));
    CHECK(mock.DataAttempts == 3U && server.BytesSent == 3U && server.Sessions[0].LastCompleted,
          "successful retry counts only the delivered payload");
    UkeTftpHandlePacket(&server, server.Sessions[0].LocalPort, 5U, 20U, ack1, sizeof(ack1));
    CHECK(mock.Closed == 3U && !server.Sessions[0].Active, "final ACK closes the completed session");
    UkeTftpCleanup(&server);
}

static void TestTelemetryCadence(void)
{
    uint64_t next = 0U;
    unsigned writes = 0U;
    uint64_t call;

    CHECK(UkeSensorTelemetryDue(&next, 0U, 0) && next == 2000U, "initial telemetry is due");
    for (call = 1U; call <= 2171U; ++call) {
        if (UkeSensorTelemetryDue(&next, call, 0)) {
            ++writes;
        }
    }
    CHECK(writes == 1U && next == 4000U, "2171 calls do not cause per-RPC publication");
    CHECK(UkeSensorTelemetryDue(&next, 2300U, 1) && next == 4300U, "state transitions bypass the cadence");
    CHECK(!UkeSensorTelemetryDue(&next, 4299U, 0), "periodic snapshot waits a full two seconds");
    CHECK(UkeSensorTelemetryDue(&next, 4300U, 0), "last pending snapshot can publish when traffic goes idle");
}

int main(void)
{
    TestTftpSendFailure();
    TestTelemetryCadence();
    /* 1. Lookup request encoding & QMI wrapping with LARGE=1 TLV 0x10 */
    {
        uint8_t pb[256], qmi[300];
        uint32_t pbLen = UkeSscEncodeLookupReq("accel", pb, sizeof(pb));
        uint32_t qmiLen;
        CHECK(pbLen > 20U && pbLen < 100U, "lookup pb len");
        qmiLen = UkeSscWrapQmiReq(0x1234U, pb, pbLen, 1U, qmi, sizeof(qmi));
        CHECK(qmiLen == 7U + 3U + 2U + pbLen + 4U, "qmi wrap len with LARGE=1");
        CHECK(qmi[0] == UKE_SSC_QMI_TYPE_REQ, "qmi type req");
        CHECK(qmi[1] == 0x34U && qmi[2] == 0x12U, "qmi txn id");
        CHECK(qmi[3] == 0x20U && qmi[4] == 0x00U, "qmi msg 0x20");
        CHECK(qmi[qmiLen - 4U] == 0x10U && qmi[qmiLen - 1U] == 0x01U, "TLV 0x10 LARGE=1");
    }

    /* 2. Stream / OnChange / Attr / Disable request encoding */
    {
        UKE_SSC_SUID s = { 0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL };
        uint8_t pb[256];
        CHECK(UkeSscEncodeAttrReq(s, pb, sizeof(pb)) > 20U, "attr req");
        CHECK(UkeSscEncodeStreamReq(s, 25.0f, pb, sizeof(pb)) > 25U, "stream req 25Hz");
        CHECK(UkeSscEncodeStreamReq(s, -1.0f, pb, sizeof(pb)) == 0U, "reject neg rate");
        CHECK(UkeSscEncodeOnChangeReq(s, pb, sizeof(pb)) > 20U, "onchange req");
        CHECK(UkeSscEncodeDisableReq(s, pb, sizeof(pb)) > 20U, "disable req");
    }

    /* 3. QMI Response parser (result + client_id) */
    {
        static const uint8_t rspPkt[] = {
            0x02, 0x34, 0x12, 0x20, 0x00, 0x12, 0x00,
            0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x10, 0x08, 0x00, 0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0x00, 0x00
        };
        UKE_SSC_QMI_RSP rsp;
        CHECK(UkeSscParseQmiRsp(rspPkt, sizeof(rspPkt), &rsp) == 1, "parse QMI rsp");
        CHECK(rsp.TxnId == 0x1234U && rsp.ResultCode == 0U && rsp.HasClientId == 1U && rsp.ClientId == 0x12345678ULL, "rsp fields");
    }

    /* 4. QMI Report Large 0x22 Indication -> Events -> StdSample (accel 0, 0, +9.80665 m/s^2) */
    {
        /* Sample protobuf: field 1 packed floats [0.0f, 0.0f, 9.80665f (0x411CE80A)], field 2 status=3 */
        static const uint8_t samplePb[] = {
            0x0A, 0x0C,
            0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00,
            0x0A, 0xE8, 0x1C, 0x41,
            0x10, 0x03
        };
        /* Event item: field 1 msg_id=1025 (0x401), field 2 ticks=1000, field 3 payload=samplePb */
        uint8_t evItem[64];
        uint32_t n = 0;
        evItem[n++] = 0x0D; evItem[n++] = 0x01; evItem[n++] = 0x04; evItem[n++] = 0x00; evItem[n++] = 0x00;
        evItem[n++] = 0x11; evItem[n++] = 0xE8; evItem[n++] = 0x03; evItem[n++] = 0; evItem[n++] = 0; evItem[n++] = 0; evItem[n++] = 0; evItem[n++] = 0; evItem[n++] = 0;
        evItem[n++] = 0x1A; evItem[n++] = (uint8_t)sizeof(samplePb);
        memcpy(evItem + n, samplePb, sizeof(samplePb));
        n += (uint32_t)sizeof(samplePb);

        /* Event list: field 1 suid, field 2 evItem */
        uint8_t evMsg[128];
        uint32_t m = 0;
        evMsg[m++] = 0x0A; evMsg[m++] = 18;
        evMsg[m++] = 0x09; memset(evMsg + m, 0x11, 8); m += 8;
        evMsg[m++] = 0x11; memset(evMsg + m, 0x22, 8); m += 8;
        evMsg[m++] = 0x12; evMsg[m++] = (uint8_t)n;
        memcpy(evMsg + m, evItem, n);
        m += n;

        /* Wrap in QMI IND 0x22 (LARGE) */
        uint8_t ind[200];
        uint32_t tlvLen = 11U + 3U + 2U + m;
        uint32_t p = 0;
        ind[p++] = 0x04; ind[p++] = 0x01; ind[p++] = 0x00;
        ind[p++] = 0x22; ind[p++] = 0x00;
        ind[p++] = (uint8_t)(tlvLen & 0xFFU); ind[p++] = (uint8_t)(tlvLen >> 8U);
        ind[p++] = 0x01; ind[p++] = 0x08; ind[p++] = 0x00;
        ind[p++] = 0x78; ind[p++] = 0x56; ind[p++] = 0x34; ind[p++] = 0x12; ind[p++] = 0; ind[p++] = 0; ind[p++] = 0; ind[p++] = 0;
        ind[p++] = 0x02; ind[p++] = (uint8_t)((m + 2U) & 0xFFU); ind[p++] = (uint8_t)((m + 2U) >> 8U);
        ind[p++] = (uint8_t)(m & 0xFFU); ind[p++] = (uint8_t)(m >> 8U);
        memcpy(ind + p, evMsg, m);
        p += m;

        UKE_SSC_QMI_IND qind;
        UKE_SSC_EVENT_LIST el;
        UKE_SSC_SAMPLE smp;
        float gs[3];

        CHECK(UkeSscParseQmiInd(ind, p, &qind) == 1, "parse QMI 0x22 large ind");
        CHECK(qind.MsgId == UKE_SSC_QMI_MSG_IND_LARGE && qind.ClientId == 0x12345678ULL, "ind header");
        CHECK(UkeSscDecodeEvents(qind.PbPayload, qind.PbPayloadLen, &el) == 1, "decode events");
        CHECK(el.Count == 1U && el.Events[0].MsgId == UKE_SSC_PB_MSG_STD_SENSOR_EVT && el.Events[0].Ticks == 1000ULL, "event item");
        CHECK(UkeSscDecodeStdSample(el.Events[0].Payload, el.Events[0].PayloadLen, &smp) == 1, "decode sample");
        CHECK(smp.Count == 3U && smp.Status == 3U, "sample count & status");
        UkeSscAccelMs2ToGs(smp.Values, gs);
        CHECK(fabsf(gs[0]) < 0.001f && fabsf(gs[1]) < 0.001f && fabsf(gs[2] + 1.0f) < 0.001f,
              "accel face-up (0, 0, +9.80665) -> (0, 0, -1.0 G)");
        {
            float uprightMs2[3] = { 9.80665f, 0.0f, 0.0f };
            float portraitCcwMs2[3] = { 0.0f, -9.80665f, 0.0f };
            UkeSscAccelMs2ToGs(uprightMs2, gs);
            CHECK(fabsf(gs[0]) < 0.001f && fabsf(gs[1] + 1.0f) < 0.001f && fabsf(gs[2]) < 0.001f,
                  "accel landscape upright (+9.80665, 0, 0) -> (0, -1.0 G, 0)");
            UkeSscAccelMs2ToGs(portraitCcwMs2, gs);
            CHECK(fabsf(gs[0] + 1.0f) < 0.001f && fabsf(gs[1]) < 0.001f && fabsf(gs[2]) < 0.001f,
                  "accel 90 CCW portrait (0, -9.80665, 0) -> (-1.0 G, 0, 0)");
        }
    }

    /* 5. SUID discovery event decoding */
    {
        static const uint8_t suidEvt[] = {
            0x0A, 0x05, 'a', 'c', 'c', 'e', 'l',
            0x12, 0x12,
            0x09, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
            0x11, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18
        };
        UKE_SSC_SUID_LIST sl;
        CHECK(UkeSscDecodeSuidEvent(suidEvt, sizeof(suidEvt), &sl) == 1, "decode suid evt");
        CHECK(strcmp(sl.DataType, "accel") == 0 && sl.Count == 1U && sl.Suids[0].Low == 0x0807060504030201ULL, "suid match");
    }
    {
        UKE_SSC_SUID_LIST sl = { "ambient_light", 1U, { { 1U, 2U }, { 1U, 3U } } };
        UKE_SSC_SUID front, rear;
        CHECK(UkeSscPickUnboundSuid(&sl, NULL, 0U, &front) && front.High == 2U, "first ALS can bind");
        CHECK(!UkeSscPickUnboundSuid(&sl, &front, 1U, &rear), "repeated SUID result cannot bind both ALS devices");
        sl.Count = 2U;
        CHECK(UkeSscPickUnboundSuid(&sl, &front, 1U, &rear) && rear.Low == 1U && rear.High == 3U,
              "later distinct ALS ignores the previously bound SUID");
    }
    /* 5b. Distinct front ("ambient_light") and rear ("ambient_light_back") ALS lookup & binding */
    {
        uint8_t pbFront[256], pbRear[256];
        uint32_t lenFront = UkeSscEncodeLookupReq("ambient_light", pbFront, sizeof(pbFront));
        uint32_t lenRear  = UkeSscEncodeLookupReq("ambient_light_back", pbRear, sizeof(pbRear));
        static const uint8_t frontSuidEvt[] = {
            0x0A, 0x0D, 'a','m','b','i','e','n','t','_','l','i','g','h','t',
            0x12, 0x12,
            0x09, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x11, 0xB1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        static const uint8_t rearSuidEvt[] = {
            0x0A, 0x12, 'a','m','b','i','e','n','t','_','l','i','g','h','t','_','b','a','c','k',
            0x12, 0x12,
            0x09, 0xA2, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x11, 0xB2, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
        };
        UKE_SSC_SUID_LIST slFront, slRear;
        struct {
            const char  *DataType;
            int          Bound;
            UKE_SSC_SUID Suid;
        } alsSlots[2] = {
            { "ambient_light",      0, { 0ULL, 0ULL } },
            { "ambient_light_back", 0, { 0ULL, 0ULL } }
        };
        UKE_SSC_SUID bound[2];
        uint32_t boundCount = 0U, k;

        CHECK(lenFront > 20U && lenRear == lenFront + 5U, "front vs rear ALS lookup pb lengths differ by _back (5 B)");
        CHECK(UkeSscDecodeSuidEvent(frontSuidEvt, sizeof(frontSuidEvt), &slFront) == 1, "decode front ambient_light SUID evt");
        CHECK(UkeSscDecodeSuidEvent(rearSuidEvt, sizeof(rearSuidEvt), &slRear) == 1, "decode rear ambient_light_back SUID evt");
        CHECK(strcmp(slFront.DataType, "ambient_light") == 0 && slFront.Count == 1U, "front ALS datatype and count");
        CHECK(strcmp(slRear.DataType, "ambient_light_back") == 0 && slRear.Count == 1U, "rear ALS datatype and count");

        /* Rear event arriving first must bind ONLY rear slot, leaving front unbound */
        for (k = 0U; k < 2U; ++k) {
            if (!alsSlots[k].Bound && strcmp(alsSlots[k].DataType, slRear.DataType) == 0 &&
                UkeSscPickUnboundSuid(&slRear, bound, boundCount, &alsSlots[k].Suid)) {
                bound[boundCount++] = alsSlots[k].Suid;
                alsSlots[k].Bound = 1;
            }
        }
        CHECK(alsSlots[0].Bound == 0 && alsSlots[1].Bound == 1 &&
              alsSlots[1].Suid.Low == 0xA2ULL && alsSlots[1].Suid.High == 0xB2ULL,
              "ambient_light_back binds only rear ALS without touching front ALS");

        /* Front event then binds ONLY front slot independently */
        for (k = 0U; k < 2U; ++k) {
            if (!alsSlots[k].Bound && strcmp(alsSlots[k].DataType, slFront.DataType) == 0 &&
                UkeSscPickUnboundSuid(&slFront, bound, boundCount, &alsSlots[k].Suid)) {
                bound[boundCount++] = alsSlots[k].Suid;
                alsSlots[k].Bound = 1;
            }
        }
        CHECK(alsSlots[0].Bound == 1 && alsSlots[0].Suid.Low == 0xA1ULL && alsSlots[0].Suid.High == 0xB1ULL,
              "ambient_light binds front ALS independently of rear ALS");
        CHECK(alsSlots[0].Suid.Low != alsSlots[1].Suid.Low || alsSlots[0].Suid.High != alsSlots[1].Suid.High,
              "front and rear ALS hold distinct SUIDs");
    }

    /* 6. Gyro rad/s -> deg/s with portrait-to-landscape axis remap */
    {
        float rad[3] = { 3.14159265f, 1.57079633f, -1.57079633f };
        float deg[3];
        UkeSscGyroRadToDeg(rad, deg);
        CHECK(fabsf(deg[0] + 90.0f) < 0.01f &&
              fabsf(deg[1] - 180.0f) < 0.01f &&
              fabsf(deg[2] + 90.0f) < 0.01f,
              "gyro rad->deg landscape remap");
    }

    /* 7. QRTR TFTP (service 4096) sanitizer & RRQ/OACK/DATA/ACK tests */
    {
        CHECK(UkeTftpSanitizePath("/readonly/vendor/etc/sensors/sns_reg_config") == 1, "tftp valid ro path");
        CHECK(UkeTftpSanitizePath("/readwrite/persist/sensors/registry/file1") == 1, "tftp valid rw path");
        CHECK(UkeTftpSanitizePath("persist/sensors/file_1.dat") == 1, "tftp valid relative path");
        CHECK(UkeTftpSanitizePath("/readonly/etc/sensors/") == 1, "tftp valid dir trailing slash");
        CHECK(UkeFrpcProbeParentLength("/mnt/vendor/persist/sensors/DIR") ==
              strlen("/mnt/vendor/persist/sensors/"), "probe preserves mapped root slash");
        CHECK(UkeFrpcProbeParentLength("/DIR") == 1U, "probe root");
        CHECK(UkeFrpcProbeParentLength("config/dir") == 7U, "probe relative directory");
        CHECK(UkeFrpcProbeParentLength("config/directory") == 0U, "no partial match");
        CHECK(UkeFrpcProbeParentLength("DIR") == 0U, "no separator");
        CHECK(UkeTftpSanitizePath(NULL) == 0, "tftp reject NULL");
        CHECK(UkeTftpSanitizePath("") == 0, "tftp reject empty");
        CHECK(UkeTftpSanitizePath("/") == 0, "tftp reject bare root slash");
        CHECK(UkeTftpSanitizePath("/readonly/../etc/passwd") == 0, "tftp reject ..");
        CHECK(UkeTftpSanitizePath("../escape") == 0, "tftp reject leading ..");
        CHECK(UkeTftpSanitizePath("/readwrite/a/..") == 0, "tftp reject trailing ..");
        CHECK(UkeTftpSanitizePath("/readwrite/./file") == 0, "tftp reject dot segment");
        CHECK(UkeTftpSanitizePath("/readwrite/.. /file") == 0, "tftp reject trailing space dot bypass");
        CHECK(UkeTftpSanitizePath("/readwrite/foo./bar") == 0, "tftp reject trailing dot bypass");
        CHECK(UkeTftpSanitizePath("/readwrite/foo /bar") == 0, "tftp reject trailing space segment");
        CHECK(UkeTftpSanitizePath("/readwrite//escape") == 0, "tftp reject //");
        CHECK(UkeTftpSanitizePath("C:\\Windows\\win.ini") == 0, "tftp reject backslash/colon");
        CHECK(UkeTftpSanitizePath("/readwrite/file.txt:ads") == 0, "tftp reject NTFS ADS colon");
        CHECK(UkeTftpSanitizePath("\\\\server\\share\\file") == 0, "tftp reject UNC");
        CHECK(UkeTftpSanitizePath("/readwrite/bad*wild") == 0, "tftp reject wildcard *");
        CHECK(UkeTftpSanitizePath("/readwrite/bad?wild") == 0, "tftp reject wildcard ?");
        CHECK(UkeTftpSanitizePath("/readwrite/bad\x01ctrl") == 0, "tftp reject control char");
    }

    /* 8. FastRPC sensorspd reverse-RPC (localctl + apps_std) tests */
    {
        UKE_FRPC_SERVER srv;
        UKE_FRPC_FS_OPS ops;
        uint8_t inWire[512], outWire[512];
        uint32_t inLen, outLen, res, fd = 0U;
        UKE_FRPC_IOBUF req[5], rsp[UKE_FRPC_MAX_IOBUFS];

        memset(&ops, 0, sizeof(ops));
        ops.OpenFile  = MockOpenFile;
        ops.ReadFile  = MockReadFile;
        ops.SeekFile  = MockSeekFile;
        ops.FileLen   = MockFileLen;
        ops.CloseFile = MockCloseFile;
        ops.OpenDir   = MockOpenDir;
        ops.ReadDir   = MockReadDir;
        ops.CloseDir  = MockCloseDir;
        ops.StatPath  = MockStatPath;
        UkeFrpcServerInit(&srv, &ops);

        /* remotectl_open("apps_std") -> handle=1 */
        {
            uint32_t prim[2] = { 9U, 64U };
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            req[1].Ptr = (const uint8_t *)"apps_std"; req[1].Len = 9U;
            inLen = UkeFrpcEncodeOutbufs(2U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 0U, (0U << 24) | (2U << 16) | (2U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 2U, rsp) == 1, "localctl open apps_std");
            CHECK(rsp[0].Len == 8U && *(const uint32_t *)rsp[0].Ptr == UKE_FRPC_HANDLE_APPS_STD, "apps_std handle == 1");
        }

        /* apps_std_fopen("/vendor/etc/sensors/sns_reg_config", "r") -> fd */
        {
            static const char p[] = "/vendor/etc/sensors/sns_reg_config";
            uint32_t prim[2] = { (uint32_t)sizeof(p), 2U };
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            req[1].Ptr = (const uint8_t *)p; req[1].Len = (uint32_t)sizeof(p);
            req[2].Ptr = (const uint8_t *)"r"; req[2].Len = 2U;
            inLen = UkeFrpcEncodeOutbufs(3U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (0U << 24) | (3U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1 && rsp[0].Len == 4U, "apps_std fopen ok");
            fd = *(const uint32_t *)rsp[0].Ptr;
            CHECK(fd >= 1U && srv.OpenOkCount == 1U, "apps_std fd valid");
        }

        /* apps_std_flen(fd) -> 29 */
        {
            uint32_t prim[1] = { fd };
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 4U;
            inLen = UkeFrpcEncodeOutbufs(1U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (10U << 24) | (1U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1 && *(const uint64_t *)rsp[0].Ptr == 29ULL, "apps_std flen == 29");
        }

        /* apps_std_fread(fd, 64) -> 29 bytes + eof=1 */
        {
            uint32_t prim[2] = { fd, 64U };
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            inLen = UkeFrpcEncodeOutbufs(1U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (4U << 24) | (1U << 16) | (2U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 2U, rsp) == 1, "apps_std fread ok");
            CHECK(((const uint32_t *)rsp[0].Ptr)[0] == 29U && ((const uint32_t *)rsp[0].Ptr)[1] == 1U, "apps_std fread len+eof");
            CHECK(memcmp(rsp[1].Ptr, "{\"sensor\":\"bmi323\"", 18U) == 0, "apps_std fread payload");
        }

        /* apps_std_stat (extended method ID 31 in prim[0]) */
        {
            static const char p[] = "/vendor/etc/sensors/sns_reg_config";
            uint32_t prim[2] = { 31U, (uint32_t)sizeof(p) };
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            req[1].Ptr = (const uint8_t *)p; req[1].Len = (uint32_t)sizeof(p);
            inLen = UkeFrpcEncodeOutbufs(2U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (31U << 24) | (2U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1 && rsp[0].Len == 96U, "apps_std stat ext method 31");
            CHECK(*(const uint64_t *)(rsp[0].Ptr + 40U) == 29ULL, "apps_std stat size == 29");
        }

        /* apps_std_opendir / readdir / closedir */
        {
            static const char d[] = "/vendor/etc/sensors/config";
            uint32_t prim[1] = { (uint32_t)sizeof(d) };
            uint64_t dh = 0ULL;
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 4U;
            req[1].Ptr = (const uint8_t *)d; req[1].Len = (uint32_t)sizeof(d);
            inLen = UkeFrpcEncodeOutbufs(2U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (26U << 24) | (2U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1, "apps_std opendir ok");
            dh = *(const uint64_t *)rsp[0].Ptr;
            req[0].Ptr = (const uint8_t *)&dh; req[0].Len = 8U;
            inLen = UkeFrpcEncodeOutbufs(1U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (28U << 24) | (1U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1 && rsp[0].Len == 264U, "apps_std readdir 264B");
            CHECK(strcmp((const char *)(rsp[0].Ptr + 4U), "bmi323.json") == 0 && *(const uint32_t *)(rsp[0].Ptr + 260U) == 0U, "apps_std readdir entry");
        }

        /* Virtual /sys/devices/soc0/soc_id ("643\n") and hw_platform ("MTP\n") */
        {
            static const char pSoc[] = "/sys/devices/soc0/soc_id";
            uint32_t prim[2] = { (uint32_t)sizeof(pSoc), 2U };
            uint32_t sfd = 0U;
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            req[1].Ptr = (const uint8_t *)pSoc; req[1].Len = (uint32_t)sizeof(pSoc);
            req[2].Ptr = (const uint8_t *)"r";  req[2].Len = 2U;
            inLen = UkeFrpcEncodeOutbufs(3U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (0U << 24) | (3U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1, "soc0 soc_id fopen");
            sfd = *(const uint32_t *)rsp[0].Ptr;
            prim[0] = sfd; prim[1] = 16U;
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            inLen = UkeFrpcEncodeOutbufs(1U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (4U << 24) | (1U << 16) | (2U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 2U, rsp) == 1, "soc0 soc_id fread");
            CHECK(((const uint32_t *)rsp[0].Ptr)[0] == 4U && memcmp(rsp[1].Ptr, "643\n", 4U) == 0, "soc0 soc_id == 643");

            prim[0] = 31U; prim[1] = (uint32_t)sizeof("/sys/devices/soc0/hw_platform");
            req[0].Ptr = (const uint8_t *)prim; req[0].Len = 8U;
            req[1].Ptr = (const uint8_t *)"/sys/devices/soc0/hw_platform"; req[1].Len = prim[1];
            inLen = UkeFrpcEncodeOutbufs(2U, req, inWire, sizeof(inWire));
            res = UkeFrpcHandleReverseCall(&srv, 1U, (31U << 24) | (2U << 16) | (1U << 8), inWire, inLen, outWire, sizeof(outWire), &outLen);
            CHECK(res == 0U && UkeFrpcDecodeInbufs(outWire, outLen, 1U, rsp) == 1 && *(const uint64_t *)(rsp[0].Ptr + 40U) == 4ULL, "soc0 hw_platform stat size == 4");
        }

        UkeFrpcServerCleanup(&srv);
    }

    printf("UKE_SSC_HOST_TEST=%s (%d assertions passed, %d failed)\n",
           g_Fail == 0 ? "PASS" : "FAIL", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
