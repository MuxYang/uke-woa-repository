// SPDX-License-Identifier: MIT
#pragma once

#include "uke_wpss_pil.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Gate F2b GLINK SMEM Native Transport, QRTR v1 Framing/Control, and
 * QMI WLFW (Service 0x45, Ver 1, Inst 3 / 0x0301) Protocol Stack.
 * Pure-C compilable in both x64 host-test (/std:c11 /W4 /WX) and ARM64 KMDF.
 *
 * Backed by Xiaomi Pad 7 (SM7675 / xiaomi-uke, WCN6750) Spec 02 & Spec 03
 * plus binary verification of wlan_firmware_service.ko, icnss2.ko, and
 * qca_cld3_qca6750.ko.
 */

/* =========================================================================
 * Layer 1: GLINK SMEM Native Transport Constants (Spec 02 Sec 3)
 * ========================================================================= */

#define UKE_GLINK_TX_FIFO_DEFAULT_SIZE  16384U      /* SMEM item 0x1DF */
#define UKE_GLINK_FIFO_FULL_RESERVE     16U
#define UKE_GLINK_MAX_TX_CHUNK          0x2000U     /* 8 KiB max per CMD_TX_DATA */

#define UKE_GLINK_VERSION_1             1U
#define UKE_GLINK_FEATURE_INTENT_REUSE  (1U << 0)
#define UKE_GLINK_FEATURE_MIGRATION     (1U << 3)
#define UKE_GLINK_LOCAL_FEATURES        (UKE_GLINK_FEATURE_INTENT_REUSE | UKE_GLINK_FEATURE_MIGRATION) /* 0x9 */

/* GLINK opcodes (0..15, Spec 02 Sec 3.2) */
#define UKE_GLINK_CMD_VERSION           0U
#define UKE_GLINK_CMD_VERSION_ACK       1U
#define UKE_GLINK_CMD_OPEN              2U
#define UKE_GLINK_CMD_CLOSE             3U
#define UKE_GLINK_CMD_OPEN_ACK          4U
#define UKE_GLINK_CMD_RX_INTENT         5U
#define UKE_GLINK_CMD_RX_DONE           6U
#define UKE_GLINK_CMD_RX_INTENT_REQ     7U
#define UKE_GLINK_CMD_RX_INTENT_REQ_ACK 8U
#define UKE_GLINK_CMD_TX_DATA           9U
#define UKE_GLINK_CMD_TX_DATA_ZERO_COPY 10U
#define UKE_GLINK_CMD_CLOSE_ACK         11U
#define UKE_GLINK_CMD_TX_DATA_CONT      12U
#define UKE_GLINK_CMD_READ_NOTIF        13U
#define UKE_GLINK_CMD_RX_DONE_W_REUSE   14U
#define UKE_GLINK_CMD_SIGNALS           15U

/* Pad 7 DTS "IPCRTR" intent pool: 5x0x800 + 3x0x2000 + 2x0x4400 = 69,632 B */
#define UKE_GLINK_LOCAL_IPCRTR_CID      1U
#define UKE_GLINK_LOCAL_INTENT_COUNT    10U
#define UKE_GLINK_RX_POOL_BYTES         69632U
#define UKE_GLINK_MAX_REMOTE_INTENTS    32U
#define UKE_GLINK_MAX_RX_SINGLE_MSG     17408U      /* 0x4400 */

/* =========================================================================
 * Layer 2: QRTR v1 Framing & Control Constants (Spec 02 Sec 4)
 * ========================================================================= */

#define UKE_QRTR_PROTO_VER_1            1U
#define UKE_QRTR_PROTO_VER_3            3U
#define UKE_QRTR_HDR_V1_SIZE            32U
#define UKE_QRTR_CTRL_PKT_SIZE          20U
#define UKE_QRTR_CTRL_WIRE_SIZE         (UKE_QRTR_HDR_V1_SIZE + UKE_QRTR_CTRL_PKT_SIZE) /* 52 B */

#define UKE_QRTR_LOCAL_NODE_ID          1U
#define UKE_QRTR_LOCAL_PORT_WLFW        0x4001U
#define UKE_QRTR_PORT_CTRL              0xFFFFFFFEU
#define UKE_QRTR_NODE_BCAST             0xFFFFFFFFU

#define UKE_QRTR_TYPE_DATA              1U
#define UKE_QRTR_TYPE_HELLO             2U
#define UKE_QRTR_TYPE_BYE               3U
#define UKE_QRTR_TYPE_NEW_SERVER        4U
#define UKE_QRTR_TYPE_DEL_SERVER        5U
#define UKE_QRTR_TYPE_DEL_CLIENT        6U
#define UKE_QRTR_TYPE_RESUME_TX         7U
#define UKE_QRTR_TYPE_EXIT              8U
#define UKE_QRTR_TYPE_PING              9U
#define UKE_QRTR_TYPE_NEW_LOOKUP        10U
#define UKE_QRTR_TYPE_DEL_LOOKUP        11U

#define UKE_QRTR_MAX_TX_WIRE_BYTES      8192U

/* =========================================================================
 * Layer 3: QMI WLFW Constants (Spec 02 Sec 5)
 * ========================================================================= */

#define UKE_QMI_HDR_SIZE                7U
#define UKE_QMI_TLV_HDR_SIZE            3U
#define UKE_QMI_TYPE_REQUEST            0U
#define UKE_QMI_TYPE_RESPONSE           2U
#define UKE_QMI_TYPE_INDICATION         4U

/* WCN6750 WLFW service identity (Spec 02 Sec 5.2: instance=3, version=1 -> 0x0301!) */
#define UKE_QMI_SVC_WLFW                0x0045U     /* 69 */
#define UKE_QMI_WLFW_VERSION            1U
#define UKE_QMI_WLFW_INSTANCE_WCN6750   3U
#define UKE_QMI_WLFW_QRTR_INSTANCE      ((UKE_QMI_WLFW_INSTANCE_WCN6750 << 8U) | UKE_QMI_WLFW_VERSION) /* 0x0301 */

#define UKE_QMI_SVC_DMS                 0x0002U
#define UKE_QMI_DMS_QRTR_INSTANCE       0x0001U

/* QMI WLFW Message IDs (Spec 02 Sec 5.3) */
#define UKE_QMI_WLFW_IND_REGISTER       0x0020U
#define UKE_QMI_WLFW_FW_READY_IND       0x0021U
#define UKE_QMI_WLFW_WLAN_MODE          0x0022U
#define UKE_QMI_WLFW_WLAN_CFG           0x0023U
#define UKE_QMI_WLFW_CAP                0x0024U
#define UKE_QMI_WLFW_BDF_DOWNLOAD       0x0025U
#define UKE_QMI_WLFW_PIN_CONNECT_IND    0x002CU
#define UKE_QMI_WLFW_MAC_ADDR           0x0033U
#define UKE_QMI_WLFW_HOST_CAP           0x0034U
#define UKE_QMI_WLFW_FW_INIT_DONE_IND   0x0038U
#define UKE_QMI_WLFW_CAL_DONE_IND       0x003EU
#define UKE_QMI_WLFW_DEVICE_INFO        0x004CU

/* WLFW specific field constants */
#define UKE_QMI_WLFW_CLIENT_ID_LENK     0x4B4E454CU /* "LENK" */
#define UKE_QMI_HOST_BUILD_PRIMARY      2U
#define UKE_QMI_DEFAULT_IOVA_START      0x00000000B0000000ULL
#define UKE_QMI_DEFAULT_IOVA_SIZE       0x0000000010010000ULL
#define UKE_QMI_DEFAULT_MSA_START       0x00000000A6400000ULL
#define UKE_QMI_DEFAULT_MSA_SIZE        0x0000000000C00000ULL
#define UKE_QMI_MIN_BAR_SIZE            0x00200000U /* 2 MiB (icnss2.ko:0xe188) */

#define UKE_QMI_BDF_MAX_CHUNK           0x1800U     /* 6144 bytes (icnss2.ko:0xfd58) */
#define UKE_QMI_BDF_TYPE_BIN            0U
#define UKE_QMI_BDF_TYPE_ELF            1U          /* bd_o82.elf */
#define UKE_QMI_BDF_TYPE_REGDB          4U          /* regdb_xiaomi.bin */

#define UKE_QMI_WLAN_MODE_MISSION       0U
#define UKE_QMI_WLAN_MODE_FTM           1U
#define UKE_QMI_WLAN_MODE_OFF           4U
#define UKE_QMI_WLAN_MODE_CALIBRATION   7U

#define UKE_QMI_WLAN_CFG_MAX_CE_TGT     12U
#define UKE_QMI_WLAN_CFG_MAX_CE_SVC     24U
#define UKE_QMI_WLAN_CFG_MAX_SHADOW_V2  36U
#define UKE_QMI_QCA6750_CE_TGT_COUNT    9U
#define UKE_QMI_QCA6750_CE_SVC_COUNT    17U
#define UKE_QMI_QCA6750_SHADOW_V2_COUNT 29U

#define UKE_QMI_DEFAULT_TIMEOUT_MS      5000U
#define UKE_QMI_FW_READY_GRACE_MS       500U
#define UKE_QMI_COLD_CAL_TIMEOUT_MS     20000U
#define UKE_QMI_WARM_READY_TIMEOUT_MS   500U
#define UKE_QMI_CAL_READY_GRACE_MS      1500U
#define UKE_QMI_POLL_STEP_US            500U
#define UKE_QMI_CAL_POLL_STEP_US        5000U
#define UKE_QMI_POLL_BACKOFF_AFTER_US   50000ULL

#define UKE_QMI_BOOT_PHASE_START            1U
#define UKE_QMI_BOOT_PHASE_HOST_CAP_CALDONE 2U
#define UKE_QMI_BOOT_PHASE_WAIT_WARM_READY  3U
#define UKE_QMI_BOOT_PHASE_WARM_READY_OK    4U
#define UKE_QMI_BOOT_PHASE_FALLBACK_COLD    5U
#define UKE_QMI_BOOT_PHASE_COLD_CAL_DONE    6U
#define UKE_QMI_BOOT_PHASE_MISSION_OK       7U

/* Status codes returned by UkeGlink* / UkeQrtr* / UkeQmi* APIs (0 = success) */
#define UKE_QMI_OK                      0U
#define UKE_QMI_ERR_INVALID_PARAM       1U
#define UKE_QMI_ERR_SMEM_INIT           2U
#define UKE_QMI_ERR_IPCC_NOT_MAPPED     3U
#define UKE_QMI_ERR_GLINK_TIMEOUT       4U
#define UKE_QMI_ERR_GLINK_NOT_OPEN      5U
#define UKE_QMI_ERR_GLINK_NO_INTENT     6U
#define UKE_QMI_ERR_GLINK_TX_FULL       7U
#define UKE_QMI_ERR_QRTR_DECODE         8U
#define UKE_QMI_ERR_QRTR_ENCODE         9U
#define UKE_QMI_ERR_SERVER_TIMEOUT      10U
#define UKE_QMI_ERR_REMOTE_BYE          11U
#define UKE_QMI_ERR_TLV_OVERFLOW        12U
#define UKE_QMI_ERR_RESP_TIMEOUT        13U
#define UKE_QMI_ERR_QMI_RESULT_FAIL     14U
#define UKE_QMI_ERR_BAD_BAR_SIZE        15U
#define UKE_QMI_ERR_FW_READY_TIMEOUT    16U
#define UKE_QMI_ERR_HOOK_FAILED         17U
#define UKE_QMI_ERR_COLD_CAL_TIMEOUT    18U
#define UKE_QMI_ERR_CANCELLED           19U
#define UKE_QMI_ERR_GLINK_PROTOCOL      20U

/* =========================================================================
 * GLINK Data Structures
 * ========================================================================= */

typedef struct _UKE_GLINK_LOCAL_INTENT {
    UINT32 Liid;        /* 1..10 */
    UINT32 Size;        /* 0x800, 0x2000, or 0x4400 */
    UINT32 PoolOffset;  /* byte offset inside UKE_GLINK_CTX.RxPool */
    UINT32 Remaining;
    UINT32 ReceivedLen; /* accumulated multi-chunk reassembly length */
} UKE_GLINK_LOCAL_INTENT;

typedef struct _UKE_GLINK_REMOTE_INTENT {
    UINT32 Riid;
    UINT32 Size;
    UINT32 Valid;
    UINT32 InUse;
} UKE_GLINK_REMOTE_INTENT;

typedef void (*UKE_GLINK_RX_CALLBACK_FN)(
    void *CallbackCtx,
    const UINT8 *Payload,
    UINT32 PayloadLen
);

typedef struct _UKE_GLINK_OPS {
    UINT32 (*Cancelled)(void *UserCtx);
    UINT32 PreparedDesc;
    void   (*DelayUs)(void *UserCtx, UINT32 Microseconds);
    UINT64 (*GetTimeUs)(void *UserCtx);
    void   (*IpccKick)(void *UserCtx, UINT16 ClientId, UINT16 SignalId);
    void   *UserCtx;
    void   *ArbSession;
} UKE_GLINK_OPS;

typedef struct _UKE_GLINK_CTX {
    volatile UINT8         *SmemBase;
    UINT32                  SmemSize;
    volatile UINT8         *TcsrLockBase;
    UINT32                  TcsrLockSize;
    volatile UINT8         *IpccBase;
    UINT32                  IpccSize;

    UKE_GLINK_OPS           Ops;
    UKE_GLINK_RX_CALLBACK_FN OnRxPacket;
    void                   *OnRxCtx;

    /* SMEM offsets */
    UINT32                  DescOffset;     /* 0x1DE */
    UINT32                  TxFifoOffset;   /* 0x1DF */
    UINT32                  TxFifoSize;
    UINT32                  RxFifoOffset;   /* 0x1E0 (lazy!) */
    UINT32                  RxFifoSize;

    /* Link & "IPCRTR" channel state */
    UINT32                  VersionSent;
    UINT32                  RxVersionSeen;
    UINT32                  VersionAcked;
    UINT32                  NegotiatedFeatures;
    UINT32                  RemoteIpcrtrCid;
    UINT32                  RemoteIpcrtrOpen;
    UINT32                  LocalIpcrtrOpenSent;
    UINT32                  LocalIpcrtrAcked;
    UINT32                  IntentsPosted;
    UINT32                  IntentReqAcked;
    UINT32                  IntentReqGranted;
    UINT32                  TxPackets;
    UINT32                  RxPackets;

    UKE_GLINK_LOCAL_INTENT  LocalIntents[UKE_GLINK_LOCAL_INTENT_COUNT];
    UKE_GLINK_REMOTE_INTENT RemoteIntents[UKE_GLINK_MAX_REMOTE_INTENTS];

    /* Dedicated RX intent buffer pool (69,632 B) -- never placed on kernel stack */
    UINT8                   RxPool[UKE_GLINK_RX_POOL_BYTES];
} UKE_GLINK_CTX;

/* =========================================================================
 * QRTR Data Structures
 * ========================================================================= */

typedef struct _UKE_QRTR_HDR {
    UINT32 Version;
    UINT32 Type;
    UINT32 SrcNodeId;
    UINT32 SrcPortId;
    UINT32 ConfirmRx;
    UINT32 Size;
    UINT32 DstNodeId;
    UINT32 DstPortId;
} UKE_QRTR_HDR;

typedef void (*UKE_QRTR_DATA_CALLBACK_FN)(
    void *CallbackCtx,
    const UKE_QRTR_HDR *Hdr,
    const UINT8 *Payload,
    UINT32 PayloadLen
);

typedef struct _UKE_QRTR_CTX {
    UKE_GLINK_CTX             *Glink;
    UKE_QRTR_DATA_CALLBACK_FN  OnData;
    void                      *OnDataCtx;

    UINT32                     LocalNodeId;     /* 1 */
    UINT32                     LocalPortId;     /* 0x4001 */
    UINT32                     HelloSent;
    UINT32                     HelloReceived;
    UINT32                     RemoteNodeId;    /* learned dynamically from WPSS */
    UINT32                     RemoteByeSeen;
    UINT32                     ResumeTxSentCount;
    UINT32                     PendingResumeCount;
    UINT32                     PendingResumeRemoteNode[4];
    UINT32                     PendingResumeClientNode[4];
    UINT32                     PendingResumeClientPort[4];

    /* Discovered QMI WLFW (0x45 / 0x0301) & optional DMS (0x02 / 0x0001) */
    UINT32                     WlfwFound;
    UINT32                     WlfwNode;
    UINT32                     WlfwPort;
    UINT32                     DmsFound;
    UINT32                     DmsNode;
    UINT32                     DmsPort;

    /* TX staging buffer for 32B header + QMI payload + 4B pad */
    UINT8                      TxWireBuf[UKE_QRTR_MAX_TX_WIRE_BYTES];
} UKE_QRTR_CTX;

/* =========================================================================
 * QMI WLFW TLV & Protocol Data Structures
 * ========================================================================= */

typedef struct _UKE_QMI_TLV_WRITER {
    UINT8 *Buf;
    UINT32 Cap;
    UINT32 Pos;
    UINT32 Overflow;
} UKE_QMI_TLV_WRITER;

typedef struct _UKE_QMI_TLV_ITER {
    const UINT8 *Buf;
    UINT32       Len;
    UINT32       Pos;
} UKE_QMI_TLV_ITER;

typedef struct _UKE_QMI_TLV_VIEW {
    UINT8        Tag;
    UINT16       Len;
    const UINT8 *Value;
} UKE_QMI_TLV_VIEW;

typedef struct _UKE_QMI_RESP_STATUS {
    UINT32 Found;
    UINT16 Result;  /* 0 = QMI_RESULT_SUCCESS_V01 */
    UINT16 Error;   /* 0 = QMI_ERR_NONE_V01 */
} UKE_QMI_RESP_STATUS;

typedef struct _UKE_QMI_CAP_INFO {
    UINT32 ChipId;
    UINT32 ChipFamily;
    UINT32 BoardId;
    UINT32 SocId;
    UINT32 FwVersion;
    UINT32 CprVoltageMv;    /* TLV 0x16 (icnss2.ko:0xeeb8..0xeed0) */
    UINT32 BdfSupport;
    UINT16 RegdbSupport;
    UINT8  NumMacs;
    UINT8  Reserved0;
    UINT64 FwCaps;
    char   FwBuildTimestamp[36];
    char   FwBuildId[132];
} UKE_QMI_CAP_INFO;

typedef struct _UKE_QMI_DEVICE_INFO {
    UINT64 BarAddr;             /* TLV 0x10: WCN6750 non-secured BAR PA */
    UINT32 BarSize;             /* TLV 0x11: >= 0x200000 (2 MiB) */
    UINT32 MhiStateInfoSize;    /* TLV 0x13 */
    UINT64 MhiStateInfoAddr;    /* TLV 0x12 */
} UKE_QMI_DEVICE_INFO;

typedef struct _UKE_QMI_CE_TGT_PIPE_CFG {
    UINT32 PipeNum;
    INT32  PipeDir;
    UINT32 Nentries;
    UINT32 NbytesMax;
    UINT32 Flags;
} UKE_QMI_CE_TGT_PIPE_CFG;

typedef struct _UKE_QMI_CE_SVC_PIPE_CFG {
    UINT32 ServiceId;
    INT32  PipeDir;
    UINT32 PipeNum;
} UKE_QMI_CE_SVC_PIPE_CFG;

typedef struct _UKE_QMI_WLAN_CFG_PARAMS {
    char                    HostVersion[17];
    UINT32                  TgtCfgCount;
    UKE_QMI_CE_TGT_PIPE_CFG TgtCfg[UKE_QMI_WLAN_CFG_MAX_CE_TGT];
    UINT32                  SvcCfgCount;
    UKE_QMI_CE_SVC_PIPE_CFG SvcCfg[UKE_QMI_WLAN_CFG_MAX_CE_SVC];
    UINT32                  ShadowRegV2Count;
    UINT32                  ShadowRegV2[UKE_QMI_WLAN_CFG_MAX_SHADOW_V2];
} UKE_QMI_WLAN_CFG_PARAMS;

typedef struct _UKE_QMI_MISSION_PARAMS {
    UINT64       HostIovaStart;     /* default 0xB0000000 */
    UINT64       HostIovaSize;      /* default 0x10010000 */
    UINT64       MsaStart;          /* default 0xA6400000 */
    UINT64       MsaSize;           /* default 0x00C00000 */
    const UINT8 *RegdbData;         /* regdb_xiaomi.bin (bdf_type=4) */
    UINT32       RegdbSize;
    const UINT8 *BdfData;           /* bd_o82.elf       (bdf_type=1) */
    UINT32       BdfSize;
    const UKE_QMI_WLAN_CFG_PARAMS *WlanCfgOverride; /* NULL -> QCA6750 defaults */
    UINT8        HwDebug;
    UINT8        SkipColdBootCal;
    UINT8        CalDone;
    UINT8        Reserved[1];
} UKE_QMI_MISSION_PARAMS;

/*
 * Integration hooks so @f2b-smmu-ce-driver can cleanly wire Power CPR / smpb3 unvote,
 * BAR mapping, SMMU setup, and CE SRNG ring init around the exact QMI state machine steps.
 * Return 0 on success; non-zero aborts bringup with UKE_QMI_ERR_HOOK_FAILED.
 */
typedef struct _UKE_QMI_MISSION_HOOKS {
    UINT32 (*OnCapReceived)(void *HookCtx, const UKE_QMI_CAP_INFO *CapInfo);
    UINT32 (*OnDeviceInfo)(void *HookCtx, const UKE_QMI_DEVICE_INFO *DevInfo);
    UINT32 (*OnFwReady)(void *HookCtx, const UKE_QMI_CAP_INFO *CapInfo, const UKE_QMI_DEVICE_INFO *DevInfo);
    UINT32 (*OnPreMissionMode)(void *HookCtx, const UKE_QMI_DEVICE_INFO *DevInfo);
    void   (*OnBootPhase)(void *HookCtx, UINT32 Phase);
    void   *HookCtx;
} UKE_QMI_MISSION_HOOKS;

typedef struct _UKE_QMI_DIAG {
    UINT32 LastError;
    UINT32 LastStep;
    UINT16 LastMsgId;
    UINT16 LastTxnId;
    UINT16 LastQmiResult;
    UINT16 LastQmiError;
    UINT64 IndRegFwStatus;
    UINT32 RegdbChunksSent;
    UINT32 BdfChunksSent;
    UINT32 FwInitDoneReceived;
    UINT32 FwReadyReceived;
    UINT32 PinConnectIndReceived;
    UINT32 HangEventOffset;
    UINT16 HangEventLength;
    UINT16 CalDoneReceived;
    UINT32 MissionModeActive;
    UINT32 ColdCalFallbackUsed;
} UKE_QMI_DIAG;

typedef struct _UKE_QMI_CTX {
    UKE_GLINK_CTX       Glink;
    UKE_QRTR_CTX        Qrtr;
    UINT32              TimeoutMs;
    UINT16              NextTxnId;
    UINT32              RejectedEndpoints;
    UINT32              LastRejectedNode;
    UINT32              LastRejectedPort;
    UINT32              LastRejectedDst;
    UINT16              PendingTxnId;
    UINT16              PendingMsgId;
    UINT16              RespReceived;
    UINT32              RespLen;

    UKE_QMI_CAP_INFO    CapInfo;
    UKE_QMI_DEVICE_INFO DeviceInfo;
    UKE_QMI_DIAG        Diag;

    /* Staging buffers inside context (NEVER on kernel stack!) */
    UINT8               QmiTxBuf[6400];
    UINT8               QmiRespBuf[2048];
} UKE_QMI_CTX;

/* =========================================================================
 * GLINK Public API
 * ========================================================================= */

UINT32 UkeGlinkInit(
    UKE_GLINK_CTX *glink,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_GLINK_OPS *ops,
    UKE_GLINK_RX_CALLBACK_FN onRxPacket,
    void *onRxCtx
);

UINT32 UkeGlinkTxAvail(const UKE_GLINK_CTX *glink);
UINT32 UkeGlinkRxAvail(UKE_GLINK_CTX *glink);
UINT32 UkeGlinkPollRx(UKE_GLINK_CTX *glink);
UINT32 UkeGlinkOpenIpcrtr(UKE_GLINK_CTX *glink, UINT32 timeoutMs);
UINT32 UkeGlinkSendIpcrtr(
    UKE_GLINK_CTX *glink,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT32 timeoutMs
);

/* =========================================================================
 * QRTR Public API
 * ========================================================================= */

void UkeQrtrInit(
    UKE_QRTR_CTX *qrtr,
    UKE_GLINK_CTX *glink,
    UKE_QRTR_DATA_CALLBACK_FN onData,
    void *onDataCtx
);

UINT32 UkeQrtrEncodeV1(
    const UKE_QRTR_HDR *hdr,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT8 *outWire,
    UINT32 outWireCap,
    UINT32 *outWireLen
);

UINT32 UkeQrtrDecode(
    const UINT8 *wire,
    UINT32 wireLen,
    UKE_QRTR_HDR *outHdr,
    const UINT8 **outPayload,
    UINT32 *outPayloadLen
);

UINT32 UkeQrtrSendHello(UKE_QRTR_CTX *qrtr, UINT32 timeoutMs);
UINT32 UkeQrtrPoll(UKE_QRTR_CTX *qrtr);
UINT32 UkeQrtrSendData(
    UKE_QRTR_CTX *qrtr,
    UINT32 dstNodeId,
    UINT32 dstPortId,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT32 timeoutMs
);
UINT32 UkeQrtrWaitForWlfw(UKE_QRTR_CTX *qrtr, UINT32 timeoutMs);

/* =========================================================================
 * QMI TLV Codec Helpers (pure-C, directly host-testable)
 * ========================================================================= */

void UkeQmiTlvWriterInit(UKE_QMI_TLV_WRITER *w, UINT8 *buf, UINT32 cap);
void UkeQmiTlvPutRaw(UKE_QMI_TLV_WRITER *w, UINT8 tag, const UINT8 *val, UINT16 len);
void UkeQmiTlvPutU8(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT8 val);
void UkeQmiTlvPutU16(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT16 val);
void UkeQmiTlvPutU32(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT32 val);
void UkeQmiTlvPutU64(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT64 val);
void UkeQmiTlvPutString(UKE_QMI_TLV_WRITER *w, UINT8 tag, const char *str, UINT32 maxLen);

void UkeQmiTlvIterInit(UKE_QMI_TLV_ITER *it, const UINT8 *buf, UINT32 len);
int  UkeQmiTlvIterNext(UKE_QMI_TLV_ITER *it, UKE_QMI_TLV_VIEW *outView);
void UkeQmiDecodeRespResult(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_RESP_STATUS *outStatus);

/* Default verified Pad 7 QCA6750 WLFW_WLAN_CFG table builder */
void UkeQmiGetDefaultWlanCfgQca6750(UKE_QMI_WLAN_CFG_PARAMS *outCfg);

/* Pure-C WLFW TLV payload builders/parsers (for unit tests & transport TX) */
UINT32 UkeQmiEncodeIndRegisterReq(UINT8 *outTlv, UINT32 outCap, UINT32 *outLen);
UINT32 UkeQmiEncodeHostCapReqEx(
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 calDone,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
);
UINT32 UkeQmiEncodeHostCapReq(
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
);
UINT32 UkeQmiEncodeBdfDownloadChunk(
    UINT32 boardId,
    UINT32 totalSize,
    UINT32 segId,
    const UINT8 *chunkData,
    UINT16 chunkLen,
    UINT8 isEnd,
    UINT8 bdfType,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
);
UINT32 UkeQmiEncodeWlanCfgReq(
    const UKE_QMI_WLAN_CFG_PARAMS *cfg,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
);
UINT32 UkeQmiEncodeWlanModeReq(
    UINT32 mode,
    UINT8 hwDebug,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
);
void UkeQmiDecodeCapResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_CAP_INFO *outCap);
void UkeQmiDecodeDeviceInfoResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_DEVICE_INFO *outDev);

/* =========================================================================
 * QMI WLFW Session & Step-by-Step + Orchestrated APIs
 * ========================================================================= */

UINT32 UkeQmiInit(
    UKE_QMI_CTX *qmi,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_GLINK_OPS *ops
);

UINT32 UkeQmiOpenAndDiscover(UKE_QMI_CTX *qmi, UINT32 timeoutMs);
UINT32 UkeQmiSendIndRegister(UKE_QMI_CTX *qmi);
UINT32 UkeQmiSendHostCapEx(
    UKE_QMI_CTX *qmi,
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 calDone
);
UINT32 UkeQmiSendHostCap(
    UKE_QMI_CTX *qmi,
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize
);
UINT32 UkeQmiSendCap(UKE_QMI_CTX *qmi, UKE_QMI_CAP_INFO *outCap);
UINT32 UkeQmiSendDeviceInfo(UKE_QMI_CTX *qmi, UKE_QMI_DEVICE_INFO *outDev);
UINT32 UkeQmiSendBdfDownload(
    UKE_QMI_CTX *qmi,
    UINT8 bdfType,
    UINT32 boardId,
    const UINT8 *data,
    UINT32 dataSize,
    UINT32 *outChunksSent
);
UINT32 UkeQmiWaitFwReady(UKE_QMI_CTX *qmi, UINT32 timeoutMs);
UINT32 UkeQmiRunColdBootCal(UKE_QMI_CTX *qmi, UINT32 timeoutMs);
UINT32 UkeQmiSendWlanCfg(UKE_QMI_CTX *qmi, const UKE_QMI_WLAN_CFG_PARAMS *cfgOrNull);
UINT32 UkeQmiSendWlanMode(UKE_QMI_CTX *qmi, UINT32 mode, UINT8 hwDebug);

/*
 * Full WCN6750 QMI WLFW Mission bringup orchestrator with hooks:
 *   Open GLINK/QRTR -> IND_REGISTER -> HOST_CAP -> CAP (+OnCapReceived) ->
 *   DEVICE_INFO (+OnDeviceInfo) -> BDF_DOWNLOAD (regdb then bd_o82) ->
 *   Wait FW_INIT_DONE/FW_READY (+OnFwReady) -> WLAN_CFG -> (+OnPreMissionMode) ->
 *   WLAN_MODE(MISSION=0).
 */
UINT32 UkeQmiRunMissionBringup(
    UKE_QMI_CTX *qmi,
    const UKE_QMI_MISSION_PARAMS *params,
    const UKE_QMI_MISSION_HOOKS *hooks
);

/* Graceful WLFW_WLAN_MODE(OFF=4) */
UINT32 UkeQmiShutdownMission(UKE_QMI_CTX *qmi);

#ifdef __cplusplus
}
#endif
