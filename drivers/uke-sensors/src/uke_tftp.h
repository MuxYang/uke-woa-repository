// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_TFTP_OP_RRQ             1U
#define UKE_TFTP_OP_WRQ             2U
#define UKE_TFTP_OP_DATA            3U
#define UKE_TFTP_OP_ACK             4U
#define UKE_TFTP_OP_ERROR           5U
#define UKE_TFTP_OP_OACK            6U

#define UKE_TFTP_ERR_UNDEF          0U
#define UKE_TFTP_ERR_ENOENT         1U
#define UKE_TFTP_ERR_EACCESS        2U
#define UKE_TFTP_ERR_ENOSPACE       3U
#define UKE_TFTP_ERR_EBADOP         4U
#define UKE_TFTP_ERR_EOPTNEG        8U
#define UKE_TFTP_ERR_EOT            9U

#define UKE_TFTP_MAX_SESSIONS       8U
#define UKE_TFTP_MAX_BLKSIZE        4000U
#define UKE_TFTP_MAX_PATH           256U

typedef struct _UKE_TFTP_OPS {
    void *(*OpenRead)(void *UserCtx, const char *Path, uint32_t *OutFileSize);
    void *(*OpenWrite)(void *UserCtx, const char *Path);
    int32_t (*ReadAt)(void *UserCtx, void *FileHandle, uint32_t Offset, uint8_t *Buf, uint32_t Len);
    int32_t (*WriteSeq)(void *UserCtx, void *FileHandle, const uint8_t *Buf, uint32_t Len);
    void (*CloseFile)(void *UserCtx, void *FileHandle);
    int (*SendPacket)(void *UserCtx, uint32_t LocalPort, uint32_t RemoteNode, uint32_t RemotePort,
                      const uint8_t *Data, uint32_t Len);
    void (*LogEvent)(void *UserCtx, const char *Tag, const char *Path, uint32_t Code);
    void *UserCtx;
} UKE_TFTP_OPS;

typedef struct _UKE_TFTP_SESSION {
    uint32_t Active;
    uint32_t IsWrite;
    uint32_t LocalPort;
    uint32_t RemoteNode;
    uint32_t RemotePort;
    void    *FileHandle;
    uint32_t FileSize;
    uint32_t BlkSize;
    uint32_t WSize;
    uint32_t RSize;
    uint32_t Seek;
    uint32_t TimeoutMs;
    uint16_t ExpectedBlk;
    uint32_t LastCompleted;
} UKE_TFTP_SESSION;

typedef struct _UKE_TFTP_SERVER {
    UKE_TFTP_OPS     Ops;
    uint32_t         BasePort;
    uint32_t         NextTidOffset;
    UKE_TFTP_SESSION Sessions[UKE_TFTP_MAX_SESSIONS];
    uint32_t         RrqCount;
    uint32_t         WrqCount;
    uint32_t         ErrCount;
    uint32_t         BytesSent;
    uint32_t         BytesRecvd;
} UKE_TFTP_SERVER;

void UkeTftpInit(UKE_TFTP_SERVER *Srv, uint32_t BasePort, const UKE_TFTP_OPS *Ops);
void UkeTftpCleanup(UKE_TFTP_SERVER *Srv);
int  UkeTftpSanitizePath(const char *Path);

/* Return the parent length including the slash for an apps_std /DIR probe. */
size_t UkeFrpcProbeParentLength(const char *Path);
void UkeTftpHandlePacket(
    UKE_TFTP_SERVER *Srv,
    uint32_t LocalPort,
    uint32_t RemoteNode,
    uint32_t RemotePort,
    const uint8_t *Pkt,
    uint32_t Len
);

#ifdef __cplusplus
}
#endif
