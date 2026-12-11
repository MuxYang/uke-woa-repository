// SPDX-License-Identifier: MIT
#include "uke_qtee_proto.h"

static void PutLe32(uke_u8 *p, uke_u32 v)
{
    p[0] = (uke_u8)(v & 0xFFU);
    p[1] = (uke_u8)((v >> 8U) & 0xFFU);
    p[2] = (uke_u8)((v >> 16U) & 0xFFU);
    p[3] = (uke_u8)((v >> 24U) & 0xFFU);
}

static uke_u32 GetLe32(const uke_u8 *p)
{
    return ((uke_u32)p[0]) |
           ((uke_u32)p[1] << 8U) |
           ((uke_u32)p[2] << 16U) |
           ((uke_u32)p[3] << 24U);
}

static uke_u32 AlignUp8(uke_u32 v)
{
    return (v + 7U) & ~7U;
}

static void ZeroBytes(uke_u8 *p, uke_u32 n)
{
    uke_u32 i;
    for (i = 0U; i < n; ++i) {
        p[i] = 0U;
    }
}

static void CopyBytes(uke_u8 *dst, const uke_u8 *src, uke_u32 n)
{
    uke_u32 i;
    for (i = 0U; i < n; ++i) {
        dst[i] = src[i];
    }
}

uke_u32 UkeMinkMarshalRequest(
    uke_u32 handle,
    uke_u32 op,
    uke_u32 counts,
    const UKE_MINK_ARG *args,
    uke_u8 *outWireBuf,
    uke_u32 outWireCap
)
{
    uke_u32 nBI = UKE_MINK_NUM_BI(counts);
    uke_u32 nBO = UKE_MINK_NUM_BO(counts);
    uke_u32 nOI = UKE_MINK_NUM_OI(counts);
    uke_u32 nOO = UKE_MINK_NUM_OO(counts);
    uke_u32 total = nBI + nBO + nOI + nOO;
    uke_u32 hdrBytes;
    uke_u32 cursor;
    uke_u32 i;

    if (outWireBuf == 0 || total > UKE_MINK_MAX_ARGS || (total > 0U && args == 0)) {
        return 0U;
    }

    hdrBytes = 12U + (total * 8U);
    cursor = AlignUp8(hdrBytes);
    if (cursor > outWireCap) {
        return 0U;
    }

    ZeroBytes(outWireBuf, cursor);
    PutLe32(outWireBuf + 0U, handle);
    PutLe32(outWireBuf + 4U, op);
    PutLe32(outWireBuf + 8U, counts);

    /* BI: input buffers (copy payload into wire buffer) */
    for (i = 0U; i < nBI; ++i) {
        uke_u32 sz = args[i].Size;
        uke_u32 descOff = 12U + (i * 8U);
        if (sz > 0U && args[i].Ptr == 0) {
            return 0U;
        }
        if (sz > outWireCap || cursor > (outWireCap - sz)) {
            return 0U;
        }
        PutLe32(outWireBuf + descOff + 0U, cursor);
        PutLe32(outWireBuf + descOff + 4U, sz);
        if (sz > 0U) {
            CopyBytes(outWireBuf + cursor, (const uke_u8 *)args[i].Ptr, sz);
        }
        cursor = AlignUp8(cursor + sz);
        if (cursor > outWireCap) {
            return 0U;
        }
    }

    /* BO: output buffers (reserve zeroed space in wire buffer) */
    for (i = nBI; i < (nBI + nBO); ++i) {
        uke_u32 sz = args[i].Size;
        uke_u32 descOff = 12U + (i * 8U);
        if (sz > outWireCap || cursor > (outWireCap - sz)) {
            return 0U;
        }
        PutLe32(outWireBuf + descOff + 0U, cursor);
        PutLe32(outWireBuf + descOff + 4U, sz);
        if (sz > 0U) {
            ZeroBytes(outWireBuf + cursor, sz);
        }
        cursor = AlignUp8(cursor + sz);
        if (cursor > outWireCap) {
            return 0U;
        }
    }

    /* OI: input object handles */
    for (i = nBI + nBO; i < (nBI + nBO + nOI); ++i) {
        uke_u32 descOff = 12U + (i * 8U);
        PutLe32(outWireBuf + descOff + 0U, (uke_u32)args[i].Handle);
        PutLe32(outWireBuf + descOff + 4U, 0U);
    }

    /* OO: output object handle slots (zero-initialized) */
    for (i = nBI + nBO + nOI; i < total; ++i) {
        uke_u32 descOff = 12U + (i * 8U);
        PutLe32(outWireBuf + descOff + 0U, 0U);
        PutLe32(outWireBuf + descOff + 4U, 0U);
    }

    return cursor;
}

int UkeMinkUnmarshalResponse(
    const uke_u8 *inWireBuf,
    uke_u32 inWireLen,
    uke_u32 expectedCounts,
    UKE_MINK_ARG *ioArgs
)
{
    uke_u32 counts;
    uke_u32 nBI, nBO, nOI, nOO, total;
    struct { uke_u32 Off, Size; } bo[UKE_MINK_MAX_ARGS];
    uke_u32 hdrBytes;
    uke_u32 i;

    if (inWireBuf == 0 || inWireLen < 12U) {
        return 0;
    }

    counts = expectedCounts;
    nBI = UKE_MINK_NUM_BI(counts);
    nBO = UKE_MINK_NUM_BO(counts);
    nOI = UKE_MINK_NUM_OI(counts);
    nOO = UKE_MINK_NUM_OO(counts);
    total = nBI + nBO + nOI + nOO;
    if (total > UKE_MINK_MAX_ARGS) {
        return 0;
    }
    hdrBytes = 12U + (total * 8U);
    if (hdrBytes > inWireLen) {
        return 0;
    }

    if (ioArgs == 0) {
        return (total == 0U) ? 1 : 0;
    }

    /* Snapshot and check every descriptor before publishing any BO or OO. */
    for (i = nBI; i < (nBI + nBO); ++i) {
        uke_u32 descOff = 12U + (i * 8U);
        uke_u32 off = GetLe32(inWireBuf + descOff + 0U);
        uke_u32 sz  = GetLe32(inWireBuf + descOff + 4U);
        if (sz > ioArgs[i].Size || off > inWireLen || sz > (inWireLen - off) ||
            (sz != 0U && off < hdrBytes)) {
            return 0;
        }
        bo[i].Off = off;
        bo[i].Size = sz;
    }

    for (i = nBI; i < (nBI + nBO); ++i) {
        /* A NULL destination explicitly discards this BO (e.g. the request echo). */
        if (bo[i].Size != 0U && ioArgs[i].Ptr != 0) {
            CopyBytes((uke_u8 *)ioArgs[i].Ptr, inWireBuf + bo[i].Off, bo[i].Size);
        }
        ioArgs[i].Size = bo[i].Size;
    }

    /* Unmarshal OO object handles (in-place inside WireIn, written by TZ) */
    for (i = nBI + nBO + nOI; i < total; ++i) {
        uke_u32 descOff = 12U + (i * 8U);
        ioArgs[i].Handle = (uke_i32)GetLe32(inWireBuf + descOff + 0U);
        ioArgs[i].IsObj = 1U;
    }

    return 1;
}

void UkeQteePrepareBufferedCommand(
    const UKE_QTEE_TA_CMD_REQ *req, UKE_QTEE_TA_CMD_RSP *rsp,
    char name[UKE_QTEE_TA_NAME_MAX], uke_u8 *reqCopy, uke_u32 reqLen
)
{
    CopyBytes((uke_u8 *)name, (const uke_u8 *)req->AppName, UKE_QTEE_TA_NAME_MAX);
    name[UKE_QTEE_TA_NAME_MAX - 1U] = '\0';
    CopyBytes(reqCopy, req->ReqData, reqLen);
    ZeroBytes((uke_u8 *)rsp, sizeof(*rsp));
}

uke_u32 UkeMinkBuildClientCredsCbor(
    uke_u64 timestampMs,
    uke_u8 *outBuf,
    uke_u32 outCap
)
{
    /*
     * Canonical CBOR map with 2 integer-keyed entries matching libminkdescriptor.so:
     *   A2            -> map(2)
     *   01 00         -> key 1 (UID): 0 (root/kernel)
     *   06 1B <8B BE> -> key 6 (timestamp_ms): uint64 big-endian
     * Total = 13 bytes.
     */
    if (outBuf == 0 || outCap < 13U) {
        return 0U;
    }
    outBuf[0]  = 0xA2U;
    outBuf[1]  = 0x01U;
    outBuf[2]  = 0x00U;
    outBuf[3]  = 0x06U;
    outBuf[4]  = 0x1BU;
    outBuf[5]  = (uke_u8)((timestampMs >> 56U) & 0xFFU);
    outBuf[6]  = (uke_u8)((timestampMs >> 48U) & 0xFFU);
    outBuf[7]  = (uke_u8)((timestampMs >> 40U) & 0xFFU);
    outBuf[8]  = (uke_u8)((timestampMs >> 32U) & 0xFFU);
    outBuf[9]  = (uke_u8)((timestampMs >> 24U) & 0xFFU);
    outBuf[10] = (uke_u8)((timestampMs >> 16U) & 0xFFU);
    outBuf[11] = (uke_u8)((timestampMs >> 8U) & 0xFFU);
    outBuf[12] = (uke_u8)(timestampMs & 0xFFU);
    return 13U;
}

uke_u32 UkeDevAuthBuildCmd(
    uke_u32 cmdId,
    const uke_u8 *payload,
    uke_u32 payloadLen,
    uke_u8 *outReqBuf,
    uke_u32 outReqCap
)
{
    if (outReqBuf == 0 || outReqCap < UKE_DEVAUTH_BUF_BYTES || payloadLen > UKE_DEVAUTH_DATA_MAX) {
        return 0U;
    }
    if (payloadLen > 0U && payload == 0) {
        return 0U;
    }

    ZeroBytes(outReqBuf, UKE_DEVAUTH_BUF_BYTES);
    PutLe32(outReqBuf + 0U, UKE_DEVAUTH_MSG_VERSION);
    PutLe32(outReqBuf + 4U, cmdId);
    PutLe32(outReqBuf + 8U, payloadLen);
    if (payloadLen > 0U) {
        CopyBytes(outReqBuf + 12U, payload, payloadLen);
    }
    return UKE_DEVAUTH_BUF_BYTES;
}

int UkeDevAuthParseRsp(
    const uke_u8 *rspBuf,
    uke_u32 rspLen,
    uke_i32 *outTaStatus,
    uke_u8 *outData,
    uke_u32 outDataCap,
    uke_u32 *outDataLen
)
{
    uke_i32 st;
    uke_u32 dlen;

    if (outDataLen == 0) {
        return 0;
    }
    *outDataLen = 0U;
    if (rspBuf == 0 || rspLen < 8U || outTaStatus == 0) {
        return 0;
    }

    st   = (uke_i32)GetLe32(rspBuf + 0U);
    dlen = GetLe32(rspBuf + 4U);
    *outTaStatus = st;

    if (dlen > UKE_DEVAUTH_DATA_MAX || dlen > rspLen - 8U || dlen > outDataCap ||
        (dlen != 0U && outData == 0)) {
        return 0;
    }

    if (dlen != 0U) {
        CopyBytes(outData, rspBuf + 8U, dlen);
    }
    *outDataLen = dlen;
    return 1;
}

uke_u32 UkeDevAuthPackTokenGetPayload(
    const uke_u8 uid[16],
    const uke_u8 keyMeta[4],
    const uke_u8 challenge[16],
    uke_u8 *outBuf,
    uke_u32 outCap
)
{
    static const char kHex[] = "0123456789abcdef";
    uke_u32 i;

    if (uid == 0 || keyMeta == 0 || challenge == 0 || outBuf == 0 || outCap < 56U) {
        return 0U;
    }

    for (i = 0U; i < 16U; ++i) {
        outBuf[(i * 2U) + 0U] = (uke_u8)kHex[(uid[i] >> 4U) & 0xFU];
        outBuf[(i * 2U) + 1U] = (uke_u8)kHex[uid[i] & 0xFU];
    }
    for (i = 0U; i < 4U; ++i) {
        outBuf[32U + (i * 2U) + 0U] = (uke_u8)kHex[(keyMeta[i] >> 4U) & 0xFU];
        outBuf[32U + (i * 2U) + 1U] = (uke_u8)kHex[keyMeta[i] & 0xFU];
    }
    CopyBytes(outBuf + 40U, challenge, 16U);
    return 56U;
}

uke_u32 UkeDevAuthCrc32(const uke_u8 *data, uke_u32 len)
{
    uke_u32 crc = 0xFFFFFFFFU;
    uke_u32 i, b;

    if (data == 0) {
        return 0U;
    }
    for (i = 0U; i < len; ++i) {
        crc ^= (uke_u32)data[i];
        for (b = 0U; b < 8U; ++b) {
            if ((crc & 1U) != 0U) {
                crc = (crc >> 1U) ^ 0xEDB88320U;
            } else {
                crc >>= 1U;
            }
        }
    }
    return ~crc;
}

static void PutLe64(uke_u8 *p, uke_u64 v)
{
    PutLe32(p + 0U, (uke_u32)(v & 0xFFFFFFFFULL));
    PutLe32(p + 4U, (uke_u32)((v >> 32U) & 0xFFFFFFFFULL));
}

int UkeQteeRpmbFormatInitRsp(
    uke_u8 *sharedBuf,
    uke_u32 sharedCap,
    uke_u32 reqVersion,
    uke_i32 status,
    uke_u32 numSectors,
    uke_u32 relWrCount,
    uke_u32 devType
)
{
    if (sharedBuf == 0 || sharedCap < 0x28U) {
        return 0;
    }
    PutLe32(sharedBuf + 0x00U, UKE_RPMB_LISTENER_CMD_INIT);
    if (reqVersion == 1U) {
        PutLe32(sharedBuf + 0x04U, 1U);
        PutLe32(sharedBuf + 0x08U, (uke_u32)status);
        PutLe32(sharedBuf + 0x0CU, numSectors);
        PutLe32(sharedBuf + 0x10U, relWrCount);
    } else {
        PutLe32(sharedBuf + 0x04U, 2U);
        PutLe32(sharedBuf + 0x08U, (uke_u32)status);
        PutLe32(sharedBuf + 0x0CU, numSectors);
        PutLe32(sharedBuf + 0x10U, relWrCount);
        PutLe32(sharedBuf + 0x14U, devType);
        ZeroBytes(sharedBuf + 0x18U, 16U);
    }
    return 1;
}

int UkeQteeRpmbFormatRwRsp(
    uke_u8 *sharedBuf,
    uke_u32 sharedCap,
    uke_i32 status,
    uke_u32 rspBytes
)
{
    if (sharedBuf == 0 || sharedCap < UKE_RPMB_LISTENER_RSP_OFFSET) {
        return 0;
    }
    PutLe32(sharedBuf + 0x04U, (uke_u32)status);
    PutLe32(sharedBuf + 0x08U, rspBytes);
    PutLe32(sharedBuf + 0x0CU, UKE_RPMB_LISTENER_RSP_OFFSET);
    return 1;
}

int UkeQteeRpmbFormatPartCfgRsp(uke_u8 *sharedBuf, uke_u32 sharedCap)
{
    if (sharedBuf == 0 || sharedCap < 0x10U) {
        return 0;
    }
    PutLe32(sharedBuf + 0x00U, UKE_RPMB_LISTENER_CMD_PART_CFG);
    PutLe32(sharedBuf + 0x04U, (uke_u32)-1);
    PutLe32(sharedBuf + 0x08U, 0U);
    PutLe32(sharedBuf + 0x0CU, 0x10U);
    return 1;
}

static int MemFsPathEq(const char *a, const char *b)
{
    uke_u32 i;
    for (i = 0U; i < UKE_MEMFS_MAX_PATH; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
        if (a[i] == '\0') {
            return 1;
        }
    }
    return 0;
}

static void MemFsCopyPath(char dst[UKE_MEMFS_MAX_PATH], const uke_u8 *src)
{
    uke_u32 i;
    for (i = 0U; i < (UKE_MEMFS_MAX_PATH - 1U); ++i) {
        dst[i] = (char)src[i];
        if (dst[i] == '\0') {
            return;
        }
    }
    dst[UKE_MEMFS_MAX_PATH - 1U] = '\0';
}

static int MemFsFindFile(const UKE_QTEE_MEMFS *fs, const char *path)
{
    uke_u32 i;
    for (i = 0U; i < UKE_MEMFS_MAX_FILES; ++i) {
        if (fs->Files[i].InUse != 0U && MemFsPathEq(fs->Files[i].Path, path)) {
            return (int)i;
        }
    }
    return -1;
}

uke_i32 UkeQteeMemFsDispatch(
    UKE_QTEE_MEMFS *fs,
    uke_u8 *sharedBuf,
    uke_u32 sharedCap,
    uke_u32 *outCmdId
)
{
    uke_u32 cmdId;
    if (outCmdId != 0) {
        *outCmdId = 0U;
    }
    if (fs == 0 || sharedBuf == 0 || sharedCap < UKE_FS_LISTENER_BUF_MIN) {
        return -1;
    }

    cmdId = GetLe32(sharedBuf + 0U);
    if (outCmdId != 0) {
        *outCmdId = cmdId;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_OPEN) {
        char path[UKE_MEMFS_MAX_PATH];
        uke_u32 flags = GetLe32(sharedBuf + 0x104U);
        int fIdx;
        uke_u32 fdIdx;

        MemFsCopyPath(path, sharedBuf + 4U);
        fIdx = MemFsFindFile(fs, path);
        if (fIdx < 0) {
            if ((flags & 0x40U) != 0U) { /* O_CREAT */
                uke_u32 i;
                for (i = 0U; i < UKE_MEMFS_MAX_FILES; ++i) {
                    if (fs->Files[i].InUse == 0U) {
                        fs->Files[i].InUse = 1U;
                        fs->Files[i].Size = 0U;
                        MemFsCopyPath(fs->Files[i].Path, (const uke_u8 *)path);
                        fIdx = (int)i;
                        break;
                    }
                }
            }
            if (fIdx < 0) {
                fs->LastErrno = 2; /* ENOENT */
                PutLe32(sharedBuf + 4U, (uke_u32)-1);
                return 0;
            }
        } else if ((flags & 0x200U) != 0U) { /* O_TRUNC */
            fs->Files[fIdx].Size = 0U;
        }

        for (fdIdx = 0U; fdIdx < UKE_MEMFS_MAX_FDS; ++fdIdx) {
            if (fs->Fds[fdIdx].InUse == 0U) {
                fs->Fds[fdIdx].InUse = 1U;
                fs->Fds[fdIdx].FileIdx = (uke_u8)fIdx;
                fs->Fds[fdIdx].Pos = ((flags & 0x400U) != 0U) ? fs->Files[fIdx].Size : 0U;
                PutLe32(sharedBuf + 4U, 100U + fdIdx);
                return 0;
            }
        }
        fs->LastErrno = 24; /* EMFILE */
        PutLe32(sharedBuf + 4U, (uke_u32)-1);
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_READ) {
        uke_i32 fd = (uke_i32)GetLe32(sharedBuf + 4U);
        uke_u32 count = GetLe32(sharedBuf + 8U);
        uke_u32 fdIdx;
        UKE_QTEE_MEMFS_FILE *f;
        uke_u32 avail;
        uke_u32 toRead;

        if (fd < 100 || fd >= (100 + (uke_i32)UKE_MEMFS_MAX_FDS)) {
            fs->LastErrno = 9; /* EBADF */
            PutLe32(sharedBuf + UKE_FS_LISTENER_READ_RET_OFF, (uke_u32)-1);
            return 0;
        }
        fdIdx = (uke_u32)(fd - 100);
        if (fs->Fds[fdIdx].InUse == 0U) {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + UKE_FS_LISTENER_READ_RET_OFF, (uke_u32)-1);
            return 0;
        }
        f = &fs->Files[fs->Fds[fdIdx].FileIdx];
        if (count > UKE_FS_LISTENER_MAX_IO) {
            count = UKE_FS_LISTENER_MAX_IO;
        }
        avail = (fs->Fds[fdIdx].Pos < f->Size) ? (f->Size - fs->Fds[fdIdx].Pos) : 0U;
        toRead = (count < avail) ? count : avail;
        if (toRead > 0U) {
            CopyBytes(sharedBuf + 4U, f->Data + fs->Fds[fdIdx].Pos, toRead);
            fs->Fds[fdIdx].Pos += toRead;
        }
        PutLe32(sharedBuf + UKE_FS_LISTENER_READ_RET_OFF, toRead);
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_WRITE) {
        uke_i32 fd = (uke_i32)GetLe32(sharedBuf + 4U);
        uke_u32 count = GetLe32(sharedBuf + UKE_FS_LISTENER_WRITE_LEN_OFF);
        uke_u32 fdIdx;
        UKE_QTEE_MEMFS_FILE *f;
        uke_u32 room;
        uke_u32 toWrite;

        if (fd < 100 || fd >= (100 + (uke_i32)UKE_MEMFS_MAX_FDS)) {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
            return 0;
        }
        fdIdx = (uke_u32)(fd - 100);
        if (fs->Fds[fdIdx].InUse == 0U) {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
            return 0;
        }
        f = &fs->Files[fs->Fds[fdIdx].FileIdx];
        if (count > UKE_FS_LISTENER_MAX_IO) {
            count = UKE_FS_LISTENER_MAX_IO;
        }
        room = (fs->Fds[fdIdx].Pos < UKE_MEMFS_MAX_FILE_BYTES)
               ? (UKE_MEMFS_MAX_FILE_BYTES - fs->Fds[fdIdx].Pos) : 0U;
        toWrite = (count < room) ? count : room;
        if (toWrite > 0U) {
            CopyBytes(f->Data + fs->Fds[fdIdx].Pos, sharedBuf + 8U, toWrite);
            fs->Fds[fdIdx].Pos += toWrite;
            if (fs->Fds[fdIdx].Pos > f->Size) {
                f->Size = fs->Fds[fdIdx].Pos;
            }
        }
        PutLe32(sharedBuf + 4U, toWrite);
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_CLOSE) {
        uke_i32 fd = (uke_i32)GetLe32(sharedBuf + 4U);
        if (fd >= 100 && fd < (100 + (uke_i32)UKE_MEMFS_MAX_FDS)) {
            fs->Fds[fd - 100].InUse = 0U;
            PutLe32(sharedBuf + 4U, 0U);
        } else {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
        }
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_LSEEK) {
        uke_i32 fd = (uke_i32)GetLe32(sharedBuf + 4U);
        uke_i32 off = (uke_i32)GetLe32(sharedBuf + 8U);
        uke_u32 whence = GetLe32(sharedBuf + 12U);
        uke_u32 fdIdx;
        uke_i64 base;
        uke_i64 next;

        if (fd < 100 || fd >= (100 + (uke_i32)UKE_MEMFS_MAX_FDS) || fs->Fds[fd - 100].InUse == 0U) {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
            return 0;
        }
        fdIdx = (uke_u32)(fd - 100);
        if (whence == 0U) {
            base = 0;
        } else if (whence == 1U) {
            base = (uke_i64)fs->Fds[fdIdx].Pos;
        } else if (whence == 2U) {
            base = (uke_i64)fs->Files[fs->Fds[fdIdx].FileIdx].Size;
        } else {
            fs->LastErrno = 22; /* EINVAL */
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
            return 0;
        }
        next = base + (uke_i64)off;
        if (next < 0 || next > (uke_i64)UKE_MEMFS_MAX_FILE_BYTES) {
            fs->LastErrno = 22;
            PutLe32(sharedBuf + 4U, (uke_u32)-1);
            return 0;
        }
        fs->Fds[fdIdx].Pos = (uke_u32)next;
        PutLe32(sharedBuf + 4U, (uke_u32)next);
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_FSTAT) {
        uke_i32 fd = (uke_i32)GetLe32(sharedBuf + 4U);
        ZeroBytes(sharedBuf + 4U, 0x64U);
        if (fd < 100 || fd >= (100 + (uke_i32)UKE_MEMFS_MAX_FDS) || fs->Fds[fd - 100].InUse == 0U) {
            fs->LastErrno = 9;
            PutLe32(sharedBuf + 0x64U, (uke_u32)-1);
            return 0;
        }
        PutLe64(sharedBuf + 0x04U, 1ULL);      /* st_dev */
        PutLe32(sharedBuf + 0x14U, 0x8180U);   /* S_IFREG | 0600 */
        PutLe32(sharedBuf + 0x18U, 1U);        /* st_nlink */
        PutLe64(sharedBuf + 0x30U, (uke_u64)fs->Files[fs->Fds[fd - 100].FileIdx].Size);
        PutLe32(sharedBuf + 0x38U, 4096U);     /* st_blksize */
        PutLe32(sharedBuf + 0x64U, 0U);        /* ret = 0 (OK) */
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_LSTAT) {
        char path[UKE_MEMFS_MAX_PATH];
        int fIdx;
        MemFsCopyPath(path, sharedBuf + 4U);
        fIdx = MemFsFindFile(fs, path);
        ZeroBytes(sharedBuf + 4U, 0x64U);
        if (fIdx >= 0) {
            PutLe64(sharedBuf + 0x04U, 1ULL);
            PutLe32(sharedBuf + 0x14U, 0x8180U);
            PutLe32(sharedBuf + 0x18U, 1U);
            PutLe64(sharedBuf + 0x30U, (uke_u64)fs->Files[fIdx].Size);
            PutLe32(sharedBuf + 0x38U, 4096U);
            PutLe32(sharedBuf + 0x64U, 0U);
        } else {
            fs->LastErrno = 2; /* ENOENT */
            PutLe32(sharedBuf + 0x64U, (uke_u32)-1);
        }
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_FSYNC || cmdId == UKE_FS_LISTENER_CMD_MKDIR) {
        PutLe32(sharedBuf + 4U, 0U);
        return 0;
    }

    if (cmdId == UKE_FS_LISTENER_CMD_ERRNO) {
        PutLe32(sharedBuf + 4U, (uke_u32)fs->LastErrno);
        return 0;
    }

    fs->LastErrno = 38; /* ENOSYS */
    PutLe32(sharedBuf + 4U, (uke_u32)-1);
    return 0;
}
