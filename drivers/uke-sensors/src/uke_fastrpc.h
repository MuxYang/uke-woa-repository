// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_FRPC_HANDLE_REMOTECTL       0U
#define UKE_FRPC_HANDLE_APPS_STD        1U
#define UKE_FRPC_HANDLE_LISTENER        3U

#define UKE_FRPC_AEE_SUCCESS            0U
#define UKE_FRPC_AEE_EFAILED            1U
#define UKE_FRPC_AEE_ENOMEMORY          2U
#define UKE_FRPC_AEE_EUNSUPPORTED       20U
#define UKE_FRPC_AEE_EBADPARM           22U
#define UKE_FRPC_AEE_ENOSUCH            39U

#define UKE_FRPC_MAX_IOBUFS             8U
#define UKE_FRPC_MAX_FDS                32U
#define UKE_FRPC_MAX_DIRS               16U
#define UKE_FRPC_MAX_READ_CHUNK         8192U
#define UKE_FRPC_MAX_WIRE_OUT           11264U

typedef struct _UKE_FRPC_IOBUF {
    const uint8_t *Ptr;
    uint32_t       Len;
} UKE_FRPC_IOBUF;

typedef struct _UKE_FRPC_STAT {
    uint64_t Size;
    uint32_t IsDir;
    uint32_t Mode;
    int64_t  MtimeSec;
} UKE_FRPC_STAT;

typedef struct _UKE_FRPC_FS_OPS {
    void    *UserCtx;
    void    *(*OpenFile)(void *UserCtx, const char *Env, const char *Path, const char *Mode);
    int32_t  (*ReadFile)(void *UserCtx, void *Fh, uint8_t *Buf, uint32_t Len);
    int32_t  (*WriteFile)(void *UserCtx, void *Fh, const uint8_t *Buf, uint32_t Len);
    int64_t  (*SeekFile)(void *UserCtx, void *Fh, int64_t Offset, int Whence);
    int64_t  (*TellFile)(void *UserCtx, void *Fh);
    int64_t  (*FileLen)(void *UserCtx, void *Fh);
    void     (*CloseFile)(void *UserCtx, void *Fh);
    void    *(*OpenDir)(void *UserCtx, const char *Path);
    int      (*ReadDir)(void *UserCtx, void *Dh, char *OutName, uint32_t Cap); /* 1=entry, 0=eof, -1=err */
    void     (*CloseDir)(void *UserCtx, void *Dh);
    int      (*MkDir)(void *UserCtx, const char *Path);
    int      (*StatPath)(void *UserCtx, const char *Path, UKE_FRPC_STAT *OutStat);
    int      (*RenamePath)(void *UserCtx, const char *OldPath, const char *NewPath);
    int      (*RemovePath)(void *UserCtx, const char *Path);
    void     (*LogCall)(void *UserCtx, const char *Tag, const char *Path, uint32_t Code);
} UKE_FRPC_FS_OPS;

typedef struct _UKE_FRPC_VFILE {
    const uint8_t *Data;
    uint32_t       Len;
    uint32_t       Pos;
    uint32_t       InUse;
} UKE_FRPC_VFILE;

typedef struct _UKE_FRPC_SERVER {
    UKE_FRPC_FS_OPS Ops;
    void           *Fds[UKE_FRPC_MAX_FDS];
    uint8_t         FdIsVirt[UKE_FRPC_MAX_FDS];
    UKE_FRPC_VFILE  VirtFiles[UKE_FRPC_MAX_FDS];
    void           *Dirs[UKE_FRPC_MAX_DIRS];
    uint32_t        ReqCount;
    uint32_t        OpenOkCount;
    uint32_t        OpenErrCount;
    uint32_t        ReadBytes;
    uint32_t        WriteBytes;
    uint32_t        LastHandle;
    uint32_t        LastMethod;
    uint32_t        LastResult;
    uint8_t         ReadChunkBuf[UKE_FRPC_MAX_READ_CHUNK];
} UKE_FRPC_SERVER;

void UkeFrpcServerInit(UKE_FRPC_SERVER *Srv, const UKE_FRPC_FS_OPS *Ops);
void UkeFrpcServerCleanup(UKE_FRPC_SERVER *Srv);

/* Decode / encode adsp_listener_next2 8-byte-aligned reverse-RPC I/O buffer blobs */
int UkeFrpcDecodeInbufs(
    const uint8_t *Wire,
    uint32_t WireLen,
    uint32_t NumInBufs,
    UKE_FRPC_IOBUF OutBufs[UKE_FRPC_MAX_IOBUFS]
);

uint32_t UkeFrpcEncodeOutbufs(
    uint32_t NumOutBufs,
    const UKE_FRPC_IOBUF *Bufs,
    uint8_t *OutWire,
    uint32_t OutWireCap
);

/* Dispatch one incoming reverse-RPC call from adsp_listener_next2 */
uint32_t UkeFrpcHandleReverseCall(
    UKE_FRPC_SERVER *Srv,
    uint32_t Handle,
    uint32_t Sc,
    const uint8_t *InWire,
    uint32_t InWireLen,
    uint8_t *OutWire,
    uint32_t OutWireCap,
    uint32_t *OutWireLen
);

#ifdef __cplusplus
}
#endif
