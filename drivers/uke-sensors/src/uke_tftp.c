// SPDX-License-Identifier: MIT
#include "uke_tftp.h"
#include <string.h>

static uint16_t RdBe16(const uint8_t *p)
{
    return (uint16_t)(((uint32_t)p[0] << 8U) | (uint32_t)p[1]);
}

static void WrBe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8U) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static int AsciiEqNoCase(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static int ParseU32(const char *s, uint32_t *out)
{
    uint64_t acc = 0ULL;
    if (s == NULL || *s == '\0') {
        return 0;
    }
    while (*s != '\0') {
        if (*s < '0' || *s > '9') {
            return 0;
        }
        acc = (acc * 10ULL) + (uint64_t)(*s - '0');
        if (acc > 0xFFFFFFFFULL) {
            return 0;
        }
        s++;
    }
    *out = (uint32_t)acc;
    return 1;
}

static uint32_t FormatU32(char *dst, uint32_t cap, uint32_t val)
{
    char tmp[16];
    uint32_t n = 0U, i;
    if (cap < 2U) {
        return 0U;
    }
    if (val == 0U) {
        dst[0] = '0';
        dst[1] = '\0';
        return 1U;
    }
    while (val > 0U && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    if (n + 1U > cap) {
        return 0U;
    }
    for (i = 0U; i < n; ++i) {
        dst[i] = tmp[n - 1U - i];
    }
    dst[n] = '\0';
    return n;
}

size_t UkeFrpcProbeParentLength(const char *Path)
{
    size_t n;
    const char *p;
    if (Path == NULL) return 0U;
    n = strlen(Path);
    if (n < 4U) return 0U;
    p = Path + n - 4U;
    return (p[0] == '/' && (p[1] == 'D' || p[1] == 'd') &&
            (p[2] == 'I' || p[2] == 'i') && (p[3] == 'R' || p[3] == 'r')) ? n - 3U : 0U;
}

int UkeTftpSanitizePath(const char *Path)
{
    const char *p = Path;
    size_t totalLen = 0U;
    int sawSegment = 0;

    if (p == NULL || *p == '\0') {
        return 0;
    }
    if (*p == '/') {
        p++;
        totalLen++;
    }
    if (*p == '\0') {
        return 0;
    }
    while (*p != '\0') {
        const char *segStart = p;
        size_t segLen = 0U;
        char lastCh = '\0';

        if (*p == '/') {
            return 0;
        }
        while (*p != '\0' && *p != '/') {
            unsigned char uc = (unsigned char)(*p);
            if (uc < 0x20U || uc > 0x7EU ||
                *p == '\\' || *p == ':' || *p == '*' || *p == '?' ||
                *p == '"' || *p == '<' || *p == '>' || *p == '|') {
                return 0;
            }
            lastCh = *p;
            segLen++;
            totalLen++;
            if (totalLen >= 200U) {
                return 0;
            }
            p++;
        }
        if (segLen == 0U) {
            return 0;
        }
        if ((segLen == 1U && segStart[0] == '.') ||
            (segLen == 2U && segStart[0] == '.' && segStart[1] == '.') ||
            lastCh == '.' || lastCh == ' ') {
            return 0;
        }
        sawSegment = 1;
        if (*p == '/') {
            p++;
            totalLen++;
            if (totalLen >= 200U) {
                return 0;
            }
            if (*p == '\0') {
                break;
            }
        }
    }
    return sawSegment ? 1 : 0;
}

static void SendError(
    UKE_TFTP_SERVER *Srv,
    uint32_t LocalPort,
    uint32_t RemoteNode,
    uint32_t RemotePort,
    uint16_t ErrCode,
    const char *Msg
)
{
    uint8_t buf[128];
    uint32_t mlen = 0U;
    if (Srv->Ops.SendPacket == NULL) {
        return;
    }
    WrBe16(buf + 0U, (uint16_t)UKE_TFTP_OP_ERROR);
    WrBe16(buf + 2U, ErrCode);
    if (Msg != NULL) {
        while (Msg[mlen] != '\0' && (4U + mlen + 1U) < sizeof(buf)) {
            buf[4U + mlen] = (uint8_t)Msg[mlen];
            mlen++;
        }
    }
    buf[4U + mlen] = 0U;
    Srv->ErrCount++;
    (void)Srv->Ops.SendPacket(Srv->Ops.UserCtx, LocalPort, RemoteNode, RemotePort, buf, 4U + mlen + 1U);
}

static void SendAck(UKE_TFTP_SERVER *Srv, const UKE_TFTP_SESSION *S, uint16_t Block)
{
    uint8_t buf[4];
    if (Srv->Ops.SendPacket == NULL) {
        return;
    }
    WrBe16(buf + 0U, (uint16_t)UKE_TFTP_OP_ACK);
    WrBe16(buf + 2U, Block);
    (void)Srv->Ops.SendPacket(Srv->Ops.UserCtx, S->LocalPort, S->RemoteNode, S->RemotePort, buf, 4U);
}

static uint32_t AppendOptStr(uint8_t *dst, uint32_t pos, uint32_t cap, const char *key, uint32_t val)
{
    uint32_t klen = (uint32_t)strlen(key);
    char num[16];
    uint32_t nlen = FormatU32(num, sizeof(num), val);
    if (nlen == 0U || (pos + klen + 1U + nlen + 1U) > cap) {
        return pos;
    }
    memcpy(dst + pos, key, klen + 1U);
    pos += klen + 1U;
    memcpy(dst + pos, num, nlen + 1U);
    pos += nlen + 1U;
    return pos;
}

static void CloseSession(UKE_TFTP_SERVER *Srv, UKE_TFTP_SESSION *S)
{
    if (S->Active != 0U && S->FileHandle != NULL && Srv->Ops.CloseFile != NULL) {
        Srv->Ops.CloseFile(Srv->Ops.UserCtx, S->FileHandle);
    }
    memset(S, 0, sizeof(*S));
}

static UKE_TFTP_SESSION *AllocSession(UKE_TFTP_SERVER *Srv)
{
    uint32_t i;
    for (i = 0U; i < UKE_TFTP_MAX_SESSIONS; ++i) {
        if (Srv->Sessions[i].Active == 0U) {
            return &Srv->Sessions[i];
        }
    }
    /* Evict slot 0 if all sessions are full */
    CloseSession(Srv, &Srv->Sessions[0]);
    return &Srv->Sessions[0];
}

static uint32_t NextSessionPort(UKE_TFTP_SERVER *Srv)
{
    uint32_t off = (Srv->NextTidOffset % 200U) + 1U;
    Srv->NextTidOffset++;
    return Srv->BasePort + off;
}

static UKE_TFTP_SESSION *FindSession(
    UKE_TFTP_SERVER *Srv,
    uint32_t LocalPort,
    uint32_t RemoteNode,
    uint32_t RemotePort
)
{
    uint32_t i;
    for (i = 0U; i < UKE_TFTP_MAX_SESSIONS; ++i) {
        UKE_TFTP_SESSION *s = &Srv->Sessions[i];
        if (s->Active != 0U &&
            s->LocalPort == LocalPort &&
            s->RemoteNode == RemoteNode &&
            s->RemotePort == RemotePort) {
            return s;
        }
    }
    return NULL;
}

static int SendReadBlock(UKE_TFTP_SERVER *Srv, UKE_TFTP_SESSION *S, uint32_t BlockIdx1)
{
    uint8_t pkt[4U + UKE_TFTP_MAX_BLKSIZE];
    uint32_t offset = S->Seek + ((BlockIdx1 - 1U) * S->BlkSize);
    uint32_t want = S->BlkSize;
    int32_t got;

    if (S->RSize > 0U) {
        uint32_t already = (BlockIdx1 - 1U) * S->BlkSize;
        if (already >= S->RSize) {
            S->LastCompleted = 1U;
            return 0;
        }
        if ((S->RSize - already) < want) {
            want = S->RSize - already;
        }
    }

    if (Srv->Ops.ReadAt == NULL || Srv->Ops.SendPacket == NULL) {
        return -1;
    }

    got = Srv->Ops.ReadAt(Srv->Ops.UserCtx, S->FileHandle, offset, pkt + 4U, want);
    if (got < 0) {
        SendError(Srv, S->LocalPort, S->RemoteNode, S->RemotePort, UKE_TFTP_ERR_UNDEF, "read error");
        return -1;
    }

    WrBe16(pkt + 0U, (uint16_t)UKE_TFTP_OP_DATA);
    WrBe16(pkt + 2U, (uint16_t)(BlockIdx1 & 0xFFFFU));
    if (Srv->Ops.SendPacket(Srv->Ops.UserCtx, S->LocalPort, S->RemoteNode, S->RemotePort,
                            pkt, 4U + (uint32_t)got) != 0) {
        ++Srv->ErrCount;
        return -1;
    }
    Srv->BytesSent += (uint32_t)got;

    if ((uint32_t)got < S->BlkSize || (S->RSize > 0U && (BlockIdx1 * S->BlkSize) >= S->RSize)) {
        S->LastCompleted = 1U;
    }
    return (int)got;
}

static void HandleRrqWrq(
    UKE_TFTP_SERVER *Srv,
    uint32_t IsWrite,
    uint32_t RemoteNode,
    uint32_t RemotePort,
    const uint8_t *Pkt,
    uint32_t Len
)
{
    const char *p = (const char *)(Pkt + 2U);
    const char *end = (const char *)(Pkt + Len);
    const char *fname = p;
    const char *mode;
    uint32_t flen = 0U, mlen = 0U;
    uint32_t blksize = 512U, wsize = 1U, rsize = 0U, seek = 0U, timeoutms = 1000U;
    int hasBlk = 0, hasTsize = 0, hasWsize = 0, hasRsize = 0, hasSeek = 0, hasTmo = 0, doOack = 0;
    uint32_t fsize = 0U;
    void *fh = NULL;
    UKE_TFTP_SESSION *s;
    uint32_t tidPort = NextSessionPort(Srv);

    while (p + flen < end && p[flen] != '\0') { flen++; }
    if (p + flen >= end || flen == 0U || flen >= UKE_TFTP_MAX_PATH) {
        return;
    }
    p += flen + 1U;
    mode = p;
    while (p + mlen < end && p[mlen] != '\0') { mlen++; }
    if (p + mlen >= end || !AsciiEqNoCase(mode, "octet")) {
        SendError(Srv, tidPort, RemoteNode, RemotePort, UKE_TFTP_ERR_EBADOP, "octet only");
        return;
    }
    p += mlen + 1U;

    if (!UkeTftpSanitizePath(fname)) {
        if (Srv->Ops.LogEvent != NULL) {
            Srv->Ops.LogEvent(Srv->Ops.UserCtx, "BADPATH", fname, UKE_TFTP_ERR_EACCESS);
        }
        SendError(Srv, tidPort, RemoteNode, RemotePort, UKE_TFTP_ERR_EACCESS, "access violation");
        return;
    }

    while (p < end) {
        const char *opt = p;
        const char *val;
        uint32_t olen = 0U, vlen = 0U, num = 0U;
        while (p + olen < end && p[olen] != '\0') { olen++; }
        if (p + olen >= end) { break; }
        p += olen + 1U;
        val = p;
        while (p + vlen < end && p[vlen] != '\0') { vlen++; }
        if (p + vlen >= end) { break; }
        p += vlen + 1U;

        doOack = 1;
        if (AsciiEqNoCase(opt, "blksize") && ParseU32(val, &num)) {
            if (num < 8U) { num = 8U; }
            if (num > UKE_TFTP_MAX_BLKSIZE) { num = UKE_TFTP_MAX_BLKSIZE; }
            blksize = num;
            hasBlk = 1;
        } else if (AsciiEqNoCase(opt, "tsize") && ParseU32(val, &num)) {
            hasTsize = 1;
        } else if (AsciiEqNoCase(opt, "wsize") && ParseU32(val, &num)) {
            if (num < 1U) { num = 1U; }
            if (num > 16U) { num = 16U; }
            wsize = num;
            hasWsize = 1;
        } else if (AsciiEqNoCase(opt, "rsize") && ParseU32(val, &num)) {
            rsize = num;
            hasRsize = 1;
        } else if (AsciiEqNoCase(opt, "seek") && ParseU32(val, &num)) {
            seek = num;
            hasSeek = 1;
        } else if (AsciiEqNoCase(opt, "timeoutms") && ParseU32(val, &num)) {
            if (num < 1U) { num = 1U; }
            timeoutms = num;
            hasTmo = 1;
        }
    }

    if (IsWrite != 0U) {
        Srv->WrqCount++;
        if (Srv->Ops.OpenWrite != NULL) {
            fh = Srv->Ops.OpenWrite(Srv->Ops.UserCtx, fname);
        }
        if (fh == NULL) {
            if (Srv->Ops.LogEvent != NULL) {
                Srv->Ops.LogEvent(Srv->Ops.UserCtx, "WRQ_ERR", fname, UKE_TFTP_ERR_EACCESS);
            }
            SendError(Srv, tidPort, RemoteNode, RemotePort, UKE_TFTP_ERR_EACCESS, "access violation");
            return;
        }
        if (Srv->Ops.LogEvent != NULL) {
            Srv->Ops.LogEvent(Srv->Ops.UserCtx, "WRQ_OK", fname, 0U);
        }
    } else {
        Srv->RrqCount++;
        if (Srv->Ops.OpenRead != NULL) {
            fh = Srv->Ops.OpenRead(Srv->Ops.UserCtx, fname, &fsize);
        }
        if (fh == NULL) {
            if (Srv->Ops.LogEvent != NULL) {
                Srv->Ops.LogEvent(Srv->Ops.UserCtx, "RRQ_ENOENT", fname, UKE_TFTP_ERR_ENOENT);
            }
            SendError(Srv, tidPort, RemoteNode, RemotePort, UKE_TFTP_ERR_ENOENT, "file not found");
            return;
        }
        if (Srv->Ops.LogEvent != NULL) {
            Srv->Ops.LogEvent(Srv->Ops.UserCtx, "RRQ_OK", fname, fsize);
        }
    }

    s = AllocSession(Srv);
    s->Active      = 1U;
    s->IsWrite     = IsWrite;
    s->LocalPort   = tidPort;
    s->RemoteNode  = RemoteNode;
    s->RemotePort  = RemotePort;
    s->FileHandle  = fh;
    s->FileSize    = fsize;
    s->BlkSize     = blksize;
    s->WSize       = wsize;
    s->RSize       = rsize;
    s->Seek        = seek;
    s->TimeoutMs   = timeoutms;
    s->ExpectedBlk = 1U;
    s->LastCompleted = 0U;

    if (doOack != 0) {
        uint8_t oack[256];
        uint32_t pos = 2U;
        WrBe16(oack, (uint16_t)UKE_TFTP_OP_OACK);
        if (hasBlk)   { pos = AppendOptStr(oack, pos, sizeof(oack), "blksize", blksize); }
        if (hasTmo)   { pos = AppendOptStr(oack, pos, sizeof(oack), "timeoutms", timeoutms); }
        if (hasTsize) { pos = AppendOptStr(oack, pos, sizeof(oack), "tsize", fsize); }
        if (hasWsize) { pos = AppendOptStr(oack, pos, sizeof(oack), "wsize", wsize); }
        if (hasRsize) { pos = AppendOptStr(oack, pos, sizeof(oack), "rsize", rsize); }
        if (hasSeek)  { pos = AppendOptStr(oack, pos, sizeof(oack), "seek", seek); }
        if (Srv->Ops.SendPacket != NULL) {
            (void)Srv->Ops.SendPacket(Srv->Ops.UserCtx, s->LocalPort, RemoteNode, RemotePort, oack, pos);
        }
    } else if (IsWrite != 0U) {
        SendAck(Srv, s, 0U);
    } else {
        if (SendReadBlock(Srv, s, 1U) < 0) {
            CloseSession(Srv, s);
        }
    }
}

void UkeTftpInit(UKE_TFTP_SERVER *Srv, uint32_t BasePort, const UKE_TFTP_OPS *Ops)
{
    if (Srv == NULL) {
        return;
    }
    memset(Srv, 0, sizeof(*Srv));
    Srv->BasePort = BasePort;
    if (Ops != NULL) {
        Srv->Ops = *Ops;
    }
}

void UkeTftpCleanup(UKE_TFTP_SERVER *Srv)
{
    uint32_t i;
    if (Srv == NULL) {
        return;
    }
    for (i = 0U; i < UKE_TFTP_MAX_SESSIONS; ++i) {
        CloseSession(Srv, &Srv->Sessions[i]);
    }
}

void UkeTftpHandlePacket(
    UKE_TFTP_SERVER *Srv,
    uint32_t LocalPort,
    uint32_t RemoteNode,
    uint32_t RemotePort,
    const uint8_t *Pkt,
    uint32_t Len
)
{
    uint16_t op;
    UKE_TFTP_SESSION *s;

    if (Srv == NULL || Pkt == NULL || Len < 2U) {
        return;
    }

    op = RdBe16(Pkt);
    if (op == UKE_TFTP_OP_RRQ || op == UKE_TFTP_OP_WRQ) {
        HandleRrqWrq(Srv, (op == UKE_TFTP_OP_WRQ) ? 1U : 0U, RemoteNode, RemotePort, Pkt, Len);
        return;
    }

    s = FindSession(Srv, LocalPort, RemoteNode, RemotePort);
    if (s == NULL) {
        return;
    }

    if (op == UKE_TFTP_OP_ERROR) {
        CloseSession(Srv, s);
        return;
    }

    if (op == UKE_TFTP_OP_ACK && s->IsWrite == 0U && Len >= 4U) {
        uint16_t ackBlk = RdBe16(Pkt + 2U);
        uint32_t w;
        if (s->LastCompleted != 0U && ackBlk > 0U) {
            CloseSession(Srv, s);
            return;
        }
        for (w = 0U; w < s->WSize; ++w) {
            uint32_t nextBlk = (uint32_t)ackBlk + 1U + w;
            int sent = SendReadBlock(Srv, s, nextBlk);
            if (sent < 0) {
                CloseSession(Srv, s);
                return;
            }
            if (s->LastCompleted != 0U) {
                break;
            }
        }
        return;
    }

    if (op == UKE_TFTP_OP_DATA && s->IsWrite != 0U && Len >= 4U) {
        uint16_t blk = RdBe16(Pkt + 2U);
        uint32_t payloadLen = Len - 4U;
        if (blk != s->ExpectedBlk) {
            SendError(Srv, s->LocalPort, RemoteNode, RemotePort, UKE_TFTP_ERR_EBADOP, "bad block");
            CloseSession(Srv, s);
            return;
        }
        if (payloadLen > 0U && Srv->Ops.WriteSeq != NULL) {
            if (Srv->Ops.WriteSeq(Srv->Ops.UserCtx, s->FileHandle, Pkt + 4U, payloadLen) < 0) {
                SendError(Srv, s->LocalPort, RemoteNode, RemotePort, UKE_TFTP_ERR_ENOSPACE, "write error");
                CloseSession(Srv, s);
                return;
            }
            Srv->BytesRecvd += payloadLen;
        }
        s->ExpectedBlk++;
        if ((blk % s->WSize) == 0U || payloadLen < s->BlkSize) {
            SendAck(Srv, s, blk);
        }
        if (payloadLen < s->BlkSize) {
            CloseSession(Srv, s);
        }
    }
}
