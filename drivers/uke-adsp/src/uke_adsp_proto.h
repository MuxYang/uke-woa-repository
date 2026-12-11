// SPDX-License-Identifier: MIT
#pragma once

#include "uke_adsp_ioctl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) ADSP Hardware Constants
 * Verified against uke-cliffs7-board.dts, UniXNU-uke AdspProbe.cpp,
 * and live Pad 7 Windows Physical Memory resource map.
 * ========================================================================= */

#define UKE_ADSP_SMEM_PHYS_BASE         0x81D00000ULL
#define UKE_ADSP_SMEM_SPAN              0x00200000U
#define UKE_ADSP_TCSR_LOCK3_PHYS_BASE   0x01F43000ULL
#define UKE_ADSP_TCSR_LOCK3_SPAN        0x00001000U
#define UKE_ADSP_AOSS_QMP_PHYS_BASE     0x0C300000ULL
#define UKE_ADSP_AOSS_QMP_SPAN          0x00001000U
#define UKE_ADSP_APPS_RSC_PHYS_BASE     0x17A20000ULL
#define UKE_ADSP_APPS_RSC_SPAN          0x00010000U
#define UKE_ADSP_CMDDB_PHYS_BASE        0x81C60000ULL
#define UKE_ADSP_CMDDB_SPAN             0x00020000U
#define UKE_ADSP_IPCC_PHYS_BASE         0x00406000ULL
#define UKE_ADSP_IPCC_SPAN              0x00001000U

#define UKE_ADSP_CARVEOUT_BASE          0x9D400000ULL
#define UKE_ADSP_CARVEOUT_SIZE          0x04500000U /* 69 MiB */
#define UKE_ADSP_DTB_CARVEOUT_BASE      0xA1900000ULL
#define UKE_ADSP_DTB_CARVEOUT_SIZE      0x00080000U /* 512 KiB */

#define UKE_ADSP_PAS_ID_ADSP            1U
#define UKE_ADSP_PAS_ID_DTB             36U

#define UKE_ADSP_SMEM_HOST_APPS         0U
#define UKE_ADSP_SMEM_HOST_ADSP         2U
#define UKE_ADSP_SMEM_HOST_GLOBAL       0xFFFEU

#define UKE_ADSP_SMEM_ITEM_CRASH        423U
#define UKE_ADSP_SMEM_ITEM_SMP2P_OUT    429U
#define UKE_ADSP_SMEM_ITEM_SMP2P_IN     443U
#define UKE_ADSP_SMEM_ITEM_GLINK_DESC   478U
#define UKE_ADSP_SMEM_ITEM_GLINK_TX     479U
#define UKE_ADSP_SMEM_ITEM_GLINK_RX     480U
#define UKE_ADSP_GLINK_FIFO_SIZE        0x4000U     /* 16 KiB */

#define UKE_ADSP_IPCC_CLIENT_LPASS      3U
#define UKE_ADSP_IPCC_SIG_GLINK         0U          /* doorbell 0x00030000 */
#define UKE_ADSP_IPCC_SIG_SMP2P         2U          /* doorbell 0x00030002 */
#define UKE_ADSP_IPCC_REG_SEND_ID       0x000CU

/* ELF32 MDT Parser (64 segments for adsp.mdt with 53 phdrs) */
#define UKE_ADSP_ELF_MAX_SEGMENTS       64U
#define UKE_ADSP_ELF_PT_LOAD            1U
#define UKE_ADSP_ELF_QCOM_TYPE_MASK     0x07000000U
#define UKE_ADSP_ELF_QCOM_TYPE_HASH     0x02000000U
#define UKE_ADSP_ELF_QCOM_RELOC_BIT     0x08000000U

/* Status codes (0 = OK) */
#define UKE_ADSP_OK                     0U
#define UKE_ADSP_ERR_INVALID            1U
#define UKE_ADSP_ERR_NO_SPACE           2U
#define UKE_ADSP_ERR_NOT_FOUND          3U
#define UKE_ADSP_ERR_CORRUPT            4U
#define UKE_ADSP_ERR_TIMEOUT            5U
#define UKE_ADSP_ERR_ELF                6U
#define UKE_ADSP_ERR_BOUNDS             7U
#define UKE_ADSP_ERR_NOT_OPEN           8U
#define UKE_ADSP_ERR_AGAIN              9U
#define UKE_ADSP_ERR_LINK_LOST          10U

/* SMP2P constants */
#define UKE_ADSP_SMP2P_MAGIC            0x504D5324U /* "$SMP" */
#define UKE_ADSP_SMP2P_VERSION          1U
#define UKE_ADSP_SMP2P_ITEM_BYTES       340U
#define UKE_ADSP_SMP2P_MAX_ENTRIES      16U
#define UKE_ADSP_SMP2P_ENTRY_BYTES      20U
#define UKE_ADSP_SMP2P_BIT_FATAL        (1U << 0)
#define UKE_ADSP_SMP2P_BIT_READY        (1U << 1)
#define UKE_ADSP_SMP2P_BIT_HANDOVER     (1U << 2)
#define UKE_ADSP_SMP2P_BIT_STOP_ACK     (1U << 3)
#define UKE_ADSP_SMP2P_BIT_STOP         (1U << 0)

/* GLINK SMEM Native Transport constants */
#define UKE_ADSP_GLINK_VER_1            1U
#define UKE_ADSP_GLINK_FEAT_REUSE       (1U << 0)
#define UKE_ADSP_GLINK_FEAT_MIGRATION   (1U << 3)
#define UKE_ADSP_GLINK_LOCAL_FEATS      (UKE_ADSP_GLINK_FEAT_REUSE | UKE_ADSP_GLINK_FEAT_MIGRATION)
#define UKE_ADSP_GLINK_MAX_CHUNK        0x2000U
#define UKE_ADSP_GLINK_FIFO_RESERVE     16U
#define UKE_ADSP_GLINK_MAX_LOCAL_INT    10U
#define UKE_ADSP_GLINK_MAX_REMOTE_INT   128U
#define UKE_ADSP_GLINK_NAME_MAX         32U
#define UKE_ADSP_GLINK_RX_BATCH         64U
#define UKE_ADSP_GLINK_INTENT_WAIT_MS   100U
#define UKE_ADSP_GLINK_INTENT_RETRY_MS  25U

#define UKE_ADSP_GLINK_CMD_VERSION          0U
#define UKE_ADSP_GLINK_CMD_VERSION_ACK      1U
#define UKE_ADSP_GLINK_CMD_OPEN             2U
#define UKE_ADSP_GLINK_CMD_CLOSE            3U
#define UKE_ADSP_GLINK_CMD_OPEN_ACK         4U
#define UKE_ADSP_GLINK_CMD_RX_INTENT        5U
#define UKE_ADSP_GLINK_CMD_RX_DONE          6U
#define UKE_ADSP_GLINK_CMD_RX_INTENT_REQ    7U
#define UKE_ADSP_GLINK_CMD_RX_INTENT_ACK    8U
#define UKE_ADSP_GLINK_CMD_TX_DATA          9U
#define UKE_ADSP_GLINK_CMD_TX_ZERO_COPY     10U
#define UKE_ADSP_GLINK_CMD_CLOSE_ACK        11U
#define UKE_ADSP_GLINK_CMD_TX_DATA_CONT     12U
#define UKE_ADSP_GLINK_CMD_READ_NOTIF       13U
#define UKE_ADSP_GLINK_CMD_RX_DONE_REUSE    14U
#define UKE_ADSP_GLINK_CMD_SIGNALS          15U

/* GPR (Generic Packet Router) constants over GLINK "adsp_apps" */
#define UKE_GPR_HEADER_BYTES            24U
#define UKE_GPR_VERSION                 0U
#define UKE_GPR_DOMAIN_MODEM            1U
#define UKE_GPR_DOMAIN_ADSP             2U
#define UKE_GPR_DOMAIN_APPS             3U
#define UKE_GPR_PORT_APM                1U
#define UKE_GPR_OP_BASIC_RESULT         0x02001005U
#define UKE_GPR_OP_APM_GET_SPF_STATE    0x01001021U
#define UKE_GPR_OP_APM_SPF_STATE        0x02001007U

/* QRTR v1 & QCOM Service Locator (pd-mapper) constants */
#define UKE_ADSP_QRTR_VER_1             1U
#define UKE_ADSP_QRTR_VER_3             3U
#define UKE_ADSP_QRTR_HDR_V1_BYTES      32U
#define UKE_ADSP_QRTR_CTRL_BYTES        20U
#define UKE_ADSP_QRTR_LOCAL_NODE        1U
#define UKE_ADSP_QRTR_SERVLOC_PORT      1U
#define UKE_ADSP_QRTR_TFTP_PORT         0x1000U
#define UKE_ADSP_QRTR_TFTP_PORT_END     0x10FFU

static inline int UkeAdspIsTftpPort(unsigned int port)
{
    return port >= UKE_ADSP_QRTR_TFTP_PORT && port <= UKE_ADSP_QRTR_TFTP_PORT_END;
}

#define UKE_ADSP_QRTR_PORT_CTRL         0xFFFFFFFEU
#define UKE_ADSP_QRTR_NODE_BCAST        0xFFFFFFFFU

#define UKE_QMI_TFTP_SERVICE            4096U       /* 0x1000 tqftpserv */
#define UKE_QMI_TFTP_INSTANCE           1U          /* version=1, inst=0 */

#define UKE_ADSP_QRTR_TYPE_DATA         1U
#define UKE_ADSP_QRTR_TYPE_HELLO        2U
#define UKE_ADSP_QRTR_TYPE_BYE          3U
#define UKE_ADSP_QRTR_TYPE_NEW_SERVER   4U
#define UKE_ADSP_QRTR_TYPE_DEL_SERVER   5U
#define UKE_ADSP_QRTR_TYPE_DEL_CLIENT   6U
#define UKE_ADSP_QRTR_TYPE_RESUME_TX    7U
#define UKE_ADSP_QRTR_TYPE_EXIT         8U
#define UKE_ADSP_QRTR_TYPE_PING         9U
#define UKE_ADSP_QRTR_TYPE_NEW_LOOKUP   10U
#define UKE_ADSP_QRTR_TYPE_DEL_LOOKUP   11U

#define UKE_QMI_SERVREG_LOC_SERVICE     64U         /* 0x40 */
#define UKE_QMI_SERVREG_LOC_INSTANCE    0x0101U     /* version=1, inst=1 (257) */
#define UKE_QMI_SERVREG_GET_DOMAIN_LIST 0x0021U     /* 33 */
#define UKE_QMI_SERVREG_PFR             0x0024U     /* 36 */

/* =========================================================================
 * Data Structures
 * ========================================================================= */

typedef struct _UKE_ADSP_PROTO_OPS {
    void (*DelayUs)(void *UserCtx, UINT32 Microseconds);
    void (*IpccKick)(void *UserCtx, UINT16 ClientId, UINT16 SignalId);
    void *UserCtx;
    void *ArbSession; /* Kernel-mode PUKE_ARB_CLIENT_SESSION */
    UINT64 (*NowMs)(void *UserCtx);
} UKE_ADSP_PROTO_OPS;

typedef struct _UKE_ADSP_ELF_SEG {
    UINT32 Index;
    UINT32 Paddr;
    UINT32 Vaddr;
    UINT32 Filesz;
    UINT32 Memsz;
    UINT32 Flags;
    UINT32 LoadOffset;
    UINT32 NeedsFile;
} UKE_ADSP_ELF_SEG;

typedef struct _UKE_ADSP_ELF_PLAN {
    UINT32 EntryPoint;
    UINT32 PhNum;
    UINT32 LoadableCount;
    UINT32 Relocatable;
    UINT32 MinPa;
    UINT32 MaxPa;
    UINT32 RelocSize;
    UKE_ADSP_ELF_SEG Segments[UKE_ADSP_ELF_MAX_SEGMENTS];
} UKE_ADSP_ELF_PLAN;

typedef struct _UKE_ADSP_SMEM_PART {
    UINT32 PartOffset;
    UINT32 PartSize;
    UINT32 Cacheline;
    UINT32 OffsetFreeUncached;
    UINT32 OffsetFreeCached;
} UKE_ADSP_SMEM_PART;

typedef struct _UKE_ADSP_SMP2P_CTX {
    volatile UINT8 *SmemBase;
    UINT32          SmemSize;
    volatile UINT8 *TcsrLockBase;
    UINT32          TcsrLockSize;
    volatile UINT8 *IpccBase;
    UINT32          IpccSize;
    UKE_ADSP_PROTO_OPS Ops;
    UINT32          OutOffset;
    UINT32          InOffset;
    UINT32          Negotiated;
    UINT32          LastSlaveVal;
} UKE_ADSP_SMP2P_CTX;

typedef enum _UKE_ADSP_GLINK_LOCAL_STATE {
    UKE_ADSP_INTENT_UNPOSTED,
    UKE_ADSP_INTENT_POSTED,
    UKE_ADSP_INTENT_RECEIVING,
    UKE_ADSP_INTENT_DONE,
    UKE_ADSP_INTENT_DONE_REUSE
} UKE_ADSP_GLINK_LOCAL_STATE;

typedef enum _UKE_ADSP_GLINK_INTENT_ACK {
    UKE_ADSP_INTENT_ACK_WAITING,
    UKE_ADSP_INTENT_ACK_GRANTED,
    UKE_ADSP_INTENT_ACK_REJECTED
} UKE_ADSP_GLINK_INTENT_ACK;

typedef struct _UKE_ADSP_GLINK_LOCAL_INTENT {
    UINT32 Liid;
    UINT32 Size;
    UINT8 *Buffer;
    UINT32 ReceivedLen;
    UINT32 Overflowed;
    UKE_ADSP_GLINK_LOCAL_STATE State;
} UKE_ADSP_GLINK_LOCAL_INTENT;

typedef struct _UKE_ADSP_GLINK_REMOTE_INTENT {
    UINT32 Riid;
    UINT32 Size;
    UINT32 Valid;
    UINT32 InUse;
} UKE_ADSP_GLINK_REMOTE_INTENT;

typedef void (*UKE_ADSP_GLINK_STATE_FN)(void *Ctx, UINT32 ChIdx, UINT32 IsUp);
typedef void (*UKE_ADSP_GLINK_RX_FN)(void *Ctx, UINT32 ChIdx, const UINT8 *Data, UINT32 Len);

typedef struct _UKE_ADSP_GLINK_CH {
    char   Name[UKE_ADSP_GLINK_NAME_MAX];
    UINT32 Registered;
    UINT32 Initiator;
    UINT32 LocalCid;
    UINT32 RemoteCid;
    UINT32 LocalOpenSent;
    UINT32 LocalOpenAcked;
    UINT32 RemoteOpen;
    UINT32 Up;
    UINT32 LocalIntentCount;
    UINT32 IntentReqPending;
    UINT32 IntentReqSize;
    UINT32 IntentReqHasCredit;
    UKE_ADSP_GLINK_INTENT_ACK IntentReqAck;
    UINT64 IntentReqDeadlineMs;
    UKE_ADSP_GLINK_LOCAL_INTENT  LocalIntents[UKE_ADSP_GLINK_MAX_LOCAL_INT];
    UKE_ADSP_GLINK_REMOTE_INTENT RemoteIntents[UKE_ADSP_GLINK_MAX_REMOTE_INT];
    UKE_ADSP_GLINK_STATE_FN OnState;
    UKE_ADSP_GLINK_RX_FN    OnRx;
    void                   *ClientCtx;
} UKE_ADSP_GLINK_CH;

#define UKE_ADSP_GLINK_CTRL_Q_DEPTH 32U

typedef struct _UKE_ADSP_GLINK_CTRL_ITEM {
    UINT16 Cmd;
    UINT16 P1;
    UINT32 P2;
} UKE_ADSP_GLINK_CTRL_ITEM;

typedef struct _UKE_ADSP_GLINK_CTX {
    volatile UINT8 *SmemBase;
    UINT32          SmemSize;
    volatile UINT8 *TcsrLockBase;
    UINT32          TcsrLockSize;
    volatile UINT8 *IpccBase;
    UINT32          IpccSize;
    UKE_ADSP_PROTO_OPS Ops;

    UINT32 DescOffset;
    UINT32 TxFifoOffset;
    UINT32 TxFifoSize;
    UINT32 RxFifoOffset;
    UINT32 RxFifoSize;

    UINT32 VersionSent;
    UINT32 VersionAgreed;
    UINT32 NegotiatedFeatures;
    UINT32 TxMsgs;
    UINT32 RxMsgs;
    UINT32 InPollRx;
    UINT32 MoreRxPending;
    UINT32 Fatal;
    UINT32 UnknownOpenCount;
    UINT32 UnknownCmdCount;
    UINT32 RxOverflowDrops;
    UINT32 CtrlRetryDrops;
    char   UnknownNames[64];

    UKE_ADSP_GLINK_CTRL_ITEM CtrlQ[UKE_ADSP_GLINK_CTRL_Q_DEPTH];
    UINT32 CtrlQHead;
    UINT32 CtrlQCount;

    UKE_ADSP_GLINK_CH Channels[UKE_ADSP_MAX_CHANNELS];
} UKE_ADSP_GLINK_CTX;

typedef struct _UKE_GPR_PACKET {
    UINT32 Version;
    UINT32 HeaderBytes;
    UINT32 Size;
    UINT32 DstDomain;
    UINT32 SrcDomain;
    UINT32 SrcPort;
    UINT32 DstPort;
    UINT32 Token;
    UINT32 Opcode;
    const UINT8 *Payload;
    UINT32 PayloadBytes;
} UKE_GPR_PACKET;

typedef struct _UKE_ADSP_QRTR_HDR {
    UINT32 Version;
    UINT32 Type;
    UINT32 SrcNode;
    UINT32 SrcPort;
    UINT32 ConfirmRx;
    UINT32 Size;
    UINT32 DstNode;
    UINT32 DstPort;
} UKE_ADSP_QRTR_HDR;

typedef UINT32 (*UKE_ADSP_QRTR_TX_FN)(void *Ctx, const UINT8 *Wire, UINT32 WireLen);
typedef void (*UKE_ADSP_QRTR_DATA_FN)(void *Ctx, const UKE_ADSP_QRTR_HDR *Hdr, const UINT8 *Data, UINT32 Len);

typedef struct _UKE_ADSP_QRTR_CTX {
    UINT32 LocalNode;
    UINT32 RemoteNode;
    UINT32 HelloSent;
    UINT32 HelloReceived;
    UINT32 RxPackets;
    UINT32 TxPackets;
    UINT32 ServlocReqs;
    UINT32 ServlocAnswers;
    UINT32 RemoteSvcCount;
    UKE_ADSP_QRTR_SVC_ENTRY RemoteSvcs[UKE_ADSP_MAX_REMOTE_SVCS];
    UKE_ADSP_QRTR_TX_FN   TxFn;
    UKE_ADSP_QRTR_DATA_FN OnData;
    void                 *UserCtx;
    UINT8                 TxWireBuf[UKE_ADSP_QRTR_HDR_V1_BYTES + UKE_ADSP_MAX_IOCTL_PAYLOAD + 4U];
} UKE_ADSP_QRTR_CTX;

/* =========================================================================
 * Public Pure-C API
 * ========================================================================= */

/* ELF32 MDT parser (supports 64 segments & both relocatable/fixed images) */
UINT32 UkeAdspParseMdt(
    const UINT8 *mdtData,
    UINT32 mdtSize,
    UINT64 regionBase,
    UINT32 regionSize,
    UKE_ADSP_ELF_PLAN *outPlan
);

/* SMEM (APPS=0, ADSP=2) + Global (0xFFFE) helpers */
UINT32 UkeAdspSmemFindPartition(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    UINT16 hostA,
    UINT16 hostB,
    UKE_ADSP_SMEM_PART *outPart
);

UINT32 UkeAdspSmemGetItem(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    UINT16 remoteHost,
    UINT16 itemId,
    UINT32 *outOffset,
    UINT32 *outSize
);

UINT32 UkeAdspSmemAllocUncached(
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    const UKE_ADSP_PROTO_OPS *ops,
    UINT16 remoteHost,
    UINT16 itemId,
    UINT32 reqSize,
    UINT32 *outOffset,
    UINT32 *outSize,
    UINT32 *outExisted
);

UINT32 UkeAdspReadCrashReason(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    char *outBuf,
    UINT32 outBufCap
);

UINT32 UkeAdspIsNonFatalUserPdCrash(UINT32 slaveVal, const char *crashReason);

/* SMP2P (out=429 "master-kernel", in=443 "slave-kernel") */
UINT32 UkeAdspSmp2pInit(
    UKE_ADSP_SMP2P_CTX *ctx,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_ADSP_PROTO_OPS *ops
);

UINT32 UkeAdspSmp2pPollIn(
    UKE_ADSP_SMP2P_CTX *ctx,
    UINT32 *outFound,
    UINT32 *outSlaveVal
);

UINT32 UkeAdspSmp2pSetStop(UKE_ADSP_SMP2P_CTX *ctx, UINT32 assertStop);

/* Multi-channel GLINK SMEM Native Transport */
UINT32 UkeAdspGlinkInit(
    UKE_ADSP_GLINK_CTX *glink,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_ADSP_PROTO_OPS *ops
);

UINT32 UkeAdspGlinkRegisterChannel(
    UKE_ADSP_GLINK_CTX *glink,
    UINT32 chIdx,
    const char *name,
    UINT32 initiator,
    UINT32 intentSize,
    UINT32 intentCount,
    UINT8 *intentStorage,
    UKE_ADSP_GLINK_STATE_FN onState,
    UKE_ADSP_GLINK_RX_FN onRx,
    void *clientCtx
);

UINT32 UkeAdspGlinkPollRx(UKE_ADSP_GLINK_CTX *glink);
UINT32 UkeAdspGlinkObserveFatal(UKE_ADSP_GLINK_CTX *glink, UINT32 slaveVal);

UINT32 UkeAdspGlinkTrySend(
    UKE_ADSP_GLINK_CTX *glink,
    UINT32 chIdx,
    const UINT8 *payload,
    UINT32 payloadLen
);

UINT32 UkeAdspGlinkGetUpMask(const UKE_ADSP_GLINK_CTX *glink);

/* GPR Codec */
UINT32 UkeGprEncode(
    UINT8 *outBuf,
    UINT32 outCap,
    const UKE_GPR_PACKET *pkt,
    const void *payload,
    UINT32 payloadBytes
);

UINT32 UkeGprDecode(
    const UINT8 *inBuf,
    UINT32 inLen,
    UKE_GPR_PACKET *outPkt
);

/* QRTR v1 Router + QCOM Service Locator (SERVREG_LOC 64:0x101) */
void UkeAdspQrtrInit(
    UKE_ADSP_QRTR_CTX *qrtr,
    UKE_ADSP_QRTR_TX_FN txFn,
    UKE_ADSP_QRTR_DATA_FN onData,
    void *userCtx
);

UINT32 UkeAdspQrtrStart(UKE_ADSP_QRTR_CTX *qrtr);
UINT32 UkeAdspQrtrAnnounceTftp(UKE_ADSP_QRTR_CTX *qrtr, UINT32 dstNode);

UINT32 UkeAdspQrtrReceive(
    UKE_ADSP_QRTR_CTX *qrtr,
    const UINT8 *wire,
    UINT32 wireLen
);

UINT32 UkeAdspQrtrSendData(
    UKE_ADSP_QRTR_CTX *qrtr,
    UINT32 srcPort,
    UINT32 dstNode,
    UINT32 dstPort,
    const UINT8 *data,
    UINT32 dataLen
);

UINT32 UkeAdspQrtrLookup(
    const UKE_ADSP_QRTR_CTX *qrtr,
    UINT32 service,
    UINT32 instance,
    UKE_ADSP_QRTR_SVC_ENTRY *outEntry
);

UINT32 UkeAdspServlocAnswer(
    const UINT8 *reqBuf,
    UINT32 reqLen,
    UINT8 *outRsp,
    UINT32 outCap
);

#ifdef __cplusplus
}
#endif
