// SPDX-License-Identifier: MIT
#include "uke_fastrpc.h"
#include <string.h>

static uint32_t RdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8U) |
           ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static uint64_t RdLe64(const uint8_t *p)
{
    return (uint64_t)RdLe32(p + 0U) | ((uint64_t)RdLe32(p + 4U) << 32U);
}

static void WrLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static void WrLe64(uint8_t *p, uint64_t v)
{
    WrLe32(p + 0U, (uint32_t)(v & 0xFFFFFFFFULL));
    WrLe32(p + 4U, (uint32_t)(v >> 32U));
}

static int IsNulTermStr(const UKE_FRPC_IOBUF *b)
{
    if (b == NULL || b->Ptr == NULL || b->Len == 0U) {
        return 0;
    }
    return (b->Ptr[b->Len - 1U] == 0U) ? 1 : 0;
}

void UkeFrpcServerInit(UKE_FRPC_SERVER *Srv, const UKE_FRPC_FS_OPS *Ops)
{
    if (Srv == NULL) {
        return;
    }
    memset(Srv, 0, sizeof(*Srv));
    if (Ops != NULL) {
        Srv->Ops = *Ops;
    }
}

void UkeFrpcServerCleanup(UKE_FRPC_SERVER *Srv)
{
    uint32_t i;
    if (Srv == NULL) {
        return;
    }
    for (i = 0U; i < UKE_FRPC_MAX_FDS; ++i) {
        if (Srv->Fds[i] != NULL) {
            if (Srv->FdIsVirt[i] == 0U && Srv->Ops.CloseFile != NULL) {
                Srv->Ops.CloseFile(Srv->Ops.UserCtx, Srv->Fds[i]);
            }
            Srv->Fds[i]      = NULL;
            Srv->FdIsVirt[i] = 0U;
        }
    }
    for (i = 0U; i < UKE_FRPC_MAX_DIRS; ++i) {
        if (Srv->Dirs[i] != NULL) {
            if (Srv->Ops.CloseDir != NULL) {
                Srv->Ops.CloseDir(Srv->Ops.UserCtx, Srv->Dirs[i]);
            }
            Srv->Dirs[i] = NULL;
        }
    }
}

int UkeFrpcDecodeInbufs(
    const uint8_t *Wire,
    uint32_t WireLen,
    uint32_t NumInBufs,
    UKE_FRPC_IOBUF OutBufs[UKE_FRPC_MAX_IOBUFS]
)
{
    uint32_t pos = 0U;
    uint32_t i;

    if (OutBufs == NULL || NumInBufs > UKE_FRPC_MAX_IOBUFS) {
        return 0;
    }
    for (i = 0U; i < UKE_FRPC_MAX_IOBUFS; ++i) {
        OutBufs[i].Ptr = NULL;
        OutBufs[i].Len = 0U;
    }

    for (i = 0U; i < NumInBufs; ++i) {
        uint32_t sz;
        if (Wire == NULL || pos > WireLen || (WireLen - pos) < 4U) {
            return 0;
        }
        sz = RdLe32(Wire + pos);
        pos += 4U;
        if (sz > 0U) {
            pos = (pos + 7U) & ~7U;
            if (pos > WireLen || sz > (WireLen - pos)) {
                return 0;
            }
            OutBufs[i].Ptr = Wire + pos;
            OutBufs[i].Len = sz;
            pos += sz;
        }
    }
    return 1;
}

uint32_t UkeFrpcEncodeOutbufs(
    uint32_t NumOutBufs,
    const UKE_FRPC_IOBUF *Bufs,
    uint8_t *OutWire,
    uint32_t OutWireCap
)
{
    uint32_t pos = 0U;
    uint32_t i;

    if (NumOutBufs == 0U) {
        return 0U;
    }
    if (Bufs == NULL || OutWire == NULL || NumOutBufs > UKE_FRPC_MAX_IOBUFS) {
        return 0U;
    }

    for (i = 0U; i < NumOutBufs; ++i) {
        uint32_t sz = Bufs[i].Len;
        if (pos > OutWireCap || (OutWireCap - pos) < 4U) {
            return 0U;
        }
        WrLe32(OutWire + pos, sz);
        pos += 4U;
        if (sz > 0U) {
            uint32_t aligned = (pos + 7U) & ~7U;
            if (aligned > OutWireCap || sz > (OutWireCap - aligned)) {
                return 0U;
            }
            if (aligned > pos) {
                memset(OutWire + pos, 0, aligned - pos);
            }
            pos = aligned;
            if (Bufs[i].Ptr != NULL) {
                memcpy(OutWire + pos, Bufs[i].Ptr, sz);
            } else {
                memset(OutWire + pos, 0, sz);
            }
            pos += sz;
        }
    }
    return pos;
}

static const char *LookupVirtualSoc0(const char *Path)
{
    static const struct {
        const char *Path;
        const char *Content;
    } kSoc0[] = {
        { "/sys/devices/soc0/soc_id",              "643\n" },
        { "/sys/devices/soc0/hw_platform",         "MTP\n" },
        { "/sys/devices/soc0/platform_subtype",    "0\n" },
        { "/sys/devices/soc0/platform_subtype_id", "0\n" },
        { "/sys/devices/soc0/platform_version",    "65536\n" },
        { "/sys/devices/soc0/revision",            "1.0\n" }
    };
    uint32_t i;
    if (Path == NULL) {
        return NULL;
    }
    for (i = 0U; i < (uint32_t)(sizeof(kSoc0) / sizeof(kSoc0[0])); ++i) {
        if (strcmp(Path, kSoc0[i].Path) == 0) {
            return kSoc0[i].Content;
        }
    }
    return NULL;
}

static uint32_t AllocVirtFdSlot(UKE_FRPC_SERVER *Srv, const char *Content)
{
    uint32_t i;
    for (i = 1U; i < UKE_FRPC_MAX_FDS; ++i) {
        if (Srv->Fds[i] == NULL && Srv->FdIsVirt[i] == 0U) {
            Srv->FdIsVirt[i]        = 1U;
            Srv->VirtFiles[i].Data  = (const uint8_t *)Content;
            Srv->VirtFiles[i].Len   = (uint32_t)strlen(Content);
            Srv->VirtFiles[i].Pos   = 0U;
            Srv->VirtFiles[i].InUse = 1U;
            Srv->Fds[i]             = &Srv->VirtFiles[i];
            return i;
        }
    }
    return 0U;
}

static uint32_t AllocFdSlot(UKE_FRPC_SERVER *Srv, void *Fh)
{
    uint32_t i;
    for (i = 1U; i < UKE_FRPC_MAX_FDS; ++i) {
        if (Srv->Fds[i] == NULL && Srv->FdIsVirt[i] == 0U) {
            Srv->Fds[i]      = Fh;
            Srv->FdIsVirt[i] = 0U;
            return i;
        }
    }
    return 0U;
}

static uint32_t AllocDirSlot(UKE_FRPC_SERVER *Srv, void *Dh)
{
    uint32_t i;
    for (i = 1U; i < UKE_FRPC_MAX_DIRS; ++i) {
        if (Srv->Dirs[i] == NULL) {
            Srv->Dirs[i] = Dh;
            return i;
        }
    }
    return 0U;
}

static void LogFs(UKE_FRPC_SERVER *Srv, const char *Tag, const char *Path, uint32_t Code)
{
    if (Srv->Ops.LogCall != NULL) {
        Srv->Ops.LogCall(Srv->Ops.UserCtx, Tag, Path ? Path : "", Code);
    }
}

static uint32_t HandleLocalCtl(
    UKE_FRPC_SERVER *Srv,
    uint32_t Method,
    uint32_t InBufs,
    const UKE_FRPC_IOBUF In[UKE_FRPC_MAX_IOBUFS],
    uint32_t OutBufs,
    uint8_t *OutWire,
    uint32_t OutWireCap,
    uint32_t *OutWireLen
)
{
    static uint8_t zeroErr[256];

    if (Method == 0U) {
        /* remotectl_open(in string name, rout u32 handle, rout string err, rout u32 errLen) */
        uint8_t primOut[8];
        UKE_FRPC_IOBUF out[2];
        uint32_t errCap = 0U;
        const char *name;

        if (InBufs < 2U || In[0].Len < 8U || !IsNulTermStr(&In[1])) {
            return UKE_FRPC_AEE_EBADPARM;
        }
        errCap = RdLe32(In[0].Ptr + 4U);
        if (errCap > sizeof(zeroErr)) {
            errCap = sizeof(zeroErr);
        }
        name = (const char *)In[1].Ptr;
        memset(zeroErr, 0, sizeof(zeroErr));

        if (strcmp(name, "apps_std") == 0) {
            WrLe32(primOut + 0U, UKE_FRPC_HANDLE_APPS_STD);
            WrLe32(primOut + 4U, 0U);
            out[0].Ptr = primOut; out[0].Len = 8U;
            out[1].Ptr = zeroErr; out[1].Len = errCap;
            *OutWireLen = UkeFrpcEncodeOutbufs((OutBufs >= 2U) ? 2U : 1U, out, OutWire, OutWireCap);
            LogFs(Srv, "CTL_OPEN", name, 0U);
            return UKE_FRPC_AEE_SUCCESS;
        }
        WrLe32(primOut + 0U, 0U);
        WrLe32(primOut + 4U, (uint32_t)-5);
        out[0].Ptr = primOut; out[0].Len = 8U;
        out[1].Ptr = zeroErr; out[1].Len = errCap;
        *OutWireLen = UkeFrpcEncodeOutbufs((OutBufs >= 2U) ? 2U : 1U, out, OutWire, OutWireCap);
        LogFs(Srv, "CTL_MISS", name, (uint32_t)-5);
        return (uint32_t)-5;
    }

    if (Method == 1U) {
        /* remotectl_close */
        uint8_t primOut[4] = { 0, 0, 0, 0 };
        UKE_FRPC_IOBUF out[2];
        uint32_t errCap = (InBufs >= 1U && In[0].Len >= 8U) ? RdLe32(In[0].Ptr + 4U) : 0U;
        if (errCap > sizeof(zeroErr)) {
            errCap = sizeof(zeroErr);
        }
        out[0].Ptr = primOut; out[0].Len = 4U;
        out[1].Ptr = zeroErr; out[1].Len = errCap;
        *OutWireLen = UkeFrpcEncodeOutbufs((OutBufs >= 2U) ? 2U : 1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    return UKE_FRPC_AEE_EUNSUPPORTED;
}

static uint32_t HandleAppsStd(
    UKE_FRPC_SERVER *Srv,
    uint32_t Method,
    const uint8_t *PrimIn,
    uint32_t PrimInLen,
    uint32_t InBufs,
    const UKE_FRPC_IOBUF In[UKE_FRPC_MAX_IOBUFS],
    uint32_t OutBufs,
    uint8_t *OutWire,
    uint32_t OutWireCap,
    uint32_t *OutWireLen
)
{
    uint8_t *chunkBuf = Srv->ReadChunkBuf;
    UKE_FRPC_IOBUF out[2];

    switch (Method) {
    case 0U: { /* apps_std_fopen(name, mode) -> fd */
        uint8_t primOut[4];
        const char *name;
        const char *mode;
        const char *virt;
        void *fh;
        uint32_t fd;
        if (InBufs < 3U || !IsNulTermStr(&In[1]) || !IsNulTermStr(&In[2])) {
            return UKE_FRPC_AEE_EBADPARM;
        }
        name = (const char *)In[1].Ptr;
        mode = (const char *)In[2].Ptr;
        virt = LookupVirtualSoc0(name);
        if (virt != NULL) {
            fd = AllocVirtFdSlot(Srv, virt);
            if (fd == 0U) return UKE_FRPC_AEE_ENOMEMORY;
            Srv->OpenOkCount++;
            LogFs(Srv, "FOPEN_SOC0", name, fd);
            WrLe32(primOut, fd);
            out[0].Ptr = primOut; out[0].Len = 4U;
            *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
            return UKE_FRPC_AEE_SUCCESS;
        }
        fh = (Srv->Ops.OpenFile != NULL) ? Srv->Ops.OpenFile(Srv->Ops.UserCtx, NULL, name, mode) : NULL;
        if (fh == NULL) {
            Srv->OpenErrCount++;
            LogFs(Srv, "FOPEN_ERR", name, UKE_FRPC_AEE_ENOSUCH);
            return UKE_FRPC_AEE_EFAILED;
        }
        fd = AllocFdSlot(Srv, fh);
        if (fd == 0U) {
            if (Srv->Ops.CloseFile != NULL) Srv->Ops.CloseFile(Srv->Ops.UserCtx, fh);
            return UKE_FRPC_AEE_ENOMEMORY;
        }
        Srv->OpenOkCount++;
        LogFs(Srv, "FOPEN_OK", name, fd);
        WrLe32(primOut, fd);
        out[0].Ptr = primOut; out[0].Len = 4U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 2U: { /* apps_std_fflush(fd) */
        if (OutBufs >= 1U) {
            uint8_t z[4] = { 0, 0, 0, 0 };
            out[0].Ptr = z; out[0].Len = 4U;
            *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        }
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 3U: { /* apps_std_fclose(fd) */
        uint32_t fd;
        if (PrimInLen < 4U) return UKE_FRPC_AEE_EBADPARM;
        fd = RdLe32(PrimIn);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if (Srv->FdIsVirt[fd] == 0U && Srv->Ops.CloseFile != NULL) {
            Srv->Ops.CloseFile(Srv->Ops.UserCtx, Srv->Fds[fd]);
        }
        Srv->Fds[fd]      = NULL;
        Srv->FdIsVirt[fd] = 0U;
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 4U: { /* apps_std_fread(fd, bufSize) -> (written, isEof), buf[bufSize] */
        uint8_t primOut[8];
        uint32_t fd, reqSize, allocSize;
        int32_t got;
        if (PrimInLen < 8U) return UKE_FRPC_AEE_EBADPARM;
        fd      = RdLe32(PrimIn + 0U);
        reqSize = RdLe32(PrimIn + 4U);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        allocSize = (reqSize > UKE_FRPC_MAX_READ_CHUNK) ? UKE_FRPC_MAX_READ_CHUNK : reqSize;
        if (Srv->FdIsVirt[fd] != 0U) {
            UKE_FRPC_VFILE *vf = &Srv->VirtFiles[fd];
            uint32_t rem = (vf->Pos < vf->Len) ? (vf->Len - vf->Pos) : 0U;
            uint32_t n = (allocSize < rem) ? allocSize : rem;
            if (n > 0U) {
                memcpy(chunkBuf, vf->Data + vf->Pos, n);
                vf->Pos += n;
            }
            got = (int32_t)n;
        } else {
            if (Srv->Ops.ReadFile == NULL) return UKE_FRPC_AEE_EFAILED;
            got = (allocSize > 0U) ? Srv->Ops.ReadFile(Srv->Ops.UserCtx, Srv->Fds[fd], chunkBuf, allocSize) : 0;
        }
        if (got < 0) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if ((uint32_t)got < allocSize) {
            memset(chunkBuf + (uint32_t)got, 0, allocSize - (uint32_t)got);
        }
        Srv->ReadBytes += (uint32_t)got;
        WrLe32(primOut + 0U, (uint32_t)got);
        WrLe32(primOut + 4U, ((uint32_t)got < allocSize) ? 1U : 0U);
        out[0].Ptr = primOut;  out[0].Len = 8U;
        out[1].Ptr = chunkBuf; out[1].Len = allocSize;
        *OutWireLen = UkeFrpcEncodeOutbufs((OutBufs >= 2U) ? 2U : 1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 5U: { /* apps_std_fwrite(fd, buf) -> (written, isEof) */
        uint8_t primOut[8];
        uint32_t fd;
        int32_t bw;
        if (PrimInLen < 4U || InBufs < 2U) return UKE_FRPC_AEE_EBADPARM;
        fd = RdLe32(PrimIn + 0U);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL ||
            Srv->FdIsVirt[fd] != 0U || Srv->Ops.WriteFile == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        bw = (In[1].Len > 0U) ? Srv->Ops.WriteFile(Srv->Ops.UserCtx, Srv->Fds[fd], In[1].Ptr, In[1].Len) : 0;
        if (bw < 0) {
            return UKE_FRPC_AEE_EFAILED;
        }
        Srv->WriteBytes += (uint32_t)bw;
        WrLe32(primOut + 0U, (uint32_t)bw);
        WrLe32(primOut + 4U, ((uint32_t)bw < In[1].Len) ? 1U : 0U);
        out[0].Ptr = primOut; out[0].Len = 8U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 8U: { /* apps_std_ftell(fd) -> (pos) */
        uint8_t primOut[4];
        uint32_t fd;
        int64_t pos;
        if (PrimInLen < 4U) return UKE_FRPC_AEE_EBADPARM;
        fd = RdLe32(PrimIn + 0U);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if (Srv->FdIsVirt[fd] != 0U) {
            pos = (int64_t)Srv->VirtFiles[fd].Pos;
        } else {
            if (Srv->Ops.TellFile == NULL) return UKE_FRPC_AEE_EFAILED;
            pos = Srv->Ops.TellFile(Srv->Ops.UserCtx, Srv->Fds[fd]);
        }
        if (pos < 0) return UKE_FRPC_AEE_EFAILED;
        WrLe32(primOut, (uint32_t)pos);
        out[0].Ptr = primOut; out[0].Len = 4U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 9U: { /* apps_std_fseek(fd, offset, whence) */
        uint32_t fd, whence;
        int32_t off;
        if (PrimInLen < 12U) return UKE_FRPC_AEE_EBADPARM;
        fd     = RdLe32(PrimIn + 0U);
        off    = (int32_t)RdLe32(PrimIn + 4U);
        whence = RdLe32(PrimIn + 8U);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL || whence > 2U) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if (Srv->FdIsVirt[fd] != 0U) {
            UKE_FRPC_VFILE *vf = &Srv->VirtFiles[fd];
            int64_t base = (whence == 1U) ? (int64_t)vf->Pos : ((whence == 2U) ? (int64_t)vf->Len : 0LL);
            int64_t np = base + (int64_t)off;
            if (np < 0LL || np > (int64_t)vf->Len) return UKE_FRPC_AEE_EFAILED;
            vf->Pos = (uint32_t)np;
            return UKE_FRPC_AEE_SUCCESS;
        }
        if (Srv->Ops.SeekFile == NULL ||
            Srv->Ops.SeekFile(Srv->Ops.UserCtx, Srv->Fds[fd], (int64_t)off, (int)whence) < 0) {
            return UKE_FRPC_AEE_EFAILED;
        }
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 10U: { /* apps_std_flen(fd) -> (u64 len) */
        uint8_t primOut[8];
        uint32_t fd;
        int64_t flen;
        if (PrimInLen < 4U) return UKE_FRPC_AEE_EBADPARM;
        fd = RdLe32(PrimIn + 0U);
        if (fd == 0U || fd >= UKE_FRPC_MAX_FDS || Srv->Fds[fd] == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if (Srv->FdIsVirt[fd] != 0U) {
            flen = (int64_t)Srv->VirtFiles[fd].Len;
        } else {
            if (Srv->Ops.FileLen == NULL) return UKE_FRPC_AEE_EFAILED;
            flen = Srv->Ops.FileLen(Srv->Ops.UserCtx, Srv->Fds[fd]);
        }
        if (flen < 0) return UKE_FRPC_AEE_EFAILED;
        WrLe64(primOut, (uint64_t)flen);
        out[0].Ptr = primOut; out[0].Len = 8U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 19U: { /* apps_std_fopen_with_env(env, delim, name, mode) -> fd */
        uint8_t primOut[4];
        const char *envName;
        const char *name;
        const char *mode;
        const char *virt;
        void *fh;
        uint32_t fd;
        if (InBufs < 5U || !IsNulTermStr(&In[1]) || !IsNulTermStr(&In[3]) || !IsNulTermStr(&In[4])) {
            return UKE_FRPC_AEE_EBADPARM;
        }
        envName = (const char *)In[1].Ptr;
        name    = (const char *)In[3].Ptr;
        mode    = (const char *)In[4].Ptr;
        virt = LookupVirtualSoc0(name);
        if (virt != NULL) {
            fd = AllocVirtFdSlot(Srv, virt);
            if (fd == 0U) return UKE_FRPC_AEE_ENOMEMORY;
            Srv->OpenOkCount++;
            LogFs(Srv, "FOPEN_ENV_SOC0", name, fd);
            WrLe32(primOut, fd);
            out[0].Ptr = primOut; out[0].Len = 4U;
            *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
            return UKE_FRPC_AEE_SUCCESS;
        }
        fh = (Srv->Ops.OpenFile != NULL) ? Srv->Ops.OpenFile(Srv->Ops.UserCtx, envName, name, mode) : NULL;
        if (fh == NULL) {
            Srv->OpenErrCount++;
            LogFs(Srv, "FOPEN_ENV_ERR", name, UKE_FRPC_AEE_ENOSUCH);
            return UKE_FRPC_AEE_EFAILED;
        }
        fd = AllocFdSlot(Srv, fh);
        if (fd == 0U) {
            if (Srv->Ops.CloseFile != NULL) Srv->Ops.CloseFile(Srv->Ops.UserCtx, fh);
            return UKE_FRPC_AEE_ENOMEMORY;
        }
        Srv->OpenOkCount++;
        LogFs(Srv, "FOPEN_ENV_OK", name, fd);
        WrLe32(primOut, fd);
        out[0].Ptr = primOut; out[0].Len = 4U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 26U: { /* apps_std_opendir(name) -> (u64 dirHandle) */
        uint8_t primOut[8];
        const char *path;
        void *dh;
        uint32_t slot;
        if (InBufs < 2U || !IsNulTermStr(&In[1])) return UKE_FRPC_AEE_EBADPARM;
        path = (const char *)In[1].Ptr;
        dh = (Srv->Ops.OpenDir != NULL) ? Srv->Ops.OpenDir(Srv->Ops.UserCtx, path) : NULL;
        if (dh == NULL) {
            LogFs(Srv, "OPENDIR_ERR", path, UKE_FRPC_AEE_EFAILED);
            return UKE_FRPC_AEE_EFAILED;
        }
        slot = AllocDirSlot(Srv, dh);
        if (slot == 0U) {
            if (Srv->Ops.CloseDir != NULL) Srv->Ops.CloseDir(Srv->Ops.UserCtx, dh);
            return UKE_FRPC_AEE_ENOMEMORY;
        }
        LogFs(Srv, "OPENDIR_OK", path, slot);
        WrLe64(primOut, (uint64_t)slot);
        out[0].Ptr = primOut; out[0].Len = 8U;
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 27U: { /* apps_std_closedir(u64 dirHandle) */
        uint64_t slot;
        if (PrimInLen < 8U) return UKE_FRPC_AEE_EBADPARM;
        slot = RdLe64(PrimIn);
        if (slot == 0ULL || slot >= UKE_FRPC_MAX_DIRS || Srv->Dirs[slot] == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        if (Srv->Ops.CloseDir != NULL) {
            Srv->Ops.CloseDir(Srv->Ops.UserCtx, Srv->Dirs[slot]);
        }
        Srv->Dirs[slot] = NULL;
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 28U: { /* apps_std_readdir(u64 dirHandle) -> { u32 ino; char name[256]; u32 isEof; } (264 B) */
        uint8_t primOut[264];
        uint64_t slot;
        int rc;
        if (PrimInLen < 8U) return UKE_FRPC_AEE_EBADPARM;
        slot = RdLe64(PrimIn);
        if (slot == 0ULL || slot >= UKE_FRPC_MAX_DIRS || Srv->Dirs[slot] == NULL || Srv->Ops.ReadDir == NULL) {
            return UKE_FRPC_AEE_EFAILED;
        }
        memset(primOut, 0, sizeof(primOut));
        rc = Srv->Ops.ReadDir(Srv->Ops.UserCtx, Srv->Dirs[slot], (char *)(primOut + 4U), 255U);
        if (rc < 0) return UKE_FRPC_AEE_EFAILED;
        WrLe32(primOut + 0U, 0U);
        WrLe32(primOut + 260U, (rc == 0) ? 1U : 0U);
        out[0].Ptr = primOut; out[0].Len = sizeof(primOut);
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 29U: { /* apps_std_mkdir(name, mode) */
        const char *path;
        if (InBufs < 2U || !IsNulTermStr(&In[1])) return UKE_FRPC_AEE_EBADPARM;
        path = (const char *)In[1].Ptr;
        if (Srv->Ops.MkDir == NULL || Srv->Ops.MkDir(Srv->Ops.UserCtx, path) != 0) {
            return UKE_FRPC_AEE_EFAILED;
        }
        LogFs(Srv, "MKDIR_OK", path, 0U);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 31U: { /* apps_std_stat(name) -> 96-byte stat struct (extended method ID 31) */
        uint8_t primOut[96];
        UKE_FRPC_STAT st;
        const char *path;
        const char *virt;
        if (InBufs < 2U || !IsNulTermStr(&In[1])) return UKE_FRPC_AEE_EBADPARM;
        path = (const char *)In[1].Ptr;
        memset(&st, 0, sizeof(st));
        virt = LookupVirtualSoc0(path);
        if (virt != NULL) {
            st.Size     = (uint64_t)strlen(virt);
            st.IsDir    = 0U;
            st.Mode     = 0100444U;
            st.MtimeSec = 1700000000LL;
        } else if (Srv->Ops.StatPath == NULL || Srv->Ops.StatPath(Srv->Ops.UserCtx, path, &st) != 0) {
            LogFs(Srv, "STAT_ERR", path, UKE_FRPC_AEE_ENOSUCH);
            return UKE_FRPC_AEE_EFAILED;
        }
        memset(primOut, 0, sizeof(primOut));
        WrLe64(primOut + 0U,  0ULL);                             /* tsz */
        WrLe64(primOut + 8U,  1ULL);                             /* dev */
        WrLe64(primOut + 16U, 1ULL);                             /* ino */
        WrLe32(primOut + 24U, st.Mode ? st.Mode : (st.IsDir ? 0040755U : 0100644U));
        WrLe32(primOut + 28U, 1U);                               /* nlink */
        WrLe64(primOut + 32U, 0ULL);                             /* rdev */
        WrLe64(primOut + 40U, st.Size);                          /* size */
        WrLe64(primOut + 48U, (uint64_t)st.MtimeSec);            /* atime */
        WrLe64(primOut + 56U, 0ULL);                             /* atimensec */
        WrLe64(primOut + 64U, (uint64_t)st.MtimeSec);            /* mtime */
        WrLe64(primOut + 72U, 0ULL);                             /* mtimensec */
        WrLe64(primOut + 80U, (uint64_t)st.MtimeSec);            /* ctime */
        WrLe64(primOut + 88U, 0ULL);                             /* ctimensec */
        out[0].Ptr = primOut; out[0].Len = sizeof(primOut);
        *OutWireLen = UkeFrpcEncodeOutbufs(1U, out, OutWire, OutWireCap);
        LogFs(Srv, "STAT_OK", path, (uint32_t)st.Size);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 30U: /* apps_std_rmdir(name) */
    case 32U: { /* apps_std_fremove(name) */
        const char *path;
        if (InBufs < 2U || !IsNulTermStr(&In[1])) return UKE_FRPC_AEE_EBADPARM;
        path = (const char *)In[1].Ptr;
        if (Srv->Ops.RemovePath == NULL || Srv->Ops.RemovePath(Srv->Ops.UserCtx, path) != 0) {
            LogFs(Srv, "REM_ERR", path, UKE_FRPC_AEE_ENOSUCH);
            return UKE_FRPC_AEE_EFAILED;
        }
        LogFs(Srv, "REM_OK", path, Method);
        return UKE_FRPC_AEE_SUCCESS;
    }

    case 33U: { /* apps_std_frename(oldname, newname) */
        const char *oldPath;
        const char *newPath;
        if (InBufs < 3U || !IsNulTermStr(&In[1]) || !IsNulTermStr(&In[2])) {
            return UKE_FRPC_AEE_EBADPARM;
        }
        oldPath = (const char *)In[1].Ptr;
        newPath = (const char *)In[2].Ptr;
        if (Srv->Ops.RenamePath == NULL || Srv->Ops.RenamePath(Srv->Ops.UserCtx, oldPath, newPath) != 0) {
            LogFs(Srv, "REN_ERR", newPath, UKE_FRPC_AEE_EFAILED);
            return UKE_FRPC_AEE_EFAILED;
        }
        LogFs(Srv, "REN_OK", newPath, 0U);
        return UKE_FRPC_AEE_SUCCESS;
    }

    default:
        LogFs(Srv, "STD_UNSUP", "", Method);
        return UKE_FRPC_AEE_EUNSUPPORTED;
    }
}

uint32_t UkeFrpcHandleReverseCall(
    UKE_FRPC_SERVER *Srv,
    uint32_t Handle,
    uint32_t Sc,
    const uint8_t *InWire,
    uint32_t InWireLen,
    uint8_t *OutWire,
    uint32_t OutWireCap,
    uint32_t *OutWireLen
)
{
    UKE_FRPC_IOBUF inBufs[UKE_FRPC_MAX_IOBUFS];
    uint32_t nIn     = (Sc >> 16U) & 0xFFU;
    uint32_t nOut    = (Sc >> 8U)  & 0xFFU;
    uint32_t method  = (Sc >> 24U) & 0x1FU;
    const uint8_t *primIn = NULL;
    uint32_t primInLen    = 0U;
    uint32_t res;

    if (OutWireLen != NULL) {
        *OutWireLen = 0U;
    }
    if (Srv == NULL || OutWire == NULL || OutWireLen == NULL) {
        return UKE_FRPC_AEE_EBADPARM;
    }

    Srv->ReqCount++;
    Srv->LastHandle = Handle;

    if ((Sc & 0xFFU) != 0U) {
        Srv->LastResult = UKE_FRPC_AEE_EBADPARM;
        return UKE_FRPC_AEE_EBADPARM;
    }
    if (!UkeFrpcDecodeInbufs(InWire, InWireLen, nIn, inBufs)) {
        Srv->LastResult = UKE_FRPC_AEE_EBADPARM;
        return UKE_FRPC_AEE_EBADPARM;
    }

    if (nIn > 0U && inBufs[0].Ptr != NULL) {
        primIn    = inBufs[0].Ptr;
        primInLen = inBufs[0].Len;
    }

    /* Extended method ID (method == 31): real method ID is u32 at start of inbuf[0] */
    if (method == 31U) {
        if (primIn == NULL || primInLen < 4U) {
            Srv->LastResult = UKE_FRPC_AEE_EBADPARM;
            return UKE_FRPC_AEE_EBADPARM;
        }
        method     = RdLe32(primIn);
        primIn    += 4U;
        primInLen -= 4U;
    }
    Srv->LastMethod = method;

    if (Handle == UKE_FRPC_HANDLE_REMOTECTL) {
        res = HandleLocalCtl(Srv, method, nIn, inBufs, nOut, OutWire, OutWireCap, OutWireLen);
    } else if (Handle == UKE_FRPC_HANDLE_APPS_STD) {
        res = HandleAppsStd(Srv, method, primIn, primInLen, nIn, inBufs, nOut, OutWire, OutWireCap, OutWireLen);
    } else {
        res = UKE_FRPC_AEE_EUNSUPPORTED;
    }

    Srv->LastResult = res;
    return res;
}
