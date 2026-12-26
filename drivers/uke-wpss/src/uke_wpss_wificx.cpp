// SPDX-License-Identifier: MIT
/*
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) QCA6750 Native Windows 11 Wi-Fi Driver
 * WiFiCx 1.2 + NetAdapterCx 2.5 Adapter & WDI Control/Data-Path Implementation
 *
 * Bridges Windows 11 WLAN AutoConfig / WiFiCx / NetAdapterCx directly to the
 * verified uke_wpss PIL + SMMU + QMI + CE + DP (TCL/REO/WBM/HTT) + WMI stack.
 */

#pragma warning(push)
#pragma warning(disable: 4201 4214 4324 4100 4127 4200 4505 4996)
#include <ntifs.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <wificx.h>
#include <net/virtualaddress.h>
#include <net/wifi/exemptionaction.h>
#include <TlvGeneratorParser.hpp>
#pragma warning(pop)

#include "uke_wpss_poll.h"
#include "uke_wpss_lifecycle.h"
#include "uke_wpss_internal.h"
#include "uke_wpss_wifi_util.h"

#define UKE_WIFI_POOL_TAG               'iWkU'
#define UKE_WIFI_TLV_TAG                'tWkU'
#define UKE_WIFI_MAX_CMD_BUF            65536U
#define UKE_WIFI_TX_MAX_FRAME_BYTES     2048U
#define UKE_WIFI_DEF_LINK_SPEED_KBPS    150000U
#define UKE_WIFI_DEF_LINK_SPEED_BPS     150000000ULL
#define UKE_WIFI_INTERNAL_AP_DEAUTH     0xFFFFU
#define UKE_WIFI_INTERNAL_BOOT          0xFFFEU
#define UKE_WIFI_INTERNAL_HIBERNATE    0xFFFCU
#define UKE_WIFI_INTERNAL_CSA_SWITCH    0xFFFDU
#define UKE_WIFI_BSS_MAX_ENTRIES_PER_IND   8U
#define UKE_WIFI_BSS_BODY_BUDGET_PER_IND   6144U
#define UKE_WIFI_SAE_MAX_ROUNDS            8U
#define UKE_WIFI_SAE_OS_WAIT_MS            5000U

/* =========================================================================
 * C++ Kernel Pool Allocators Required by WificxTLVGenParse.lib
 * ========================================================================= */

void * __cdecl operator new(size_t Size)
{
    SIZE_T allocSize = (Size == 0U) ? 1U : Size;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, allocSize, UKE_WIFI_TLV_TAG);
}

void * __cdecl operator new[](size_t Size)
{
    SIZE_T allocSize = (Size == 0U) ? 1U : Size;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, allocSize, UKE_WIFI_TLV_TAG);
}

void * __cdecl operator new(size_t Size, ULONG_PTR AllocationContext) throw()
{
    UNREFERENCED_PARAMETER(AllocationContext);
    SIZE_T allocSize = (Size == 0U) ? 1U : Size;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, allocSize, UKE_WIFI_TLV_TAG);
}

void * __cdecl operator new[](size_t Size, ULONG_PTR AllocationContext) throw()
{
    UNREFERENCED_PARAMETER(AllocationContext);
    SIZE_T allocSize = (Size == 0U) ? 1U : Size;
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, allocSize, UKE_WIFI_TLV_TAG);
}

void __cdecl operator delete(void *Ptr) throw()
{
    if (Ptr != NULL) {
        ExFreePoolWithTag(Ptr, UKE_WIFI_TLV_TAG);
    }
}

void __cdecl operator delete(void *Ptr, size_t Size) throw()
{
    UNREFERENCED_PARAMETER(Size);
    if (Ptr != NULL) {
        ExFreePoolWithTag(Ptr, UKE_WIFI_TLV_TAG);
    }
}

void __cdecl operator delete[](void *Ptr) throw()
{
    if (Ptr != NULL) {
        ExFreePoolWithTag(Ptr, UKE_WIFI_TLV_TAG);
    }
}

void __cdecl operator delete[](void *Ptr, size_t Size) throw()
{
    UNREFERENCED_PARAMETER(Size);
    if (Ptr != NULL) {
        ExFreePoolWithTag(Ptr, UKE_WIFI_TLV_TAG);
    }
}

/* =========================================================================
 * Driver Context Structures
 * ========================================================================= */

typedef struct _UKE_WIFI_CMD_NODE {
    LIST_ENTRY         Link;
    UINT16             MessageId;
    BOOLEAN            IsTask;
    BOOLEAN            Reserved0;
    ULONG              Generation;
    WIFIREQUEST        PendingRequest; /* M1 remains pending until the worker takes the command */
    WDI_MESSAGE_HEADER Header;
    UINT32             PayloadLen;
    UINT8              Payload[1];     /* variable length */
} UKE_WIFI_CMD_NODE;

typedef struct _UKE_WIFI_TX_QUEUE_CTX {
    WDFDEVICE                   Device;
    NETADAPTER                  Adapter;
    const NET_RING_COLLECTION  *Rings;
    NET_EXTENSION               VirtualAddrExt;
    NET_EXTENSION               ExemptionExt;
    BOOLEAN                     HasExemptionExt;
    UINT8                       TxScratch[UKE_WIFI_TX_MAX_FRAME_BYTES];
    UINT8                       EthScratch[UKE_WIFI_TX_MAX_FRAME_BYTES];
} UKE_WIFI_TX_QUEUE_CTX, *PUKE_WIFI_TX_QUEUE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_WIFI_TX_QUEUE_CTX, UkeWifiGetTxQueueCtx);

typedef struct _UKE_WIFI_RX_QUEUE_CTX {
    WDFDEVICE                   Device;
    NETADAPTER                  Adapter;
    const NET_RING_COLLECTION  *Rings;
    NET_EXTENSION               VirtualAddrExt;
    volatile LONG               NotificationEnabled;
    UINT16                      RxSeqNum;
    UINT8                       RxScratch[UKE_WIFI_RX_MAX_FRAME_BYTES];
} UKE_WIFI_RX_QUEUE_CTX, *PUKE_WIFI_RX_QUEUE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_WIFI_RX_QUEUE_CTX, UkeWifiGetRxQueueCtx);

typedef struct _UKE_WIFI_ADAPTER_CTX {
    WDFDEVICE      Device;
    NETADAPTER     Adapter;
    NETPACKETQUEUE TxQueue;
    NETPACKETQUEUE RxQueue;
} UKE_WIFI_ADAPTER_CTX, *PUKE_WIFI_ADAPTER_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_WIFI_ADAPTER_CTX, UkeWifiGetAdapterCtx);

typedef struct _UKE_WIFI_SAE_INBOX {
    BOOLEAN              Valid;
    WDI_SAE_REQUEST_TYPE RequestType;
    WDI_SAE_STATUS       SaeStatus;
    UINT8                Bssid[6];
    UINT16               FiniteCyclicGroup;
    UINT16               CommitStatusCode;
    UINT16               SendConfirm;
    UINT16               ScalarLen;
    UINT16               ElementLen;
    UINT16               AntiCloggingLen;
    UINT16               RejectedGroupsLen;
    UINT16               ConfirmLen;
    UINT8                Scalar[128];
    UINT8                Element[256];
    UINT8                AntiClogging[128];
    UINT8                RejectedGroups[64];
    UINT8                Confirm[128];
} UKE_WIFI_SAE_INBOX;


typedef struct _UKE_WIFI_DEV_CTX {
    WDFDEVICE           Device;
    NETADAPTER          StaAdapter;
    ULONG               OsWdiVersion;

    /* Command queue serialized onto PASSIVE_LEVEL workitem */
    KSPIN_LOCK          CmdListLock;
    LIST_ENTRY          CmdListHead;
    WDFWORKITEM         CmdWorkItem;

    /* Synchronous SAE handoff from EvtSendCommand -> active WDI_TASK_CONNECT (avoids CmdWorkItem deadlock) */
    KSPIN_LOCK          SaeLock;
    KEVENT              SaeParamsEvent;
    volatile LONG       SaeActive;
    volatile LONG       TaskAbortRequested;
    UKE_WIFI_SAE_INBOX *SaeInbox;

    /* Background DP/WMI poll thread (active between WDI_TASK_OPEN and WDI_TASK_CLOSE/Release) */
    KMUTEX              PollLifecycleLock; /* publication, stop claim and join result */
    HANDLE              PollHandle;        /* OBJ_KERNEL_HANDLE, closed only after join */
    KEVENT              PollStopEvent;
    KEVENT              PollWakeEvent;
    volatile LONG       PollActivity;
    volatile LONG       PollRunning;
    volatile LONG       Removing;
    volatile LONG       PollGeneration;
    volatile LONG       PollLeaked;      /* join failed; handle retained for retry */
    /* Stop-call state machine: a second stop caller must never claim success
     * while the first caller is still waiting for the poll thread. */
    volatile LONG       PollEverStarted; /* a poll thread was successfully created */
    volatile LONG       PollStopCompleted; /* its exit was proved and handle closed */
    volatile LONG       ControlOpBusy;
    volatile LONG       ShutdownQuiesce; /* F2B IOCTL/release/D0Exit gate: no BootStack while set */
    volatile LONG       D0Suspended;     /* Device is in D0Exit / D3 / S0ix */
    volatile LONG       ResumeBootNeeded;/* Stack/adapter was active before D0Exit; rebuild in D0Entry */
    NTSTATUS            SuspendDrainStatus;
    UKE_WIFI_PENDING_LOSS PendingLoss; /* protected by RxRingLock */
    volatile LONG       Releasing;       /* ReleaseHardware started; never cleared until a new Prepare */
    volatile LONG       ReleaseFailed;   /* ReleaseHardware failed: cleanup must free nothing */
    KEVENT              HibernateDone;
    NTSTATUS            HibernateStatus;
    KEVENT              CmdIdleEvent;    /* signaled when the command work item is not running */

    /* Modern Standby display-state tracking & symmetric D0 power reference */
    PVOID               DisplayStateReg;
    volatile LONG       DisplayOff;
    volatile LONG       DeferredResumeBoot;
    WDFWAITLOCK         PowerRefLock;
    BOOLEAN             PowerRefHeld;

    /* Radio / Port / STA connection state */
    ULONG               Generation; /* protected by CmdListLock */
    ULONG               QueueDepth;
    UKE_WIFI_CMD_NODE   *ActiveCmd;
    volatile LONG       Suspending;
    volatile LONG       TeardownActive;
    volatile LONG       AdapterGeneration;
    BOOLEAN             PortCreated;
    WDI_PORT_ID         StaPortId;
    BOOLEAN             SoftwareRadioOn;
    BOOLEAN             HardwareRadioOn;
    UINT8               PermanentMac[6];

    /* Connection & crypto state (read by TX queue at DISPATCH_LEVEL via interlocked/spinlock) */
    KSPIN_LOCK          StateLock;
    BOOLEAN             Connected;
    UINT8               ConnectedBssid[6];
    UINT32              ConnectedFreqMhz;
    UINT32              ConnectedCenter1Mhz;
    UINT32              ConnectedCenter2Mhz;
    UINT32              ConnectedChannel;
    UINT32              ConnectedBandId;
    UINT32              ConnectedPhyMode;
    UINT32              ConnectedHeOps;
    UINT16              ConnectedAssocId;
    UINT16              ConnectedBeaconInterval;
    UINT8               ConnectedIsMfp;
    UINT8               ConnectedSsidLen;
    UINT8               ConnectedSsid[32];
    INT32               ConnectedRssi;
    UINT32              ConnectedLinkSpeedKbps;
    UINT32              ConnectedHeMcs1213Map;
    UINT32              ConnectedMissedScans;
    UINT32              ConnectedMissedScansMax;
    volatile LONG64     LastConnectedActivityUs;
    /* 802.11h DFS CSA / ECSA pending state (protected by StateLock) */
    BOOLEAN             CsaPending;
    BOOLEAN             CsaWorkQueued;
    UINT8               CsaTargetBwMhz;
    UINT8               CsaCount;
    UINT32              CsaTargetFreqMhz;
    UINT32              CsaTargetCenter1Mhz;
    UINT32              CsaTargetCenter2Mhz;
    UINT64              CsaDetectedUs;
    WDI_AUTH_ALGORITHM  ConnectedAuthAlgo;
    WDI_CIPHER_ALGORITHM ConnectedUnicastCipher;
    WDI_CIPHER_ALGORITHM ConnectedMulticastCipher;
    UINT8               PtkInstalled;
    UINT8               GtkInstalled;
    UINT8               IgtkInstalled;
    UINT8               InstalledHwEncType;
    UINT32              PrivacyExemptionCount;
    UKE_WIFI_EXEMPTION_ENTRY PrivacyExemptions[UKE_WIFI_MAX_PRIVACY_EXEMPTIONS];

    /* BSS cache (NonPagedPool, protected by BssLock) */
    KSPIN_LOCK          BssLock;
    UKE_WIFI_BSS_CACHE *BssCache;

    /* RX Ethernet II staging ring (NonPagedPool, protected by RxRingLock) */
    KSPIN_LOCK          RxRingLock;
    UKE_WIFI_RX_RING   *RxRing;

    /* Telemetry counters */
    volatile LONG       TxFramesOk;
    volatile LONG       TxFramesDrop;
    volatile LONG       RxFramesQueued;
    volatile LONG       RxFramesDelivered;
    volatile LONG       CmdCount;
    volatile LONG       ScanCount;
    volatile LONG       ConnCount;
    volatile LONG       KeyCount;
    volatile LONG       QueueFlags;
    volatile LONG       WdogDumped;
    volatile LONG       DisconnectCount;
    volatile LONG       CsaSwitchCount;
    volatile LONG       CsaLastFreq;
    volatile LONG       CsaLastErr;
    UINT16              CmdHist[16];
    ULONG               CmdHistCount;
    volatile LONG       CloseQueued;      /* accepted CLOSE commands not yet retired */
    BOOLEAN             CmdWorkerActive;  /* protected by CmdListLock */
} UKE_WIFI_DEV_CTX, *PUKE_WIFI_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_WIFI_DEV_CTX, UkeWifiGetDevCtx);

/* Start parameter block for the poll thread. It carries the generation token so
 * a thread that outlives a timed-out stop can never be "revived" by a later
 * start: it observes a generation mismatch and exits instead of polling. */
typedef struct _UKE_WIFI_POLL_START {
    PUKE_WIFI_DEV_CTX DevCtx;
    LONG              Generation;
} UKE_WIFI_POLL_START, *PUKE_WIFI_POLL_START;

/* =========================================================================
 * Forward Declarations
 * ========================================================================= */

static EVT_WIFI_DEVICE_SEND_COMMAND UkeWifiEvtSendCommand;
static EVT_WIFI_DEVICE_CREATE_ADAPTER UkeWifiEvtCreateAdapter;
static EVT_WDF_WORKITEM UkeWifiEvtCmdWorkItem;
static EVT_NET_ADAPTER_CREATE_TXQUEUE UkeWifiEvtCreateTxQueue;
static EVT_NET_ADAPTER_CREATE_RXQUEUE UkeWifiEvtCreateRxQueue;
static EVT_PACKET_QUEUE_ADVANCE UkeWifiEvtTxQueueAdvance;
static EVT_PACKET_QUEUE_CANCEL UkeWifiEvtTxQueueCancel;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED UkeWifiEvtTxQueueSetNotificationEnabled;
static EVT_PACKET_QUEUE_ADVANCE UkeWifiEvtRxQueueAdvance;
static EVT_PACKET_QUEUE_CANCEL UkeWifiEvtRxQueueCancel;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED UkeWifiEvtRxQueueSetNotificationEnabled;
static KSTART_ROUTINE UkeWifiPollThreadMain;

/* =========================================================================
 * Indication Helpers (TLV Generation + WifiDeviceReceiveIndication)
 * ========================================================================= */

static VOID UkeWifiInitTlvCtx(_In_ const UKE_WIFI_DEV_CTX *DevCtx, _Out_ TLV_CONTEXT *OutCtx)
{
    OutCtx->AllocationContext = (ULONG_PTR)UKE_WIFI_TLV_TAG;
    OutCtx->PeerVersion = (DevCtx != NULL && DevCtx->OsWdiVersion != 0U)
        ? DevCtx->OsWdiVersion
        : WDI_VERSION_LATEST;
}

static NDIS_STATUS UkeWifiSendRawIndication(
    _In_ WDFDEVICE Device,
    _In_ UINT16 IndicationId,
    _In_ WDI_PORT_ID PortId,
    _In_ UINT32 TransactionId,
    _In_ NDIS_STATUS WdiStatus,
    _In_reads_bytes_(TotalBufLen) UINT8 *GeneratedBufWithReservedHdr,
    _In_ ULONG TotalBufLen
)
{
    WDFMEMORY mem = NULL;
    PVOID memBuf = NULL;
    WDI_MESSAGE_HEADER *hdr;
    NTSTATUS ntStatus;

    if (GeneratedBufWithReservedHdr == NULL || TotalBufLen < sizeof(WDI_MESSAGE_HEADER)) {
        return NDIS_STATUS_INVALID_DATA;
    }

    hdr = (WDI_MESSAGE_HEADER *)GeneratedBufWithReservedHdr;
    RtlZeroMemory(hdr, sizeof(*hdr));
    hdr->PortId        = PortId;
    hdr->Reserved      = 0U;
    hdr->Status        = WdiStatus;
    hdr->TransactionId = TransactionId;
    hdr->IhvSpecificId = 0U;

    ntStatus = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, UKE_WIFI_POOL_TAG, TotalBufLen, &mem, &memBuf);
    if (!NT_SUCCESS(ntStatus) || mem == NULL || memBuf == NULL) {
        return NDIS_STATUS_RESOURCES;
    }

    RtlCopyMemory(memBuf, GeneratedBufWithReservedHdr, TotalBufLen);
    /* WifiDeviceReceiveIndication queues the indication; deleting the
     * WDFMEMORY here races the framework's asynchronous consumer and was the
     * crash after scan completion. Ownership transfers with the call. */
    WifiDeviceReceiveIndication(Device, IndicationId, mem);
    UkeWpssRecord(Device, UkeLogIndicate, IndicationId, TransactionId);
    return NDIS_STATUS_SUCCESS;
}

static VOID UkeWifiSendEmptyTaskComplete(
    _In_ WDFDEVICE Device,
    _In_ UINT16 IndicationId,
    _In_ WDI_PORT_ID PortId,
    _In_ UINT32 TransactionId,
    _In_ NDIS_STATUS WdiStatus
)
{
    UINT8 buf[sizeof(WDI_MESSAGE_HEADER)];
    RtlZeroMemory(buf, sizeof(buf));
    UkeWifiSendRawIndication(
        Device,
        IndicationId,
        PortId,
        TransactionId,
        WdiStatus,
        buf,
        (ULONG)sizeof(buf)
    );
}

static VOID UkeWifiIndicateRadioStatus(_In_ PUKE_WIFI_DEV_CTX DevCtx)
{
    TLV_CONTEXT tlvCtx;
    WDI_INDICATION_RADIO_STATUS_PARAMETERS params;
    ULONG bufLen = 0U;
    UINT8 *buf = NULL;
    NDIS_STATUS ndisStatus;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    params.RadioState.HardwareState = DevCtx->HardwareRadioOn;
    params.RadioState.SoftwareState = DevCtx->SoftwareRadioOn;

    ndisStatus = GenerateWdiIndicationRadioStatusFromIhv(
        &params,
        (ULONG)sizeof(WDI_MESSAGE_HEADER),
        &tlvCtx,
        &bufLen,
        &buf
    );
    if (ndisStatus == NDIS_STATUS_SUCCESS && buf != NULL) {
        UkeWifiSendRawIndication(
            DevCtx->Device,
            WDI_INDICATION_RADIO_STATUS,
            WDI_PORT_ID_ADAPTER,
            0U,
            NDIS_STATUS_SUCCESS,
            buf,
            bufLen
        );
        FreeGenerated(buf);
    }
}

static NETADAPTER UkeWifiReferenceAdapter(PUKE_WIFI_DEV_CTX DevCtx)
{
    KIRQL irql;
    NETADAPTER adapter;
    KeAcquireSpinLock(&DevCtx->RxRingLock, &irql);
    adapter = DevCtx->StaAdapter;
    if (adapter != NULL) {
        WdfObjectReference(adapter);
    }
    KeReleaseSpinLock(&DevCtx->RxRingLock, irql);
    return adapter;
}

static VOID UkeWifiSetAdapterLinkState(
    _In_ NETADAPTER adapter,
    _In_ BOOLEAN Connected,
    _In_ ULONG64 LinkSpeedBps
)
{
    NET_ADAPTER_LINK_STATE linkState;

    if (Connected) {
        NET_ADAPTER_LINK_STATE_INIT(
            &linkState,
            LinkSpeedBps,
            MediaConnectStateConnected,
            MediaDuplexStateFull,
            NetAdapterPauseFunctionTypeUnsupported,
            NetAdapterAutoNegotiationFlagNone
        );
    } else {
        NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&linkState);
    }
    NetAdapterSetLinkState(adapter, &linkState);
}

static VOID UkeWifiUpdateAdapterLinkState(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ BOOLEAN Connected,
    _In_ ULONG64 LinkSpeedBps
)
{
    NETADAPTER adapter = UkeWifiReferenceAdapter(DevCtx);
    if (adapter != NULL) {
        UkeWifiSetAdapterLinkState(adapter, Connected, LinkSpeedBps);
        WdfObjectDereference(adapter);
    }
}

static NDIS_STATUS UkeWifiIndicateDisassociation(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ WDI_PORT_ID PortId,
    _In_reads_bytes_(6) const UINT8 Bssid[6],
    _In_ WDI_ASSOC_STATUS WabiReason
)
{
    TLV_CONTEXT tlvCtx;
    WDI_INDICATION_DISASSOCIATION_PARAMETERS disParams;
    ULONG genLen = 0U;
    UINT8 *genBuf = NULL;

    if (DevCtx == NULL || DevCtx->Device == NULL || Bssid == NULL) {
        return NDIS_STATUS_INVALID_DATA;
    }

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    RtlZeroMemory(&disParams, sizeof(disParams));
    RtlCopyMemory(disParams.DisconnectIndicationParameters.MacAddress.Address, Bssid, 6U);
    disParams.DisconnectIndicationParameters.DisassociationWABIReason = WabiReason;

    if (GenerateWdiIndicationDisassociationFromIhv(
            &disParams,
            (ULONG)sizeof(WDI_MESSAGE_HEADER),
            &tlvCtx,
            &genLen,
            &genBuf) == NDIS_STATUS_SUCCESS && genBuf != NULL) {
        NDIS_STATUS status = UkeWifiSendRawIndication(
            DevCtx->Device,
            WDI_INDICATION_DISASSOCIATION,
            PortId,
            0U,
            NDIS_STATUS_SUCCESS,
            genBuf,
            genLen
        );
        FreeGenerated(genBuf);
        return status;
    }
    return NDIS_STATUS_FAILURE;
}

static VOID UkeWifiClearConnectionState(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _Out_ UKE_WIFI_LOST_LINK *LostLink
)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
    LostLink->Connected = DevCtx->Connected;
    LostLink->PortId = DevCtx->StaPortId;
    RtlCopyMemory(LostLink->Bssid, DevCtx->ConnectedBssid, sizeof(LostLink->Bssid));
    DevCtx->Connected = FALSE;
    RtlZeroMemory(DevCtx->ConnectedBssid, 6U);
    DevCtx->ConnectedFreqMhz = 0U;
    DevCtx->ConnectedCenter1Mhz = 0U;
    DevCtx->ConnectedCenter2Mhz = 0U;
    DevCtx->ConnectedChannel = 0U;
    DevCtx->ConnectedBandId = 0U;
    DevCtx->ConnectedPhyMode = 0U;
    DevCtx->ConnectedHeOps = 0U;
    DevCtx->ConnectedAssocId = 0U;
    DevCtx->ConnectedBeaconInterval = 0U;
    DevCtx->ConnectedIsMfp = 0U;
    DevCtx->ConnectedSsidLen = 0U;
    RtlZeroMemory(DevCtx->ConnectedSsid, sizeof(DevCtx->ConnectedSsid));
    DevCtx->ConnectedRssi = 0;
    DevCtx->ConnectedLinkSpeedKbps = 0U;
    DevCtx->ConnectedHeMcs1213Map = 0U;
    DevCtx->ConnectedMissedScans = 0U;
    DevCtx->PtkInstalled = 0U;
    DevCtx->GtkInstalled = 0U;
    DevCtx->IgtkInstalled = 0U;
    DevCtx->InstalledHwEncType = UKE_DP_TX_ENC_NO_CIPHER;
    DevCtx->CsaPending = FALSE;
    DevCtx->CsaWorkQueued = FALSE;
    DevCtx->CsaTargetFreqMhz = 0U;
    DevCtx->CsaTargetCenter1Mhz = 0U;
    DevCtx->CsaTargetCenter2Mhz = 0U;
    DevCtx->CsaCount = 0U;
    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

    if (DevCtx->RxRing != NULL) {
        KeAcquireSpinLock(&DevCtx->RxRingLock, &oldIrql);
        UkeWifiRxRingReset(DevCtx->RxRing);
        KeReleaseSpinLock(&DevCtx->RxRingLock, oldIrql);
    }

}

static VOID UkeWifiPublishLinkLoss(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ const UKE_WIFI_LOST_LINK *LostLink
)
{
    UkeWifiUpdateAdapterLinkState(DevCtx, FALSE, 0ULL);
    if (LostLink->Connected) {
        UkeWifiIndicateDisassociation(DevCtx, LostLink->PortId, LostLink->Bssid, WDI_ASSOC_STATUS_UNREACHABLE);
    }
}

static VOID UkeWifiDiscardPendingLoss(PUKE_WIFI_DEV_CTX ctx)
{
    KIRQL irql;
    KeAcquireSpinLock(&ctx->RxRingLock, &irql);
    UkeWifiForgetLoss(&ctx->PendingLoss);
    KeReleaseSpinLock(&ctx->RxRingLock, irql);
}

/* The command worker and poll thread have stopped. Never reassign an old
 * peer to an adapter that replaced it during the connection teardown. */
static VOID UkeWifiSuspendLink(PUKE_WIFI_DEV_CTX ctx, WDF_POWER_DEVICE_STATE target)
{
    UKE_WIFI_LOST_LINK lost;
    KIRQL irql;
    LONG generation = InterlockedCompareExchange(&ctx->AdapterGeneration, 0L, 0L);
    UkeWifiClearConnectionState(ctx, &lost);
    KeAcquireSpinLock(&ctx->RxRingLock, &irql);
    BOOLEAN resume = ctx->StaAdapter != NULL && !ctx->Releasing && target != WdfPowerDeviceD3Final;
    InterlockedExchange(&ctx->ResumeBootNeeded, resume ? 1L : 0L);
    if (resume && generation == ctx->AdapterGeneration) {
        UkeWifiSaveLoss(&ctx->PendingLoss, (ULONG)generation, &lost);
    } else {
        UkeWifiForgetLoss(&ctx->PendingLoss);
    }
    KeReleaseSpinLock(&ctx->RxRingLock, irql);
}

static VOID UkeWifiPublishResumeLink(PUKE_WIFI_DEV_CTX ctx)
{
    KIRQL irql;
    UKE_WIFI_LOST_LINK lost;
    NETADAPTER adapter = NULL;
    int indicate = 0;

    KeAcquireSpinLock(&ctx->RxRingLock, &irql);
    if (!ctx->Suspending && !ctx->D0Suspended && !ctx->Releasing &&
        ctx->StaAdapter != NULL && InterlockedExchange(&ctx->ResumeBootNeeded, 0L)) {
        adapter = ctx->StaAdapter;
        WdfObjectReference(adapter);
        indicate = UkeWifiTakeLoss(&ctx->PendingLoss, (ULONG)ctx->AdapterGeneration, &lost);
    }
    KeReleaseSpinLock(&ctx->RxRingLock, irql);

    if (adapter != NULL) {
        InterlockedExchange(&ctx->DeferredResumeBoot, 0L);
        UkeWifiSetAdapterLinkState(adapter, FALSE, 0ULL);
        if (indicate) {
            NDIS_STATUS status = UkeWifiIndicateDisassociation(ctx, lost.PortId, lost.Bssid,
                WDI_ASSOC_STATUS_UNREACHABLE);
            UkeWpssWifiWriteDiag(L"WifiD0DisassocStatus", (ULONG)status);
        }
        WdfObjectDereference(adapter);
        UkeWpssWifiWriteDiag(L"WifiD0LinkLossPublished", indicate ? 2U : 1U);
    }
}

static UINT64 UkeWifiQueryHostTime100ns(void)
{
    LARGE_INTEGER sysTime;
    KeQuerySystemTimePrecise(&sysTime);
    return (UINT64)sysTime.QuadPart;
}

static VOID UkeWifiIndicateLinkState(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ WDI_PORT_ID PortId,
    _In_reads_bytes_(6) const UINT8 Bssid[6],
    _In_ UINT32 LinkKbps,
    _In_ INT32 RssiDbm
)
{
    TLV_CONTEXT tlvCtx;
    WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS linkParams;
    ULONG bufLen = 0U;
    UINT8 *buf = NULL;
    INT32 clampedRssi = UkeWifiBssClampRssi(RssiDbm);

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    RtlZeroMemory(&linkParams, sizeof(linkParams));
    RtlCopyMemory(linkParams.LinkStateChangeParameters.PeerMACAddress.Address, Bssid, 6U);
    linkParams.LinkStateChangeParameters.TxLinkSpeed = (LinkKbps != 0U) ? LinkKbps : UKE_WIFI_DEF_LINK_SPEED_KBPS;
    linkParams.LinkStateChangeParameters.RxLinkSpeed = (LinkKbps != 0U) ? LinkKbps : UKE_WIFI_DEF_LINK_SPEED_KBPS;
    linkParams.LinkStateChangeParameters.LinkQuality = (UINT8)UkeWifiRssiToLinkQuality(clampedRssi);

    if (GenerateWdiIndicationLinkStateChangeFromIhv(
            &linkParams,
            (ULONG)sizeof(WDI_MESSAGE_HEADER),
            &tlvCtx,
            &bufLen,
            &buf) == NDIS_STATUS_SUCCESS && buf != NULL) {
        UkeWifiSendRawIndication(
            DevCtx->Device,
            WDI_INDICATION_LINK_STATE_CHANGE,
            PortId,
            0U,
            NDIS_STATUS_SUCCESS,
            buf,
            bufLen
        );
        FreeGenerated(buf);
    }
}

static VOID UkeWifiIndicateSaeParamsNeeded(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ WDI_PORT_ID PortId,
    _In_reads_bytes_(6) const UINT8 Bssid[6],
    _In_ WDI_SAE_INDICATION_TYPE IndType,
    _In_reads_bytes_opt_(FrameBodyLen) const UINT8 *FrameBody,
    _In_ UINT32 FrameBodyLen,
    _In_ BOOLEAN IncludeStatus,
    _In_ WDI_SAE_STATUS SaeStatus
)
{
    TLV_CONTEXT tlvCtx;
    WDI_INDICATION_SAE_AUTH_PARAMS_NEEDED_PARAMETERS params;
    ULONG bufLen = 0U;
    UINT8 *buf = NULL;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    RtlZeroMemory(&params, sizeof(params));
    RtlCopyMemory(params.BssId.Address, Bssid, 6U);
    params.SAEIndicationType = IndType;

    if (FrameBody != NULL && FrameBodyLen > 0U) {
        if (IndType == WDI_SAE_INDICATION_TYPE_COMMIT_FRAME) {
            if (params.SAECommitFrame.AllocateElements(FrameBodyLen, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                RtlCopyMemory(params.SAECommitFrame.pElements, FrameBody, FrameBodyLen);
                params.Optional.SAECommitFrame_IsPresent = TRUE;
            }
        } else if (IndType == WDI_SAE_INDICATION_TYPE_CONFIRM_FRAME) {
            if (params.SAEConfirmFrame.AllocateElements(FrameBodyLen, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                RtlCopyMemory(params.SAEConfirmFrame.pElements, FrameBody, FrameBodyLen);
                params.Optional.SAEConfirmFrame_IsPresent = TRUE;
            }
        }
    }
    if (IncludeStatus) {
        params.SAEStatus = SaeStatus;
        params.Optional.SAEStatus_IsPresent = TRUE;
    }

    if (GenerateWdiIndicationSaeAuthParamsNeededFromIhv(
            &params,
            (ULONG)sizeof(WDI_MESSAGE_HEADER),
            &tlvCtx,
            &bufLen,
            &buf) == NDIS_STATUS_SUCCESS && buf != NULL) {
        UkeWifiSendRawIndication(
            DevCtx->Device,
            WDI_INDICATION_SAE_AUTH_PARAMS_NEEDED,
            PortId,
            0U,
            NDIS_STATUS_SUCCESS,
            buf,
            bufLen
        );
        FreeGenerated(buf);
    }
}

static VOID UkeWifiIndicateBssCacheEx(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ WDI_PORT_ID PortId,
    _In_ BOOLEAN FreshScanOnly,
    _In_ UINT32 FreshScanGen
)
{
    UKE_WIFI_BSS_ENTRY *snap = NULL;
    UINT32 count = 0U;
    ULONG filtered = 0U;
    UINT32 curScanGen = 0U;
    UINT64 nowUs;
    UINT64 fallbackHostTime;
    BOOLEAN protValid = FALSE;
    UINT8 protBssid[6];
    KIRQL oldIrql;
    TLV_CONTEXT tlvCtx;
    UINT32 i;

    if (DevCtx->BssCache == NULL) {
        return;
    }

    snap = (UKE_WIFI_BSS_ENTRY *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_BSS_ENTRY) * UKE_WIFI_BSS_MAX_ENTRIES,
        UKE_WIFI_POOL_TAG
    );
    if (snap == NULL) {
        return;
    }

    nowUs = UkeWpssWifiGetTimeUs(DevCtx->Device);
    fallbackHostTime = UkeWifiQueryHostTime100ns();

    /* Protect the connected BSSID while associated & within the 60 s protection window */
    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
    if (DevCtx->Connected) {
        UINT64 lastAct = (UINT64)InterlockedCompareExchange64(&DevCtx->LastConnectedActivityUs, 0LL, 0LL);
        if (nowUs >= lastAct && (nowUs - lastAct) <= UKE_WIFI_CONN_PROTECT_US) {
            RtlCopyMemory(protBssid, DevCtx->ConnectedBssid, 6U);
            protValid = TRUE;
        }
    }
    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

    KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
    if (!FreshScanOnly) {
        (VOID)UkeWifiBssCachePruneStale(
            DevCtx->BssCache,
            nowUs,
            UKE_WIFI_BSS_DEFAULT_TTL_US,
            0U,
            0U,
            protValid ? protBssid : NULL
        );
    }
    curScanGen = DevCtx->BssCache->ScanGen;
    for (i = 0U; i < DevCtx->BssCache->Count && i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
        const UKE_WIFI_BSS_ENTRY *e = &DevCtx->BssCache->Entries[i];

        if (e->Valid == 0U) {
            continue;
        }
        if (FreshScanOnly && e->LastScanGen != FreshScanGen) {
            filtered++;
            continue;
        }
        if (!FreshScanOnly &&
            !(protValid && RtlEqualMemory(e->Bssid, protBssid, 6U)) &&
            nowUs >= e->LastSeenUs &&
            (nowUs - e->LastSeenUs) > UKE_WIFI_BSS_DEFAULT_TTL_US) {
            filtered++;
            continue;
        }
        if (e->SsidLen == 0U || e->SsidLen > UKE_WIFI_BSS_MAX_SSID_LEN ||
            e->BeaconBodyLen < UKE_WIFI_BEACON_FIXED_LEN ||
            e->BeaconBodyLen > UKE_WIFI_BSS_MAX_BODY_BYTES ||
            e->FreqMhz == 0U ||
            !UkeWifiBssBssidIsUnicast(e->Bssid) ||
            !UkeWifiBssChannelBandValid(e->Channel, e->BandId)) {
            filtered++;
            continue;
        }
        snap[count++] = *e;
    }
    KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);

    ULONG indicatedTotal = 0U;
    ULONG indicatedBatches = 0U;
    NDIS_STATUS lastGenStatus = NDIS_STATUS_SUCCESS;

    /* Batch by both entry count and total beacon-body bytes so one
     * indication never carries an outsized TLV stream. */
    for (i = 0U; i < count; ) {
        UINT32 batch = 0U;
        UINT32 bodyBytes = 0U;
        UINT32 j;
        WDI_INDICATION_BSS_ENTRY_LIST_PARAMETERS params;
        ULONG bufLen = 0U;
        UINT8 *buf = NULL;
        NDIS_STATUS ndisStatus;

        while (i + batch < count && batch < UKE_WIFI_BSS_MAX_ENTRIES_PER_IND) {
            UINT32 bodyLen = (UINT32)snap[i + batch].BeaconBodyLen;
            if (batch > 0U && bodyBytes + bodyLen > UKE_WIFI_BSS_BODY_BUDGET_PER_IND) {
                break;
            }
            bodyBytes += bodyLen;
            batch++;
        }
        if (batch == 0U) {
            break;
        }

        RtlZeroMemory(&params, sizeof(params));

        ndisStatus = params.DeviceDescriptor.AllocateElements(batch, tlvCtx.AllocationContext);
        if (ndisStatus != NDIS_STATUS_SUCCESS) {
            lastGenStatus = ndisStatus;
            break;
        }
        params.Optional.DeviceDescriptor_IsPresent = TRUE;

        for (j = 0U; j < batch; ++j) {
            UKE_WIFI_BSS_ENTRY *e = &snap[i + j];
            WDI_BSS_ENTRY_CONTAINER *dst = &params.DeviceDescriptor.pElements[j];

            RtlZeroMemory(dst, sizeof(*dst));
            RtlCopyMemory(dst->BSSID.Address, e->Bssid, 6U);
            dst->SignalInfo.RSSI           = UkeWifiBssClampRssi(e->RssiDbm);
            dst->SignalInfo.LinkQuality    = UkeWifiRssiToLinkQuality(dst->SignalInfo.RSSI);
            dst->ChannelInfo.ChannelNumber = e->Channel;
            dst->ChannelInfo.BandId        = (WDI_BAND_ID)e->BandId;

            /* Report actual Beacon/ProbeResp arrival FILETIME so Windows ages
             * departed APs accurately instead of stamping them as brand-new. */
            dst->EntryAgeInfo.HostTimeStamp     = (e->LastSeenHostTime != 0ULL) ? e->LastSeenHostTime : fallbackHostTime;
            dst->EntryAgeInfo.CachedInformation = (!FreshScanOnly && e->LastScanGen != curScanGen) ? TRUE : FALSE;
            dst->Optional.EntryAgeInfo_IsPresent = TRUE;

            if (dst->BeaconFrame.AllocateElements(
                    (UINT32)e->BeaconBodyLen, tlvCtx.AllocationContext) ==
                NDIS_STATUS_SUCCESS) {
                RtlCopyMemory(dst->BeaconFrame.pElements, e->BeaconBody,
                              e->BeaconBodyLen);
                dst->Optional.BeaconFrame_IsPresent = TRUE;
            }
        }

        ndisStatus = GenerateWdiIndicationBssEntryListFromIhv(
            &params,
            (ULONG)sizeof(WDI_MESSAGE_HEADER),
            &tlvCtx,
            &bufLen,
            &buf
        );
        lastGenStatus = ndisStatus;
        if (ndisStatus == NDIS_STATUS_SUCCESS && buf != NULL) {
            UkeWifiSendRawIndication(
                DevCtx->Device,
                WDI_INDICATION_BSS_ENTRY_LIST,
                PortId,
                0U,
                NDIS_STATUS_SUCCESS,
                buf,
                bufLen
            );
            FreeGenerated(buf);
            indicatedTotal += batch;
            indicatedBatches++;
        }

        i += batch;
    }

    UkeWpssWifiWriteDiag(L"WifiLastBssIndicated", indicatedTotal);
    UkeWpssWifiWriteDiag(L"WifiBssBatches", indicatedBatches);
    UkeWpssWifiWriteDiag(L"WifiBssGenStatus", (ULONG)lastGenStatus);
    UkeWpssWifiWriteDiag(L"WifiBssPortId", (ULONG)PortId);
    UkeWpssWifiWriteDiag(L"WifiBssFiltered", filtered);
    ExFreePoolWithTag(snap, UKE_WIFI_POOL_TAG);
}

static VOID UkeWifiIndicateBssCache(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ WDI_PORT_ID PortId)
{
    UkeWifiIndicateBssCacheEx(DevCtx, PortId, FALSE, 0U);
}

/* =========================================================================
 * Callbacks From uke_wpss.c (WMI Mgmt RX & DP REO RX / WBM TX Comp)
 * ========================================================================= */

static NTSTATUS UkeWifiEnqueueInternal(PUKE_WIFI_DEV_CTX ctx, UKE_WIFI_CMD_NODE *node)
{
    KIRQL irql;
    KeAcquireSpinLock(&ctx->CmdListLock, &irql);
    if ((ctx->Suspending && node->MessageId != UKE_WIFI_INTERNAL_HIBERNATE) ||
        ctx->D0Suspended || ctx->Releasing || ctx->ShutdownQuiesce) {
        KeReleaseSpinLock(&ctx->CmdListLock, irql);
        ExFreePoolWithTag(node, UKE_WIFI_POOL_TAG);
        return STATUS_DEVICE_NOT_READY;
    }
    node->Generation = ctx->Generation;
    if (node->MessageId == UKE_WIFI_INTERNAL_BOOT) {
        InsertHeadList(&ctx->CmdListHead, &node->Link);
    } else {
        InsertTailList(&ctx->CmdListHead, &node->Link);
    }
    ++ctx->QueueDepth;
    UkeWpssRecord(ctx->Device, UkeLogQueue, node->MessageId, ctx->QueueDepth);
    KeReleaseSpinLock(&ctx->CmdListLock, irql);
    WdfWorkItemEnqueue(ctx->CmdWorkItem);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWifiScheduleStart(PUKE_WIFI_DEV_CTX ctx)
{
    UKE_WIFI_CMD_NODE *node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*node), UKE_WIFI_POOL_TAG);
    if (!node) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    node->MessageId = UKE_WIFI_INTERNAL_BOOT;
    node->IsTask = TRUE;
    return UkeWifiEnqueueInternal(ctx, node);
}

static VOID UkeWifiEnqueueCsaSwitch(_In_ PUKE_WIFI_DEV_CTX DevCtx)
{
    KIRQL oldIrql;

    if (DevCtx == NULL || DevCtx->CmdWorkItem == NULL ||
        InterlockedCompareExchange(&DevCtx->Releasing, 0L, 0L) != 0L ||
        UkeWifiCommandsQuiescing(DevCtx->Device)) {
        if (DevCtx != NULL) {
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            DevCtx->CsaWorkQueued = FALSE;
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        }
        return;
    }

    UKE_WIFI_CMD_NODE *node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_CMD_NODE),
        UKE_WIFI_POOL_TAG
    );
    if (node == NULL) {
        KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
        DevCtx->CsaWorkQueued = FALSE;
        KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        return;
    }

    RtlZeroMemory(node, sizeof(*node));
    node->MessageId     = UKE_WIFI_INTERNAL_CSA_SWITCH;
    node->IsTask        = TRUE;
    node->Header.PortId = DevCtx->StaPortId;

    (VOID)UkeWifiEnqueueInternal(DevCtx, node);
}

static VOID UkeWifiRecordCsaIfApplicable(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ const UKE_WIFI_CSA_INFO *Csa,
    _In_ UINT64 NowUs
)
{
    BOOLEAN queueCsa = FALSE;
    KIRQL oldIrql;

    if (DevCtx == NULL || Csa == NULL || Csa->Valid == 0U || Csa->NewFreqMhz == 0U) {
        return;
    }
    if (InterlockedCompareExchange(&DevCtx->Releasing, 0L, 0L) != 0L) {
        return;
    }

    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
    if (DevCtx->Connected && Csa->NewFreqMhz != DevCtx->ConnectedFreqMhz) {
        DevCtx->CsaPending          = TRUE;
        DevCtx->CsaTargetFreqMhz    = Csa->NewFreqMhz;
        DevCtx->CsaTargetCenter1Mhz = Csa->NewCenter1Mhz;
        DevCtx->CsaTargetCenter2Mhz = Csa->NewCenter2Mhz;
        DevCtx->CsaTargetBwMhz      = Csa->NewBwMhz;
        DevCtx->CsaCount            = Csa->Count;
        DevCtx->CsaDetectedUs       = NowUs;
        if (Csa->Count <= 1U && !DevCtx->CsaWorkQueued) {
            DevCtx->CsaWorkQueued = TRUE;
            queueCsa = TRUE;
        }
    }
    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

    if (queueCsa) {
        UkeWifiEnqueueCsaSwitch(DevCtx);
    }
}

static void UkeWifiOnMgmtRxFromHw(
    void *CbCtx,
    UINT16 FrameCtrl,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    const UINT8 *FrameBuf,
    UINT32 FrameLen
)
{
    PUKE_WIFI_DEV_CTX devCtx = (PUKE_WIFI_DEV_CTX)CbCtx;
    UINT8 ftype;
    UINT8 subtype;

    if (devCtx == NULL || FrameBuf == NULL || FrameLen < UKE_WIFI_MGMT_HDR_LEN) {
        return;
    }

    ftype   = (UINT8)((FrameCtrl >> 2U) & 0x03U);
    subtype = (UINT8)((FrameCtrl >> 4U) & 0x0FU);
    if (ftype != 0U) {
        return;
    }

    /* Beacon (8) or Probe Response (5) -> update BSS cache with true primary channel IE & FILETIME */
    if ((subtype == 8U || subtype == 5U) && devCtx->BssCache != NULL) {
        KIRQL oldIrql;
        UINT64 nowUs = UkeWpssWifiGetTimeUs(devCtx->Device);
        UINT64 hostTime100ns = UkeWifiQueryHostTime100ns();
        INT32 clampedRssi = UkeWifiBssClampRssi(RssiDbm);
        UINT32 primaryFreq = FreqMhz;
        BOOLEAN isOffChannelLeak = FALSE;
        BOOLEAN fromConnectedAp = FALSE;
        UINT32 connFreq = 0U;

        if (FrameLen > (UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN)) {
            if (UkeWifiExtractPrimaryFreqFromIes(
                    FrameBuf + UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN,
                    FrameLen - (UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN),
                    FreqMhz,
                    &primaryFreq) &&
                primaryFreq != 0U && FreqMhz != 0U && primaryFreq != FreqMhz) {
                isOffChannelLeak = TRUE;
            }
        }

        KeAcquireSpinLock(&devCtx->BssLock, &oldIrql);
        (VOID)UkeWifiBssCacheUpsertEx(
            devCtx->BssCache,
            FrameBuf,
            FrameLen,
            FreqMhz,
            clampedRssi,
            nowUs,
            hostTime100ns
        );
        KeReleaseSpinLock(&devCtx->BssLock, oldIrql);

        /* Refresh real-time RSSI (only on-channel!) & activity timestamp if from our connected AP */
        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        if (devCtx->Connected && RtlEqualMemory(FrameBuf + 16U, devCtx->ConnectedBssid, 6U)) {
            fromConnectedAp = TRUE;
            connFreq = devCtx->ConnectedFreqMhz;
            if (!isOffChannelLeak) {
                devCtx->ConnectedRssi = clampedRssi;
            }
            devCtx->ConnectedMissedScans = 0U;
            InterlockedExchange64(&devCtx->LastConnectedActivityUs, (LONG64)nowUs);
        }
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

        /* Check Beacon/ProbeResp from connected AP for 802.11h CSA (IE 37) / ECSA (IE 60) */
        if (fromConnectedAp) {
            UKE_WIFI_CSA_INFO csa;
            if (UkeWifiParseCsaFromMgmtFrame(FrameBuf, FrameLen, connFreq, &csa)) {
                UkeWifiRecordCsaIfApplicable(devCtx, &csa, nowUs);
            }
        }
        return;
    }

    /* Spectrum Management (0/4) or Public Action (4/4) Channel Switch Announcement from connected AP */
    if ((subtype == 13U || subtype == 14U) && FrameLen >= 30U) {
        static const UINT8 kBcastMac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
        BOOLEAN match = FALSE;
        UINT32 connFreq = 0U;
        KIRQL oldIrql;

        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        if (devCtx->Connected &&
            RtlEqualMemory(FrameBuf + 16U, devCtx->ConnectedBssid, 6U) &&
            (RtlEqualMemory(FrameBuf + 4U, devCtx->PermanentMac, 6U) ||
             RtlEqualMemory(FrameBuf + 4U, kBcastMac, 6U))) {
            match = TRUE;
            connFreq = devCtx->ConnectedFreqMhz;
        }
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

        if (match) {
            UKE_WIFI_CSA_INFO csa;
            if (UkeWifiParseCsaFromMgmtFrame(FrameBuf, FrameLen, connFreq, &csa)) {
                UINT64 nowUs = UkeWpssWifiGetTimeUs(devCtx->Device);
                UkeWifiRecordCsaIfApplicable(devCtx, &csa, nowUs);
            }
        }
        return;
    }

    /* Unsolicited AP Deauth (12) or Disassoc (10) addressed to OUR STA (or broadcast) -> notify OS */
    if ((subtype == 12U || subtype == 10U) &&
        FrameLen >= 26U &&
        InterlockedCompareExchange(&devCtx->ControlOpBusy, 0L, 0L) == 0L) {
        static const UINT8 kBcastMac[6] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };
        BOOLEAN match = FALSE;
        KIRQL oldIrql;

        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        if (devCtx->Connected &&
            RtlEqualMemory(FrameBuf + 16U, devCtx->ConnectedBssid, 6U) &&
            (RtlEqualMemory(FrameBuf + 4U, devCtx->PermanentMac, 6U) ||
             RtlEqualMemory(FrameBuf + 4U, kBcastMac, 6U))) {
            match = TRUE;
        }
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

        if (match && devCtx->CmdWorkItem != NULL) {
            SIZE_T nodeBytes = FIELD_OFFSET(UKE_WIFI_CMD_NODE, Payload) + 2U;
            UKE_WIFI_CMD_NODE *node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(
                POOL_FLAG_NON_PAGED,
                nodeBytes,
                UKE_WIFI_POOL_TAG
            );
            if (node != NULL) {
                RtlZeroMemory(node, nodeBytes);
                node->MessageId     = UKE_WIFI_INTERNAL_AP_DEAUTH;
                node->IsTask        = TRUE;
                node->Header.PortId = devCtx->StaPortId;
                node->PayloadLen    = 2U;
                node->Payload[0]    = FrameBuf[24];
                node->Payload[1]    = FrameBuf[25];

                (VOID)UkeWifiEnqueueInternal(devCtx, node);
            }
        }
    }
}

static void UkeWifiOnRxEthFromHw(
    void *CbCtx,
    const UINT8 *EthFrame,
    UINT32 FrameLen,
    const UKE_DP_RX_META *Meta
)
{
    PUKE_WIFI_DEV_CTX devCtx = (PUKE_WIFI_DEV_CTX)CbCtx;
    KIRQL oldIrql;
    int pushed;
    NETPACKETQUEUE rxQueue = NULL;

    UNREFERENCED_PARAMETER(Meta);

    if (devCtx == NULL || devCtx->RxRing == NULL || EthFrame == NULL || FrameLen < 14U) {
        return;
    }

    KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
    pushed = UkeWifiRxRingPush(devCtx->RxRing, EthFrame, FrameLen);
    if (pushed != 0 && devCtx->StaAdapter != NULL) {
        PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx(devCtx->StaAdapter);
        if (adapCtx != NULL && adapCtx->RxQueue != NULL) {
            PUKE_WIFI_RX_QUEUE_CTX rqCtx = UkeWifiGetRxQueueCtx(adapCtx->RxQueue);
            if (rqCtx != NULL && InterlockedCompareExchange(&rqCtx->NotificationEnabled, 0L, 0L) != 0L) {
                rxQueue = adapCtx->RxQueue;
                WdfObjectReferenceWithTag(rxQueue, (PVOID)UKE_WIFI_POOL_TAG);
            }
        }
    }
    KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);

    if (pushed != 0) {
        UINT64 nowUs = UkeWpssWifiGetTimeUs(devCtx->Device);
        InterlockedIncrement(&devCtx->RxFramesQueued);
        InterlockedExchange64(&devCtx->LastConnectedActivityUs, (LONG64)nowUs);
        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        if (devCtx->Connected) {
            devCtx->ConnectedMissedScans = 0U;
        }
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);
        if (rxQueue != NULL) {
            NetRxQueueNotifyMoreReceivedPacketsAvailable(rxQueue);
            WdfObjectDereferenceWithTag(rxQueue, (PVOID)UKE_WIFI_POOL_TAG);
        }
    }
}

static void UkeWifiOnLinkLostFromHw(
    void *CbCtx,
    UINT32 VdevId,
    UINT32 Reason
)
{
    PUKE_WIFI_DEV_CTX devCtx = (PUKE_WIFI_DEV_CTX)CbCtx;
    BOOLEAN isConn;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(VdevId);

    if (devCtx == NULL ||
        InterlockedCompareExchange(&devCtx->ControlOpBusy, 0L, 0L) != 0L) {
        return;
    }

    KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
    isConn = devCtx->Connected;
    KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

    if (isConn && devCtx->CmdWorkItem != NULL) {
        SIZE_T nodeBytes = FIELD_OFFSET(UKE_WIFI_CMD_NODE, Payload) + 2U;
        UKE_WIFI_CMD_NODE *node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            nodeBytes,
            UKE_WIFI_POOL_TAG
        );
        if (node != NULL) {
            RtlZeroMemory(node, nodeBytes);
            node->MessageId     = UKE_WIFI_INTERNAL_AP_DEAUTH;
            node->IsTask        = TRUE;
            node->Header.PortId = devCtx->StaPortId;
            node->PayloadLen    = 2U;
            node->Payload[0]    = (UINT8)(Reason & 0xFFU);
            node->Payload[1]    = (UINT8)((Reason >> 8U) & 0xFFU);

            (VOID)UkeWifiEnqueueInternal(devCtx, node);
        }
    }
}

static void UkeWifiOnTxCompFromHw(
    void *CbCtx,
    UINT32 SwCookie,
    UINT32 ReleaseStatus
)
{
    PUKE_WIFI_DEV_CTX devCtx = (PUKE_WIFI_DEV_CTX)CbCtx;
    UNREFERENCED_PARAMETER(SwCookie);

    /* An ACKed TX completion (TQM RelReason == 0) proves live RF link with the AP */
    if (devCtx != NULL && ReleaseStatus == 0U) {
        UINT64 nowUs = UkeWpssWifiGetTimeUs(devCtx->Device);
        KIRQL oldIrql;
        InterlockedExchange64(&devCtx->LastConnectedActivityUs, (LONG64)nowUs);
        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        if (devCtx->Connected) {
            devCtx->ConnectedMissedScans = 0U;
        }
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);
    }
}

/* =========================================================================
 * Background DP/WMI Poll Thread (Active When Opened)
 * ========================================================================= */

static NTSTATUS UkeWifiDumpDiag(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ PCSTR Tag, _In_ ULONG P1, _In_ ULONG P2)
{
    UINT16 histCopy[16];
    ULONG histCnt = 0U;
    KIRQL oldIrql;

    if (DevCtx == NULL || DevCtx->Device == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    KeAcquireSpinLock(&DevCtx->CmdListLock, &oldIrql);
    histCnt = DevCtx->CmdHistCount;
    if (histCnt > 16U) {
        histCnt = 16U;
    }
    if (histCnt > 0U) {
        RtlCopyMemory(histCopy, DevCtx->CmdHist, histCnt * sizeof(UINT16));
    }
    KeReleaseSpinLock(&DevCtx->CmdListLock, oldIrql);

    return UkeWpssWifiDumpDiagLog(
        DevCtx->Device,
        Tag,
        P1,
        P2,
        (ULONG)InterlockedCompareExchange(&DevCtx->TxFramesOk, 0L, 0L),
        (ULONG)InterlockedCompareExchange(&DevCtx->TxFramesDrop, 0L, 0L),
        (ULONG)InterlockedCompareExchange(&DevCtx->RxFramesQueued, 0L, 0L),
        (ULONG)InterlockedCompareExchange(&DevCtx->RxFramesDelivered, 0L, 0L),
        (ULONG)InterlockedCompareExchange(&DevCtx->QueueFlags, 0L, 0L),
        histCopy,
        histCnt
    );
}

static VOID UkeWifiPollThreadMain(_In_ PVOID StartContext)
{
    PUKE_WIFI_POLL_START startCtx = (PUKE_WIFI_POLL_START)StartContext;
    PUKE_WIFI_DEV_CTX devCtx;
    LONG generation;
    PVOID waitObjs[3];
    PEX_TIMER activeTimer;
    PEX_TIMER sleepTimer;

    NT_ASSERT(startCtx != NULL);
    devCtx = startCtx->DevCtx;
    generation = startCtx->Generation;
    ExFreePoolWithTag(startCtx, UKE_WIFI_POOL_TAG);

    activeTimer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    sleepTimer = ExAllocateTimer(NULL, NULL, EX_TIMER_NO_WAKE);
    waitObjs[0] = &devCtx->PollStopEvent;
    waitObjs[1] = &devCtx->PollWakeEvent;
    waitObjs[2] = activeTimer;

    ULONG wdogRetries = 0;
    unsigned int empty = 0U;
    while (InterlockedCompareExchange(&devCtx->PollRunning, 0L, 0L) != 0L) {
        BOOLEAN isConnected;
        BOOLEAN retry = FALSE;
        BOOLEAN txOutstanding = FALSE;
        BOOLEAN csaPending;
        BOOLEAN controlBusy;
        LONG activity = InterlockedExchange(&devCtx->PollActivity, 0);
        KIRQL oldIrql;
        UINT32 work = 0U;

        /* Checked between work items: a timed-out stop that leaked the thread
         * reference (or a newer generation) makes this thread exit instead of
         * touching a DevCtx that the next open is reusing. */
        if (InterlockedCompareExchange(&devCtx->Removing, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->PollGeneration, 0L, 0L) != generation) {
            break;
        }

        KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
        isConnected = devCtx->Connected;
        csaPending = devCtx->CsaPending;
        KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

        controlBusy = InterlockedCompareExchange(&devCtx->ControlOpBusy, 0L, 0L) != 0L;
        if (!controlBusy) {
            /* The watchdog latch makes IsStackReady FALSE, so check the latch
             * first: still capture the one-shot WDOG diagnostic, but never poll
             * WMI/HTT against firmware that has stopped responding. */
            if (UkeWpssWifiIsWdogFired(devCtx->Device)) {
                if (wdogRetries < 3U && InterlockedCompareExchange(&devCtx->WdogDumped, 1L, 0L) == 0L) {
                    /* Only a dump that actually ran keeps the one-shot latch.
                     * A lock timeout/skip/allocation failure resets it so a
                     * later watchdog (or a later tick) can still capture the
                     * crash reason instead of losing it forever. */
                    if (!NT_SUCCESS(UkeWifiDumpDiag(devCtx, "WDOG_POLL", isConnected ? 1U : 0U,
                                                    (ULONG)InterlockedCompareExchange(&devCtx->ConnCount, 0L, 0L)))) {
                        retry = ++wdogRetries < 3U;
                        InterlockedExchange(&devCtx->WdogDumped, 0L);
                        UkeWpssWifiWriteDiag(L"WifiWdogDumpRetry", 1U);
                    }
                }
            } else {
                /* PollOnce checks readiness and consumes WMI/DP under one lock. */
                wdogRetries = 0;
                work = UkeWpssWifiPollOnce(devCtx->Device, &txOutstanding);
                retry = UkeWpssWifiNeedsPollRetry(devCtx->Device);

                /* If a pending CSA countdown expired (e.g. count=1 beacon missed), trigger switch via CmdWorkItem */
                if (isConnected && InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) == 0L) {
                    BOOLEAN triggerCsa = FALSE;
                    UINT64 nowUs = UkeWpssWifiGetTimeUs(devCtx->Device);
                    KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
                    if (devCtx->Connected && devCtx->CsaPending && !devCtx->CsaWorkQueued &&
                        devCtx->CsaTargetFreqMhz != 0U) {
                        UINT64 bi = (devCtx->ConnectedBeaconInterval != 0U) ? (UINT64)devCtx->ConnectedBeaconInterval : 100ULL;
                        UINT64 remTbtts = (devCtx->CsaCount > 1U) ? (UINT64)(devCtx->CsaCount - 1U) : 0ULL;
                        UINT64 waitUs = remTbtts * bi * 1024ULL;
                        if (nowUs >= devCtx->CsaDetectedUs && (nowUs - devCtx->CsaDetectedUs) >= waitUs) {
                            devCtx->CsaWorkQueued = TRUE;
                            triggerCsa = TRUE;
                        }
                    }
                    KeReleaseSpinLock(&devCtx->StateLock, oldIrql);
                    if (triggerCsa) {
                        UkeWifiEnqueueCsaSwitch(devCtx);
                    }
                }
            }
        }

        BOOLEAN displayOff = InterlockedCompareExchange(&devCtx->DisplayOff, 0L, 0L) != 0L;
        unsigned int delay = UkeWpssPollDelayEx(&empty, isConnected, work != 0U, activity != 0,
                                                txOutstanding, controlBusy || csaPending,
                                                retry, displayOff ? 1 : 0);
        LARGE_INTEGER timeout;
        timeout.QuadPart = -(LONGLONG)delay;
        ULONG waitCount = 2U;
        PLARGE_INTEGER waitTimeout = delay != 0U ? &timeout : NULL;
        PEX_TIMER armedTimer = NULL;
        if (delay != 0U && delay <= UKE_WPSS_POLL_ACTIVE && activeTimer != NULL) {
            (VOID)ExSetTimer(activeTimer, timeout.QuadPart, 0LL, NULL);
            waitObjs[2] = activeTimer;
            armedTimer = activeTimer;
            waitCount = 3U;
            waitTimeout = NULL;
        } else if (delay == UKE_WPSS_POLL_DISPLAY_OFF && sleepTimer != NULL) {
            EXT_SET_PARAMETERS setParams;
            ExInitializeSetTimerParameters(&setParams);
            setParams.NoWakeTolerance = 10000000LL; /* 1 s DRIPS coalescing tolerance */
            (VOID)ExSetTimer(sleepTimer, timeout.QuadPart, 0LL, &setParams);
            waitObjs[2] = sleepTimer;
            armedTimer = sleepTimer;
            waitCount = 3U;
            waitTimeout = NULL;
        }

        NTSTATUS waitStatus = KeWaitForMultipleObjects(
            waitCount,
            waitObjs,
            WaitAny,
            Executive,
            KernelMode,
            FALSE,
            waitTimeout,
            NULL
        );
        if (armedTimer != NULL) {
            (VOID)ExCancelTimer(armedTimer, NULL);
        }
        if (waitStatus == STATUS_WAIT_0) {
            /* Stop event. STATUS_TIMEOUT (0x102) is positive/success-severity
             * but means "not signaled": every non-WAIT_0 status (timeout,
             * wake event, high-res timer) correctly loops and re-polls. */
            break;
        }
    }

    if (activeTimer != NULL) {
        (VOID)ExDeleteTimer(activeTimer, TRUE, TRUE, NULL);
    }
    if (sleepTimer != NULL) {
        (VOID)ExDeleteTimer(sleepTimer, TRUE, TRUE, NULL);
    }
    UkeWpssPollDereference(devCtx->Device);
}

/* PASSIVE_LEVEL, PollLifecycleLock held. The worker never takes this mutex. */
static NTSTATUS UkeWifiStartPollThread(_In_ PUKE_WIFI_DEV_CTX DevCtx, _Out_ PULONG Refused)
{
    HANDLE threadHandle = NULL;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS status;
    PUKE_WIFI_POLL_START startCtx;

    *Refused = 0U;

    /*
     * Never start polling once a stop/release/shutdown has begun. This is the
     * final check after UkeWpssWifiBootStack returns: a boot that raced with
     * release must not (re)create the poll thread that StopPollThread just
     * fenced off. PollLeaked is included defensively: a leaked thread still
     * owns this DevCtx.
     */
    if (InterlockedCompareExchange(&DevCtx->Removing, 0L, 0L) != 0L ||
        UkeWifiCommandsQuiescing(DevCtx->Device) ||
        InterlockedCompareExchange(&DevCtx->PollLeaked, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&DevCtx->ReleaseFailed, 0L, 0L) != 0L ||
        UkeWpssWifiIsShutdownInProgress(DevCtx->Device)) {
        *Refused = 1U;
        return STATUS_DEVICE_NOT_READY;
    }

    if (InterlockedCompareExchange(&DevCtx->PollRunning, 1L, 0L) != 0L) {
        return DevCtx->PollHandle != NULL ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }

    startCtx = (PUKE_WIFI_POLL_START)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*startCtx),
        UKE_WIFI_POOL_TAG
    );
    if (startCtx == NULL) {
        InterlockedExchange(&DevCtx->PollRunning, 0L);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Surprise removal can signal without the mutex. Clear the old events
     * before the final check so a new removal signal cannot be erased. */
    KeClearEvent(&DevCtx->PollStopEvent);
    KeClearEvent(&DevCtx->PollWakeEvent);
    if (UkeWifiCommandsQuiescing(DevCtx->Device) ||
        InterlockedCompareExchange(&DevCtx->Removing, 0L, 0L) != 0L ||
        UkeWpssWifiIsShutdownInProgress(DevCtx->Device)) {
        ExFreePoolWithTag(startCtx, UKE_WIFI_POOL_TAG);
        InterlockedExchange(&DevCtx->PollRunning, 0L);
        *Refused = 2U;
        return STATUS_DEVICE_NOT_READY;
    }

    startCtx->DevCtx     = DevCtx;
    startCtx->Generation = InterlockedIncrement(&DevCtx->PollGeneration);
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);

    /* The I/O manager pins the image through return from the thread.
     * Hold framework objects used by polling until its last context access. */
    UkeWpssPollReference(DevCtx->Device);
    status = IoCreateSystemThread(
        WdfDeviceWdmGetDeviceObject(DevCtx->Device),
        &threadHandle,
        SYNCHRONIZE,
        &oa,
        NULL,
        NULL,
        UkeWifiPollThreadMain,
        startCtx
    );
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(startCtx, UKE_WIFI_POOL_TAG);
        InterlockedExchange(&DevCtx->PollRunning, 0L);
        UkeWpssPollDereference(DevCtx->Device);
        return status;
    }

    DevCtx->PollHandle = threadHandle;
    /* A live, claimable thread exists: a stop now has real work to do and
     * must not report "completed" until the KTHREAD wait succeeds. */
    InterlockedExchange(&DevCtx->PollEverStarted, 1L);
    InterlockedExchange(&DevCtx->PollStopCompleted, 0L);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWifiEnsurePollThread(_In_ PUKE_WIFI_DEV_CTX DevCtx)
{
    ULONG refused;
    (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
    NTSTATUS status = UkeWifiStartPollThread(DevCtx, &refused);
    KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
    if (refused != 0U) {
        UkeWpssWifiWriteDiag(L"WifiPollStartRefused", refused);
    }
    return status;
}

static NTSTATUS UkeWifiStopPollThread(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ ULONG TimeoutMs = UKE_WPSS_POLL_STOP_TIMEOUT_MS
)
{
    HANDLE threadHandle;
    LARGE_INTEGER timeout;
    NTSTATUS waitStatus;

    (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&DevCtx->Removing, 1L);
    InterlockedExchange(&DevCtx->PollRunning, 0L);
    KeSetEvent(&DevCtx->PollStopEvent, IO_NO_INCREMENT, FALSE);

    /* Claim once. A second stop must fail closed while the owner is joining,
     * even if the first stop hasn't yet had time to latch a timeout. */
    threadHandle = DevCtx->PollHandle;
    DevCtx->PollHandle = NULL;
    if (threadHandle == NULL) {
        BOOLEAN stopped = !DevCtx->PollLeaked &&
            (DevCtx->PollStopCompleted || !DevCtx->PollEverStarted);
        KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
        return stopped ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
    }
    KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);

    if (TimeoutMs == 0U) {
        TimeoutMs = UKE_WPSS_POLL_STOP_TIMEOUT_MS;
    }
    timeout.QuadPart = -((LONGLONG)TimeoutMs * 10000LL);
    waitStatus = ZwWaitForSingleObject(threadHandle, FALSE, &timeout);
    if (waitStatus != STATUS_SUCCESS) {
        /* Restore ownership for a later ReleaseHardware join. The leaked
         * latch keeps all starts blocked until that join succeeds. */
        (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
        NT_ASSERT(DevCtx->PollHandle == NULL);
        InterlockedExchange(&DevCtx->PollLeaked, 1L);
        DevCtx->PollHandle = threadHandle;
        KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
        UkeWpssWifiWriteDiag(L"WifiStopPollTo", 1U);
        UkeWpssWifiWriteDiag(L"WifiStopPollStatus", (ULONG)waitStatus);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_STOP_POLL_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }
    NT_VERIFY(ZwClose(threadHandle) == STATUS_SUCCESS);
    (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&DevCtx->PollLeaked, 0L);
    InterlockedExchange(&DevCtx->PollStopCompleted, 1L);
    KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
    return STATUS_SUCCESS;
}

/* =========================================================================
 * WDI Task & Property Execution (PASSIVE_LEVEL WorkItem)
 * ========================================================================= */

static NTSTATUS UkeWifiBootStack(_In_ PUKE_WIFI_DEV_CTX DevCtx, ULONG Attempt)
{
    NTSTATUS status;

    /* A WDI close leaves Removing set. Re-arm only a cleanly stopped
     * generation. Never hold the mutex across firmware or WDI calls. */
    (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
    BOOLEAN canStart = !UkeWifiCommandsQuiescing(DevCtx->Device) &&
        !DevCtx->ReleaseFailed && !DevCtx->PollLeaked &&
        (DevCtx->PollStopCompleted || !DevCtx->PollEverStarted);
    if (canStart) {
        InterlockedExchange(&DevCtx->Removing, 0L);
    }
    KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
    if (!canStart || UkeWifiCommandsQuiescing(DevCtx->Device) ||
        InterlockedCompareExchange(&DevCtx->Removing, 0L, 0L) != 0L) {
        UkeWpssWifiWriteDiag(L"WifiBootQuiesced", 1U);
        return STATUS_DEVICE_NOT_READY;
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    status = UkeWpssWifiBootStack(DevCtx->Device);
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    if (NT_SUCCESS(status)) {
        /*
         * The boot may have completed while a close/release/F2B shutdown was
         * starting. A successful UkeWpssWifiBootStack is not enough: if the
         * stop gate or the F2B flag is now set, fail the boot WITHOUT reading
         * WmiCtx/GetPermanentMac, without publishing Ready and without
         * starting the poll thread. This is what stops an in-flight BootStack
         * from resurrecting polling after StopPollThread ran.
         */
        if (InterlockedCompareExchange(&DevCtx->Removing, 0L, 0L) != 0L ||
            UkeWifiCommandsQuiescing(DevCtx->Device) ||
            UkeWpssWifiIsShutdownInProgress(DevCtx->Device)) {
            UkeWpssWifiWriteDiag(L"WifiBootAborted", 1U);
            return STATUS_DEVICE_NOT_READY;
        }

        UkeWpssWifiGetPermanentMac(DevCtx->Device, DevCtx->PermanentMac);
        NETADAPTER adapter = UkeWifiReferenceAdapter(DevCtx);
        if (adapter != NULL) {
            NET_ADAPTER_LINK_LAYER_ADDRESS macAddr;
            NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&macAddr, 6U, DevCtx->PermanentMac);
            NetAdapterSetCurrentLinkLayerAddress(adapter, &macAddr);
            WdfObjectDereference(adapter);
        }
        status = UkeWifiEnsurePollThread(DevCtx);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = UkeWpssWifiPublishReady(DevCtx->Device, Attempt);
        if (!NT_SUCCESS(status)) {
            NTSTATUS stopStatus = UkeWifiStopPollThread(DevCtx);
            UkeWpssWifiWriteDiag(L"WifiBootPollStopStatus", (ULONG)stopStatus);
            return status;
        }
        UkeWifiSignalPoll(DevCtx->Device);
        UkeWifiPublishResumeLink(DevCtx);
        UkeWifiIndicateRadioStatus(DevCtx);
        UkeWifiDumpDiag(DevCtx, "BOOT_OK", Attempt, DevCtx->AdapterGeneration);
        return STATUS_SUCCESS;
    }

    return status;
}

static BOOLEAN UkeWifiEnsureStackBooted(_In_ PUKE_WIFI_DEV_CTX DevCtx)
{
    ULONG attempt;
    NTSTATUS status;
    if (!UkeWpssClaimBoot(DevCtx->Device, &attempt)) {
        /* Only the owner of the boot generation may start a worker. */
        if (!UkeWpssWifiIsStackReady(DevCtx->Device)) {
            return FALSE;
        }
        (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
        BOOLEAN running = DevCtx->PollHandle != NULL && DevCtx->PollRunning &&
            !DevCtx->Removing && !UkeWifiCommandsQuiescing(DevCtx->Device) &&
            !UkeWpssWifiIsShutdownInProgress(DevCtx->Device);
        KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
        return running;
    }
    BOOLEAN resume = DevCtx->ResumeBootNeeded != 0L;
    status = UkeWifiBootStack(DevCtx, attempt);
    if (resume) {
        UkeWpssWifiWriteDiag(L"WifiD0ResumeStatus", (ULONG)status);
    }
    UkeWpssWifiWriteDiag(L"WifiStartResult", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        UkeWpssQuiesce(DevCtx->Device, status, FALSE);
        /* A racing D0 exit/removal owns cleanup after the worker is idle. */
        (VOID)KeWaitForSingleObject(&DevCtx->PollLifecycleLock, Executive, KernelMode, FALSE, NULL);
        BOOLEAN stopped = !DevCtx->PollLeaked &&
            (DevCtx->PollStopCompleted || !DevCtx->PollEverStarted);
        KeReleaseMutex(&DevCtx->PollLifecycleLock, FALSE);
        if (stopped && !DevCtx->Suspending && !DevCtx->D0Suspended && !DevCtx->Releasing) {
            NTSTATUS rollback = UkeWpssWifiShutdownStackEx(DevCtx->Device, UKE_WPSS_D0EXIT_SHUTDOWN_BUDGET_MS);
            UkeWpssWifiWriteDiag(L"WifiStartRollback", (ULONG)rollback);
            if (resume && rollback == STATUS_SUCCESS &&
                (status == STATUS_DEVICE_HARDWARE_ERROR || status == STATUS_DEVICE_POWER_FAILURE)) {
                UkeWpssReportResumeFailure(DevCtx->Device, attempt, status);
            }
        }
    }
    return NT_SUCCESS(status);
}

static VOID UkeWifiHandleTaskOpen(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    NDIS_STATUS wdiStatus = UkeWifiEnsureStackBooted(DevCtx) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;

    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_OPEN_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        wdiStatus
    );
}

static VOID UkeWifiHandleTaskClose(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    KIRQL oldIrql;
    NTSTATUS stopStatus;

    /* Lock-free close-path breadcrumbs: identify the exact hang site next time. */
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CLOSE_ENTER);

    stopStatus = UkeWifiStopPollThread(DevCtx);
    UkeWifiDiscardPendingLoss(DevCtx);

    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
    DevCtx->Connected = FALSE;
    DevCtx->PtkInstalled = 0U;
    DevCtx->GtkInstalled = 0U;
    DevCtx->IgtkInstalled = 0U;
    DevCtx->ConnectedMissedScans = 0U;
    DevCtx->CsaPending = FALSE;
    DevCtx->CsaWorkQueued = FALSE;
    DevCtx->CsaTargetFreqMhz = 0U;
    DevCtx->CsaCount = 0U;
    DevCtx->InstalledHwEncType = UKE_DP_TX_ENC_NO_CIPHER;
    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

    UkeWifiUpdateAdapterLinkState(DevCtx, FALSE, 0ULL);

    if (stopStatus != STATUS_SUCCESS) {
        /* Fail-safe: the poll thread is not proven stopped, so never run the
         * stack shutdown that would free/unmap memory it may still touch.
         * Fail the close instead; release handles the rest (or fails). */
        UkeWpssWifiWriteDiag(L"WifiCloseStopFail", (ULONG)stopStatus);
        UkeWifiSendEmptyTaskComplete(
            DevCtx->Device,
            WDI_INDICATION_CLOSE_COMPLETE,
            Node->Header.PortId,
            Node->Header.TransactionId,
            NDIS_STATUS_FAILURE
        );
        return;
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CLOSE_PRE_SHUTDOWN);
    stopStatus = UkeWpssWifiShutdownStack(DevCtx->Device);
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CLOSE_POST_SHUTDOWN);
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_CLOSE_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        NT_SUCCESS(stopStatus) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE
    );
}

static VOID UkeWifiHandleTaskCreatePort(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    TLV_CONTEXT tlvCtx;
    WDI_TASK_CREATE_PORT_PARAMETERS reqParams;
    WDI_INDICATION_CREATE_PORT_COMPLETE_PARAMETERS respParams;
    ULONG bufLen = 0U;
    UINT8 *buf = NULL;
    NDIS_STATUS ndisStatus;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    if (Node->PayloadLen > 0U) {
        (VOID)ParseWdiTaskCreatePortToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &reqParams);
    }

    if (!UkeWpssWifiIsStackReady(DevCtx->Device)) {
        UkeWifiSendEmptyTaskComplete(DevCtx->Device, WDI_INDICATION_CREATE_PORT_COMPLETE,
            Node->Header.PortId, Node->Header.TransactionId, NDIS_STATUS_FAILURE);
        return;
    }
    UkeWpssWifiGetPermanentMac(DevCtx->Device, DevCtx->PermanentMac);
    DevCtx->PortCreated = TRUE;
    DevCtx->StaPortId   = 0U;

    RtlCopyMemory(respParams.PortAttributes.MacAddress.Address, DevCtx->PermanentMac, 6U);
    respParams.PortAttributes.PortNumber = DevCtx->StaPortId;

    ndisStatus = GenerateWdiIndicationCreatePortCompleteFromIhv(
        &respParams,
        (ULONG)sizeof(WDI_MESSAGE_HEADER),
        &tlvCtx,
        &bufLen,
        &buf
    );
    if (ndisStatus == NDIS_STATUS_SUCCESS && buf != NULL) {
        UkeWifiSendRawIndication(
            DevCtx->Device,
            WDI_INDICATION_CREATE_PORT_COMPLETE,
            Node->Header.PortId,
            Node->Header.TransactionId,
            NDIS_STATUS_SUCCESS,
            buf,
            bufLen
        );
        FreeGenerated(buf);
    } else {
        UkeWifiSendEmptyTaskComplete(
            DevCtx->Device,
            WDI_INDICATION_CREATE_PORT_COMPLETE,
            Node->Header.PortId,
            Node->Header.TransactionId,
            NDIS_STATUS_FAILURE
        );
    }
}

static VOID UkeWifiHandleTaskDeletePort(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    UkeWifiDiscardPendingLoss(DevCtx);
    DevCtx->PortCreated = FALSE;
    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_DELETE_PORT_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        NDIS_STATUS_SUCCESS
    );
}

/* The StateLock winner owns both the peer teardown and the sole notification.
 * Keep per-port settings across a peer transition. The WDI disassociation
 * indication must precede DISCONNECT_COMPLETE even for host-initiated loss. */
static NDIS_STATUS UkeWifiDisconnectIfConnected(
    PUKE_WIFI_DEV_CTX DevCtx,
    UINT16 ReasonCode,
    WDI_ASSOC_STATUS Reason = WDI_ASSOC_STATUS_DISASSOCIATED_BY_HOST)
{
    UKE_WIFI_LOST_LINK lost;
    UkeWifiClearConnectionState(DevCtx, &lost);
    if (!lost.Connected) {
        return NDIS_STATUS_SUCCESS;
    }

    InterlockedIncrement(&DevCtx->DisconnectCount);
    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    UINT32 rc = UKE_WMI_ERR_NOT_READY;
    if (UkeWpssWifiLock(DevCtx->Device) == STATUS_SUCCESS) {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        rc = UkeWmiDisconnectSta(wmi, 0U, lost.Bssid, ReasonCode);
        UkeWpssWifiUnlock(DevCtx->Device);
    }
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);
    UkeWpssRecord(DevCtx->Device, UkeLogDisconnect, (ULONG)Reason, rc);
    if (DevCtx->Releasing || DevCtx->D0Suspended) {
        return NDIS_STATUS_REQUEST_ABORTED;
    }
    UkeWifiUpdateAdapterLinkState(DevCtx, FALSE, 0ULL);
    NDIS_STATUS status = UkeWifiIndicateDisassociation(DevCtx, lost.PortId, lost.Bssid, Reason);
    return rc == UKE_WMI_OK ? status : NDIS_STATUS_FAILURE;
}

static VOID UkeWifiHandleTaskDot11Reset(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    KIRQL oldIrql;

    NDIS_STATUS result = UkeWifiDisconnectIfConnected(DevCtx, 3U); /* DEAUTH_LEAVING */

    if (DevCtx->RxRing != NULL) {
        KeAcquireSpinLock(&DevCtx->RxRingLock, &oldIrql);
        UkeWifiRxRingReset(DevCtx->RxRing);
        KeReleaseSpinLock(&DevCtx->RxRingLock, oldIrql);
    }

    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_DOT11_RESET_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        result
    );
}

static VOID UkeWifiHandleTaskSetRadioState(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    TLV_CONTEXT tlvCtx;
    WDI_SET_RADIO_STATE_PARAMETERS reqParams;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    if (Node->PayloadLen > 0U &&
        ParseWdiTaskSetRadioStateToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &reqParams) == NDIS_STATUS_SUCCESS) {
        DevCtx->SoftwareRadioOn = (reqParams.SoftwareRadioState != 0U) ? TRUE : FALSE;
        if (!DevCtx->SoftwareRadioOn) {
            UkeWifiDisconnectIfConnected(DevCtx, 3U);
        }
    }

    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_SET_RADIO_STATE_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        NDIS_STATUS_SUCCESS
    );
    UkeWifiIndicateRadioStatus(DevCtx);
}

static VOID UkeWifiHandleTaskScan(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    NDIS_STATUS wdiStatus = NDIS_STATUS_SUCCESS;
    UINT32 wmiErr = UKE_WMI_OK;
    LONG scanNum = InterlockedIncrement(&DevCtx->ScanCount);
    BOOLEAN isFullScan = TRUE;
    UINT32 scanGen = 0U;
    KIRQL oldIrql;

    UkeWpssWifiWriteDiag(L"WifiScanCount", (ULONG)scanNum);

    if (!DevCtx->SoftwareRadioOn || !UkeWpssWifiIsStackReady(DevCtx->Device)) {
        UkeWpssWifiWriteDiag(L"WifiLastScanErr", 0xE002U);
        wdiStatus = NDIS_STATUS_MEDIA_DISCONNECTED;
        goto complete;
    }

    if (Node->PayloadLen > 0U) {
        TLV_CONTEXT tlvCtx;
        WDI_SCAN_PARAMETERS scanParams;
        UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
        if (ParseWdiTaskScanToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &scanParams) == NDIS_STATUS_SUCCESS) {
            if (scanParams.Optional.BandChannelList_IsPresent &&
                scanParams.BandChannelList.ElementCount == 1U &&
                scanParams.BandChannelList.pElements != NULL &&
                scanParams.BandChannelList.pElements[0].ChannelList.ElementCount > 0U &&
                scanParams.BandChannelList.pElements[0].ChannelList.ElementCount < 6U) {
                isFullScan = FALSE;
            }
        }
    }

    if (DevCtx->BssCache != NULL) {
        KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
        if (isFullScan) {
            scanGen = UkeWifiBssCacheBeginFullScan(DevCtx->BssCache);
        } else {
            scanGen = DevCtx->BssCache->ScanGen;
        }
        KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
        wmiErr = UKE_WMI_ERR_NOT_READY;
        UkeWpssWifiWriteDiag(L"WifiScanLockTo", 1U);
    } else {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
            wmiErr = UkeWmiRunScan(wmi, NULL, 0U, 0U, UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS);
        } else {
            wmiErr = UKE_WMI_ERR_NOT_READY;
        }
        UkeWpssWifiUnlock(DevCtx->Device);
    }
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    UkeWpssWifiWriteDiag(L"WifiLastScanErr", wmiErr);
    if (wmiErr == UKE_WMI_OK || wmiErr == UKE_WMI_ERR_SCAN_TIMEOUT) {
        UINT64 nowUs = UkeWpssWifiGetTimeUs(DevCtx->Device);
        UINT64 lastActUs = (UINT64)InterlockedCompareExchange64(&DevCtx->LastConnectedActivityUs, 0LL, 0LL);
        BOOLEAN isConn = FALSE;
        BOOLEAN protValid = FALSE;
        BOOLEAN connSeenInScan = FALSE;
        BOOLEAN triggerOutOfRange = FALSE;
        UINT8 connBssid[6];
        UINT32 connFreq = 0U;
        INT32 connRssi = -75;
        UINT32 connLinkKbps = UKE_WIFI_DEF_LINK_SPEED_KBPS;

        RtlZeroMemory(connBssid, sizeof(connBssid));
        KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
        isConn = DevCtx->Connected;
        if (isConn) {
            RtlCopyMemory(connBssid, DevCtx->ConnectedBssid, 6U);
            connFreq     = DevCtx->ConnectedFreqMhz;
            connRssi     = DevCtx->ConnectedRssi;
            connLinkKbps = DevCtx->ConnectedLinkSpeedKbps;
            if (nowUs >= lastActUs && (nowUs - lastActUs) <= UKE_WIFI_CONN_PROTECT_US) {
                protValid = TRUE;
            }
        }
        KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

        if (DevCtx->BssCache != NULL) {
            UINT32 i;
            UINT32 evicted;
            UINT32 fresh = 0U;
            KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
            if (isFullScan && wmiErr == UKE_WMI_OK) {
                for (i = 0U; i < DevCtx->BssCache->Count && i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
                    const UKE_WIFI_BSS_ENTRY *e = &DevCtx->BssCache->Entries[i];
                    if (!e->Valid || e->LastScanGen != scanGen) {
                        continue;
                    }
                    ++fresh;
                    if (isConn && RtlEqualMemory(e->Bssid, connBssid, 6U)) {
                        connSeenInScan = TRUE;
                        connRssi = e->RssiDbm;
                    }
                }
            }
            evicted = UkeWifiBssCachePruneStale(
                DevCtx->BssCache,
                nowUs,
                UKE_WIFI_BSS_DEFAULT_TTL_US,
                (isFullScan && wmiErr == UKE_WMI_OK) ? 1U : 0U,
                UKE_WIFI_BSS_MAX_MISSED_SCANS,
                protValid ? connBssid : NULL
            );
            KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
            if (isFullScan && wmiErr == UKE_WMI_OK) {
                UkeWpssWifiWriteDiag(L"WifiFreshGeneration", scanGen);
                UkeWpssWifiWriteDiag(L"WifiFreshBss", fresh);
                UkeWpssWifiWriteDiag(L"WifiFreshScan", (ULONG)scanNum);
            }
            UkeWpssWifiWriteDiag(L"WifiBssEvicted", evicted);
        }

        /* On a completed full scan, indicate ONLY APs actually heard in this scan
         * so departed SSIDs are never refreshed as full-bar entries in Windows! */
        if (isFullScan && wmiErr == UKE_WMI_OK) {
            UkeWifiIndicateBssCacheEx(DevCtx, Node->Header.PortId, TRUE, scanGen);
        } else {
            UkeWifiIndicateBssCache(DevCtx, Node->Header.PortId);
        }

        /* Connected AP real-time signal refresh & DFS-safe software out-of-range fallback.
         * Primary disconnect path is FW HW events (WMI_ROAM_EVENTID BMISS 10+20 beacons &
         * WMI_PEER_STA_KICKOUT_EVENTID); software fallback requires >= 4 missed full scans
         * (>= 5 on 5 GHz DFS passive channels 52..144) AND >= 50 s zero RX/TX/beacon activity. */
        if (isConn && isFullScan && wmiErr == UKE_WMI_OK) {
            if (connSeenInScan) {
                KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                if (DevCtx->Connected) {
                    DevCtx->ConnectedRssi        = connRssi;
                    DevCtx->ConnectedMissedScans = 0U;
                }
                KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                UkeWifiIndicateLinkState(DevCtx, Node->Header.PortId, connBssid, connLinkKbps, connRssi);
            } else {
                UINT32 missMax = 0U;
                UINT64 freshActUs = (UINT64)InterlockedCompareExchange64(&DevCtx->LastConnectedActivityUs, 0LL, 0LL);
                KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                if (DevCtx->Connected) {
                    if (UkeWifiEvalConnectedScanMiss(
                            connFreq,
                            0U,
                            nowUs,
                            freshActUs,
                            &DevCtx->ConnectedMissedScans,
                            &DevCtx->ConnectedMissedScansMax) != 0) {
                        triggerOutOfRange = TRUE;
                    }
                    missMax = DevCtx->ConnectedMissedScansMax;
                }
                KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                if (missMax > 0U) {
                    UkeWpssWifiWriteDiag(L"WifiConnMissMax", missMax);
                }
            }
        }

        if (triggerOutOfRange) {
            UkeWifiDisconnectIfConnected(DevCtx, 3U, WDI_ASSOC_STATUS_UNREACHABLE);
            if (DevCtx->BssCache != NULL) {
                KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
                (VOID)UkeWifiBssCachePruneStale(DevCtx->BssCache, nowUs, 0ULL, 1U, 1U, NULL);
                KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
            }
        }

        wdiStatus = NDIS_STATUS_SUCCESS;
    } else {
        wdiStatus = wmiErr == UKE_WMI_ERR_SCAN_QUIESCED ? NDIS_STATUS_REQUEST_ABORTED : NDIS_STATUS_FAILURE;
    }

complete:
    UkeWpssRecord(DevCtx->Device, UkeLogScan, scanGen, (ULONG)wdiStatus);
    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_SCAN_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        wdiStatus
    );
}

static UINT32 UkeWifiRunSaeConnect(
    _In_ PUKE_WIFI_DEV_CTX DevCtx,
    _In_ WDI_PORT_ID PortId,
    _Inout_ UKE_WMI_STA_CONNECT_PARAMS *ConnParams,
    _Out_ UKE_WMI_STA_CONNECT_RESULT *ConnRes,
    _Out_ WDI_ASSOC_STATUS *OutAssocStatus
)
{
    UINT32 startPhy = 0U;
    UINT32 startCenter1 = 0U;
    UINT32 wmiErr = UKE_WMI_ERR_NOT_READY;
    BOOLEAN vdevStarted = FALSE;
    BOOLEAN usedH2e = FALSE;
    BOOLEAN saeSucceeded = FALSE;
    BOOLEAN osFailed = FALSE;
    UKE_WIFI_SAE_INBOX *localInbox = NULL;
    UKE_WMI_RX_AUTH_FRAME *rxAuth = NULL;
    UINT8 *saePayload = NULL;
    KIRQL oldIrql;
    UINT32 round;

    *OutAssocStatus = WDI_ASSOC_STATUS_FAILURE;

    if (DevCtx->SaeInbox == NULL) {
        return UKE_WMI_ERR_NOT_READY;
    }

    localInbox = (UKE_WIFI_SAE_INBOX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*localInbox), UKE_WIFI_POOL_TAG);
    rxAuth     = (UKE_WMI_RX_AUTH_FRAME *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*rxAuth), UKE_WIFI_POOL_TAG);
    saePayload = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, UKE_WMI_SAE_MAX_AUTH_BODY, UKE_WIFI_POOL_TAG);
    if (localInbox == NULL || rxAuth == NULL || saePayload == NULL) {
        if (localInbox != NULL) { ExFreePoolWithTag(localInbox, UKE_WIFI_POOL_TAG); }
        if (rxAuth != NULL)     { ExFreePoolWithTag(rxAuth, UKE_WIFI_POOL_TAG); }
        if (saePayload != NULL) { ExFreePoolWithTag(saePayload, UKE_WIFI_POOL_TAG); }
        return UKE_WMI_ERR_NOT_READY;
    }

    /* 1. Prepare AP peer and STA VDEV on target channel */
    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
        wmiErr = UKE_WMI_ERR_NOT_READY;
        UkeWpssWifiWriteDiag(L"WifiConnLockTo", 1U);
    } else {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
            wmiErr = UkeWmiStaPrepareChannel(wmi, ConnParams, &startPhy, &startCenter1, ConnRes);
            if (wmiErr == UKE_WMI_OK) {
                vdevStarted = TRUE;
            }
        }
        UkeWpssWifiUnlock(DevCtx->Device);
    }
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    if (wmiErr != UKE_WMI_OK) {
        goto done;
    }

    /* 2. Arm SAE inbox and request initial Commit parameters from Windows */
    KeAcquireSpinLock(&DevCtx->SaeLock, &oldIrql);
    RtlZeroMemory(DevCtx->SaeInbox, sizeof(*DevCtx->SaeInbox));
    KeClearEvent(&DevCtx->SaeParamsEvent);
    KeReleaseSpinLock(&DevCtx->SaeLock, oldIrql);
    InterlockedExchange(&DevCtx->SaeActive, 1L);

    UkeWifiIndicateSaeParamsNeeded(
        DevCtx,
        PortId,
        ConnParams->Bssid,
        WDI_SAE_INDICATION_TYPE_COMMIT_REQUEST_PARAMS_NEEDED,
        NULL,
        0U,
        FALSE,
        WDI_SAE_STATUS_SUCCESS
    );

    /* 3. Drive Commit (HnP/H2E + Anti-Clogging retry) & Confirm exchange with OS */
    for (round = 0U; round < UKE_WIFI_SAE_MAX_ROUNDS; ++round) {
        LARGE_INTEGER saeTimeout;
        NTSTATUS waitStatus;
        BOOLEAN gotInbox = FALSE;

        if (InterlockedCompareExchange(&DevCtx->TaskAbortRequested, 0L, 0L) != 0L ||
            UkeWifiCommandsQuiescing(DevCtx->Device)) {
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
            *OutAssocStatus = WDI_ASSOC_STATUS_ABORTED;
            break;
        }

        saeTimeout.QuadPart = -((LONGLONG)UKE_WIFI_SAE_OS_WAIT_MS * 10000LL);
        waitStatus = KeWaitForSingleObject(&DevCtx->SaeParamsEvent, Executive, KernelMode, FALSE, &saeTimeout);
        if (waitStatus != STATUS_SUCCESS) {
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
            *OutAssocStatus = WDI_ASSOC_STATUS_AUTH_EXCHANGE_FAILURE;
            break;
        }

        if (InterlockedCompareExchange(&DevCtx->TaskAbortRequested, 0L, 0L) != 0L ||
            UkeWifiCommandsQuiescing(DevCtx->Device)) {
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
            *OutAssocStatus = WDI_ASSOC_STATUS_ABORTED;
            break;
        }

        KeAcquireSpinLock(&DevCtx->SaeLock, &oldIrql);
        if (DevCtx->SaeInbox->Valid) {
            *localInbox = *DevCtx->SaeInbox;
            DevCtx->SaeInbox->Valid = FALSE;
            gotInbox = TRUE;
        }
        KeReleaseSpinLock(&DevCtx->SaeLock, oldIrql);

        if (!gotInbox) {
            continue;
        }

        if (localInbox->RequestType == WDI_SAE_REQUEST_TYPE_SUCCESS) {
            saeSucceeded = TRUE;
            wmiErr = UKE_WMI_OK;
            break;
        }
        if (localInbox->RequestType == WDI_SAE_REQUEST_TYPE_FAILURE) {
            osFailed = TRUE;
            wmiErr = UKE_WMI_ERR_AUTH_REJECTED;
            *OutAssocStatus = WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER;
            break;
        }

        if (localInbox->RequestType == WDI_SAE_REQUEST_TYPE_COMMIT_PARAMS ||
            localInbox->RequestType == WDI_SAE_REQUEST_TYPE_COMMIT_H2E_PARAMS) {
            UINT8 isH2e = (localInbox->RequestType == WDI_SAE_REQUEST_TYPE_COMMIT_H2E_PARAMS) ? 1U : 0U;
            UINT16 txStatus = (localInbox->CommitStatusCode != 0U)
                ? localInbox->CommitStatusCode
                : (isH2e != 0U ? UKE_WMI_AUTH_STATUS_SAE_H2E : UKE_WMI_AUTH_STATUS_SUCCESS);
            UINT32 payLen = 0U;
            UINT32 attempt;

            if (isH2e != 0U) {
                usedH2e = TRUE;
            }
            if (!UkeWmiBuildSaeCommitPayload(
                    isH2e,
                    localInbox->FiniteCyclicGroup,
                    localInbox->Scalar, localInbox->ScalarLen,
                    localInbox->Element, localInbox->ElementLen,
                    localInbox->AntiClogging, localInbox->AntiCloggingLen,
                    localInbox->RejectedGroups, localInbox->RejectedGroupsLen,
                    saePayload, UKE_WMI_SAE_MAX_AUTH_BODY, &payLen)) {
                wmiErr = UKE_WMI_ERR_PKT_TOO_LARGE;
                *OutAssocStatus = WDI_ASSOC_STATUS_AUTH_EXCHANGE_FAILURE;
                break;
            }

            ConnRes->ConnectStep = 4U;
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
            for (attempt = 0U; attempt < 2U; ++attempt) {
                InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
                UkeWifiSignalPoll(DevCtx->Device);
                if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
                    wmiErr = UKE_WMI_ERR_NOT_READY;
                } else {
                    UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
                    if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
                        wmiErr = UkeWmiStaExchangeAuthFrame(
                            wmi, ConnParams->VdevId, ConnParams->ChanFreqMhz, ConnParams->Bssid,
                            UKE_WMI_AUTH_ALGO_SAE, 1U, txStatus,
                            saePayload, payLen, 1U, 1500U, rxAuth
                        );
                    } else {
                        wmiErr = UKE_WMI_ERR_NOT_READY;
                    }
                    UkeWpssWifiUnlock(DevCtx->Device);
                }
                InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
                UkeWifiSignalPoll(DevCtx->Device);

                if (wmiErr == UKE_WMI_OK || wmiErr != UKE_WMI_ERR_AUTH_TIMEOUT) {
                    break;
                }
            }

            if (wmiErr != UKE_WMI_OK) {
                *OutAssocStatus = WDI_ASSOC_STATUS_NO_AUTH_RESPONSE;
                break;
            }

            ConnRes->AuthStatus = rxAuth->StatusCode;
            UkeWifiIndicateSaeParamsNeeded(
                DevCtx,
                PortId,
                ConnParams->Bssid,
                WDI_SAE_INDICATION_TYPE_COMMIT_FRAME,
                rxAuth->Body,
                rxAuth->BodyLen,
                FALSE,
                WDI_SAE_STATUS_SUCCESS
            );
        } else if (localInbox->RequestType == WDI_SAE_REQUEST_TYPE_CONFIRM_PARAMS) {
            UINT32 payLen = 0U;
            UINT32 attempt;

            if (!UkeWmiBuildSaeConfirmPayload(
                    localInbox->SendConfirm,
                    localInbox->Confirm, localInbox->ConfirmLen,
                    saePayload, UKE_WMI_SAE_MAX_AUTH_BODY, &payLen)) {
                wmiErr = UKE_WMI_ERR_PKT_TOO_LARGE;
                *OutAssocStatus = WDI_ASSOC_STATUS_AUTH_EXCHANGE_FAILURE;
                break;
            }

            ConnRes->ConnectStep = 5U;
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
            for (attempt = 0U; attempt < 2U; ++attempt) {
                InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
                UkeWifiSignalPoll(DevCtx->Device);
                if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
                    wmiErr = UKE_WMI_ERR_NOT_READY;
                } else {
                    UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
                    if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
                        wmiErr = UkeWmiStaExchangeAuthFrame(
                            wmi, ConnParams->VdevId, ConnParams->ChanFreqMhz, ConnParams->Bssid,
                            UKE_WMI_AUTH_ALGO_SAE, 2U, UKE_WMI_AUTH_STATUS_SUCCESS,
                            saePayload, payLen, 2U, 1500U, rxAuth
                        );
                    } else {
                        wmiErr = UKE_WMI_ERR_NOT_READY;
                    }
                    UkeWpssWifiUnlock(DevCtx->Device);
                }
                InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
                UkeWifiSignalPoll(DevCtx->Device);

                if (wmiErr == UKE_WMI_OK || wmiErr != UKE_WMI_ERR_AUTH_TIMEOUT) {
                    break;
                }
            }

            if (wmiErr != UKE_WMI_OK) {
                *OutAssocStatus = WDI_ASSOC_STATUS_NO_AUTH_RESPONSE;
                break;
            }

            ConnRes->AuthStatus = rxAuth->StatusCode;
            UkeWifiIndicateSaeParamsNeeded(
                DevCtx,
                PortId,
                ConnParams->Bssid,
                WDI_SAE_INDICATION_TYPE_CONFIRM_FRAME,
                rxAuth->Body,
                rxAuth->BodyLen,
                FALSE,
                WDI_SAE_STATUS_SUCCESS
            );
        }
    }

    InterlockedExchange(&DevCtx->SaeActive, 0L);

    if (!saeSucceeded) {
        if (!osFailed) {
            UkeWifiIndicateSaeParamsNeeded(
                DevCtx,
                PortId,
                ConnParams->Bssid,
                WDI_SAE_INDICATION_TYPE_ERROR,
                NULL,
                0U,
                TRUE,
                WDI_SAE_STATUS_FAILURE
            );
        }
        if (wmiErr == UKE_WMI_OK) {
            wmiErr = UKE_WMI_ERR_AUTH_TIMEOUT;
        }
        goto fail_cleanup;
    }

    /* 4. Append RSNXE H2E IE if H2E was used, then complete Assoc + PEER_ASSOC + VDEV_UP */
    if (usedH2e && (UINT32)ConnParams->ExtraIeLen + 3U <= sizeof(ConnParams->ExtraIes)) {
        UINT32 rsnxeLen = 0U;
        if (UkeWifiBuildRsnxeH2eIe(
                ConnParams->ExtraIes + ConnParams->ExtraIeLen,
                (UINT32)sizeof(ConnParams->ExtraIes) - (UINT32)ConnParams->ExtraIeLen,
                &rsnxeLen)) {
            ConnParams->ExtraIeLen = (UINT16)(ConnParams->ExtraIeLen + rsnxeLen);
        }
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
        wmiErr = UKE_WMI_ERR_NOT_READY;
        UkeWpssWifiWriteDiag(L"WifiConnLockTo", 1U);
    } else {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
            wmiErr = UkeWmiStaAssocAndUp(wmi, ConnParams, startPhy, startCenter1, ConnRes);
        } else {
            wmiErr = UKE_WMI_ERR_NOT_READY;
        }
        UkeWpssWifiUnlock(DevCtx->Device);
    }
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);
    vdevStarted = FALSE; /* UkeWmiStaAssocAndUp cleans up on error */
    goto done;

fail_cleanup:
    if (vdevStarted) {
        InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
        UkeWifiSignalPoll(DevCtx->Device);
        if (UkeWpssWifiLock(DevCtx->Device) == STATUS_SUCCESS) {
            UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
            if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
                UkeWmiStaCleanupFailedConnect(wmi, ConnParams->VdevId, ConnParams->Bssid, 1U);
            }
            UkeWpssWifiUnlock(DevCtx->Device);
        }
        InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
        UkeWifiSignalPoll(DevCtx->Device);
    }

done:
    if (localInbox != NULL) { ExFreePoolWithTag(localInbox, UKE_WIFI_POOL_TAG); }
    if (rxAuth != NULL)     { ExFreePoolWithTag(rxAuth, UKE_WIFI_POOL_TAG); }
    if (saePayload != NULL) { ExFreePoolWithTag(saePayload, UKE_WIFI_POOL_TAG); }
    return wmiErr;
}

static VOID UkeWifiHandleTaskConnect(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    TLV_CONTEXT tlvCtx;
    WDI_TASK_CONNECT_PARAMETERS reqParams;
    NDIS_STATUS parseStatus;
    const UINT8 *targetSsid = NULL;
    UINT32 targetSsidLen = 0U;
    UINT8 allowedBssids[8][6];
    UINT32 allowedCount = 0U;
    UKE_WIFI_BSS_ENTRY *targetBss = (UKE_WIFI_BSS_ENTRY *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_BSS_ENTRY),
        UKE_WIFI_POOL_TAG
    );
    BOOLEAN foundBss = FALSE;
    KIRQL oldIrql;
    WDI_AUTH_ALGORITHM selAuth = WDI_AUTH_ALGO_80211_OPEN;
    WDI_CIPHER_ALGORITHM selUnicast = WDI_CIPHER_ALGO_NONE;
    WDI_CIPHER_ALGORITHM selMulticast = WDI_CIPHER_ALGO_NONE;
    WDI_CIPHER_ALGORITHM selMgmt = WDI_CIPHER_ALGO_NONE;
    UKE_WIFI_RSN_INFO apRsnInfo;
    UKE_WIFI_SECURITY_PLAN secPlan;
    UINT32 authList[8];
    UINT32 uniList[8];
    UINT32 multiList[8];
    UINT32 authCnt = 0U;
    UINT32 uniCnt = 0U;
    UINT32 multiCnt = 0U;
    BOOLEAN isRsn = FALSE;
    BOOLEAN mfpEnabled = FALSE;
    BOOLEAN hasPmkid = FALSE;
    UINT8 pmkidBytes[16];
    UKE_WMI_STA_CONNECT_PARAMS *connParams = NULL;
    UKE_WMI_STA_CONNECT_RESULT *connRes = NULL;
    UINT32 wmiErr = UKE_WMI_ERR_NOT_READY;
    WDI_ASSOC_STATUS assocStatus = WDI_ASSOC_STATUS_FAILURE;
    NDIS_STATUS connectCompleteStatus = NDIS_STATUS_FAILURE;
    UINT32 i;

    RtlZeroMemory(&apRsnInfo, sizeof(apRsnInfo));
    RtlZeroMemory(&secPlan, sizeof(secPlan));
    RtlZeroMemory(pmkidBytes, sizeof(pmkidBytes));

    if (targetBss == NULL) {
        connectCompleteStatus = NDIS_STATUS_RESOURCES;
        goto indicate_complete;
    }

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    parseStatus = ParseWdiTaskConnectToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &reqParams);
    if (parseStatus != NDIS_STATUS_SUCCESS) {
        goto cleanup;
    }

    if (reqParams.ConnectParameters.SSIDList.ElementCount > 0U &&
        reqParams.ConnectParameters.SSIDList.pElements != NULL) {
        targetSsid    = reqParams.ConnectParameters.SSIDList.pElements[0].pElements;
        targetSsidLen = reqParams.ConnectParameters.SSIDList.pElements[0].ElementCount;
        if (targetSsidLen > 32U) {
            targetSsidLen = 32U;
        }
    }

    if (reqParams.ConnectParameters.Optional.AllowedBSSIDs_IsPresent &&
        reqParams.ConnectParameters.AllowedBSSIDs.ElementCount > 0U &&
        reqParams.ConnectParameters.AllowedBSSIDs.pElements != NULL) {
        allowedCount = reqParams.ConnectParameters.AllowedBSSIDs.ElementCount;
        if (allowedCount > 8U) {
            allowedCount = 8U;
        }
        for (i = 0U; i < allowedCount; ++i) {
            RtlCopyMemory(allowedBssids[i], reqParams.ConnectParameters.AllowedBSSIDs.pElements[i].Address, 6U);
        }
    }

    for (i = 0U; i < reqParams.ConnectParameters.AuthenticationAlgorithms.ElementCount && authCnt < 8U; ++i) {
        authList[authCnt++] = (UINT32)reqParams.ConnectParameters.AuthenticationAlgorithms.pElements[i];
    }
    for (i = 0U; i < reqParams.ConnectParameters.UnicastCipherAlgorithms.ElementCount && uniCnt < 8U; ++i) {
        uniList[uniCnt++] = (UINT32)reqParams.ConnectParameters.UnicastCipherAlgorithms.pElements[i];
    }
    for (i = 0U; i < reqParams.ConnectParameters.MulticastCipherAlgorithms.ElementCount && multiCnt < 8U; ++i) {
        multiList[multiCnt++] = (UINT32)reqParams.ConnectParameters.MulticastCipherAlgorithms.pElements[i];
    }

    /* Disconnect any prior STA session cleanly first */
    UkeWpssWifiWriteDiag(L"WifiConnCount", (ULONG)InterlockedIncrement(&DevCtx->ConnCount));
    if (!UkeWpssWifiIsStackReady(DevCtx->Device)) {
        goto cleanup;
    }
    UkeWifiDisconnectIfConnected(DevCtx, 3U);

    /* Find target BSS in cache; if missing, run one fresh active scan first */
    if (DevCtx->BssCache != NULL) {
        KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
        const UKE_WIFI_BSS_ENTRY *e = UkeWifiBssCacheFindBest(
            DevCtx->BssCache,
            targetSsid,
            targetSsidLen,
            (allowedCount > 0U) ? (const UINT8 (*)[6])allowedBssids : NULL,
            allowedCount
        );
        if (e != NULL) {
            *targetBss = *e;
            foundBss = TRUE;
        }
        KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
    }

    if (!foundBss && UkeWpssWifiIsStackReady(DevCtx->Device)) {
        InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
        UkeWifiSignalPoll(DevCtx->Device);
        if (UkeWpssWifiLock(DevCtx->Device) == STATUS_SUCCESS) {
            UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
            if (wmi != NULL) {
                wmiErr = UkeWmiRunScan(wmi, NULL, 0U, 0U, UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS);
            }
            UkeWpssWifiUnlock(DevCtx->Device);
        } else {
            UkeWpssWifiWriteDiag(L"WifiConnScanLockTo", 1U);
        }
        InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
        UkeWifiSignalPoll(DevCtx->Device);

        if (wmiErr == UKE_WMI_ERR_SCAN_QUIESCED) {
            connectCompleteStatus = NDIS_STATUS_REQUEST_ABORTED;
            goto cleanup;
        }
        if (DevCtx->BssCache != NULL) {
            KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
            const UKE_WIFI_BSS_ENTRY *e = UkeWifiBssCacheFindBest(
                DevCtx->BssCache,
                targetSsid,
                targetSsidLen,
                (allowedCount > 0U) ? (const UINT8 (*)[6])allowedBssids : NULL,
                allowedCount
            );
            if (e != NULL) {
                *targetBss = *e;
                foundBss = TRUE;
            }
            KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
        }
    }

    if (!foundBss) {
        UkeWpssWifiWriteDiag(L"WifiLastConnErr", 0xE001U);
        assocStatus = WDI_ASSOC_STATUS_NO_BEACON_PROBE_RESPONSE;
        connectCompleteStatus = NDIS_STATUS_FAILURE;
        goto cleanup;
    }

    connParams = (UKE_WMI_STA_CONNECT_PARAMS *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*connParams),
        UKE_WIFI_POOL_TAG
    );
    connRes = (UKE_WMI_STA_CONNECT_RESULT *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(*connRes),
        UKE_WIFI_POOL_TAG
    );
    if (connParams == NULL || connRes == NULL) {
        connectCompleteStatus = NDIS_STATUS_RESOURCES;
        goto cleanup;
    }

    RtlZeroMemory(connParams, sizeof(*connParams));
    RtlZeroMemory(connRes, sizeof(*connRes));

    /* Extract beacon interval, HT/VHT/HE channel plan, and AP RSN/RSNXE security info */
    {
        const UINT8 *bbody = (targetBss->BeaconBodyLen >= 12U) ? targetBss->BeaconBody
                             : (targetBss->ProbeRespBodyLen >= 12U) ? targetBss->ProbeRespBody : NULL;
        UINT32 bbodyLen = (targetBss->BeaconBodyLen >= 12U) ? (UINT32)targetBss->BeaconBodyLen
                        : (targetBss->ProbeRespBodyLen >= 12U) ? (UINT32)targetBss->ProbeRespBodyLen : 0U;
        if (bbody != NULL) {
            UINT16 bi = (UINT16)((UINT16)bbody[8] | ((UINT16)bbody[9] << 8U));
            if (bi >= 20U && bi <= 1000U) {
                connParams->BeaconInterval = bi;
            }
            if (bbodyLen > 12U) {
                const UINT8 *ies = bbody + 12U;
                UINT32 iesLen = bbodyLen - 12U;
                const UINT8 *rsnPtr = NULL;
                UINT32 rsnLen = 0U;
                UkeWmiPopulatePlanFromApIes(targetBss->FreqMhz, ies, iesLen, connParams);
                if (UkeWifiFindIeInStream(ies, iesLen, UKE_WIFI_IE_RSN, &rsnPtr, &rsnLen)) {
                    (VOID)UkeWifiParseRsnIe(rsnPtr, rsnLen, &apRsnInfo);
                }
                apRsnInfo.HasRsnxeH2e = (UINT8)UkeWifiParseRsnxeH2e(ies, iesLen);
            }
        }
    }

    /* Negotiate exact Auth/Cipher/AKM/PMF plan from OS request intersected with AP RSN IE */
    (VOID)UkeWifiSelectSecurityPlan(
        authList, authCnt,
        uniList, uniCnt,
        multiList, multiCnt,
        (reqParams.ConnectParameters.ConnectionSettings.MFPEnabled != FALSE) ? 1U : 0U,
        &apRsnInfo,
        &secPlan
    );

    selAuth      = (WDI_AUTH_ALGORITHM)secPlan.WdiAuth;
    selUnicast   = (WDI_CIPHER_ALGORITHM)secPlan.WdiUnicastCipher;
    selMulticast = (WDI_CIPHER_ALGORITHM)secPlan.WdiMulticastCipher;
    selMgmt      = (WDI_CIPHER_ALGORITHM)secPlan.WdiMgmtCipher;
    isRsn        = (secPlan.IsProtected != 0U) ? TRUE : FALSE;
    mfpEnabled   = (secPlan.MfpCapable != 0U) ? TRUE : FALSE;

    /* Check PreferredBSSEntryList for cached 16-byte PMKID (WPA2/WPA3-Enterprise fast reconnect) */
    if (!secPlan.UseSae &&
        reqParams.PreferredBSSEntryList.ElementCount > 0U &&
        reqParams.PreferredBSSEntryList.pElements != NULL) {
        for (i = 0U; i < reqParams.PreferredBSSEntryList.ElementCount; ++i) {
            const WDI_CONNECT_BSS_ENTRY_CONTAINER *pe = &reqParams.PreferredBSSEntryList.pElements[i];
            if (RtlEqualMemory(pe->BSSID.Address, targetBss->Bssid, 6U) &&
                pe->Optional.PMKID_IsPresent &&
                pe->PMKID.ElementCount == 16U &&
                pe->PMKID.pElements != NULL) {
                RtlCopyMemory(pmkidBytes, pe->PMKID.pElements, 16U);
                hasPmkid = TRUE;
                break;
            }
        }
    }

    connParams->VdevId         = 0U;
    connParams->IsProtected    = isRsn ? 1U : 0U;
    connParams->IsMfp          = mfpEnabled ? 1U : 0U;
    connParams->ChanFreqMhz    = targetBss->FreqMhz;
    if (connParams->BeaconInterval == 0U) {
        connParams->BeaconInterval = 100U;
    }
    connParams->CapInfo        = isRsn ? 0x0431U : 0x0421U; /* ESS | ShortPreamble | ShortSlot | (Privacy if RSN) */
    connParams->TimeoutMs      = 5000U;
    RtlCopyMemory(connParams->Bssid, targetBss->Bssid, 6U);

    if (targetSsid != NULL && targetSsidLen > 0U) {
        connParams->SsidLen = (UINT8)targetSsidLen;
        RtlCopyMemory(connParams->Ssid, targetSsid, targetSsidLen);
    } else if (targetBss->SsidLen > 0U) {
        connParams->SsidLen = targetBss->SsidLen;
        RtlCopyMemory(connParams->Ssid, targetBss->Ssid, targetBss->SsidLen);
    }

    /* Build exact RSN IE matching selected Auth (WPA2-PSK, WPA2-Ent SHA1/SHA256, WPA3-Ent, WPA3-SAE) */
    if (isRsn) {
        const UINT8 *vendorRsn = NULL;
        UINT32 vendorRsnLen = 0U;

        if (reqParams.ConnectParameters.Optional.AssociationRequestVendorIE_IsPresent &&
            reqParams.ConnectParameters.AssociationRequestVendorIE.ElementCount > 0U &&
            reqParams.ConnectParameters.AssociationRequestVendorIE.pElements != NULL) {
            if (UkeWifiFindIeInStream(
                    reqParams.ConnectParameters.AssociationRequestVendorIE.pElements,
                    reqParams.ConnectParameters.AssociationRequestVendorIE.ElementCount,
                    UKE_WIFI_IE_RSN,
                    &vendorRsn,
                    &vendorRsnLen) &&
                vendorRsnLen <= sizeof(connParams->RsnIe)) {
                RtlCopyMemory(connParams->RsnIe, vendorRsn, vendorRsnLen);
                connParams->RsnIeLen = (UINT16)vendorRsnLen;
            }
        }
        if (connParams->RsnIeLen == 0U) {
            UKE_WIFI_RSN_BUILD_PARAMS rsnP;
            UINT32 builtLen = 0U;
            RtlZeroMemory(&rsnP, sizeof(rsnP));
            rsnP.GroupDataCipher = secPlan.GroupDataCipher;
            rsnP.PairwiseCipher  = secPlan.PairwiseCipher;
            rsnP.AkmType         = secPlan.AkmType;
            rsnP.MfpCapable      = secPlan.MfpCapable;
            rsnP.MfpRequired     = secPlan.MfpRequired;
            rsnP.GroupMgmtCipher = mfpEnabled
                ? ((apRsnInfo.GroupMgmtCipher != 0U) ? apRsnInfo.GroupMgmtCipher : UKE_WIFI_RSN_CIPHER_BIP_CMAC_128)
                : 0U;
            if (hasPmkid) {
                rsnP.HasPmkid = 1U;
                RtlCopyMemory(rsnP.Pmkid, pmkidBytes, 16U);
            }
            if (UkeWifiBuildRsnIe(&rsnP, connParams->RsnIe, (UINT32)sizeof(connParams->RsnIe), &builtLen)) {
                connParams->RsnIeLen = (UINT16)builtLen;
            }
        }
    }

    UkeWpssWifiWriteDiag(L"WifiConnAuthAlgo", (ULONG)selAuth);
    UkeWpssWifiWriteDiag(L"WifiConnAkm", ((ULONG)secPlan.AkmType << 8U) | (mfpEnabled ? 1U : 0U));

    /* Execute STA connect: WPA3-SAE uses Commit/Confirm handshake with OS; Open/WPA2 use Open System Auth */
    if (secPlan.UseSae != 0U) {
        wmiErr = UkeWifiRunSaeConnect(DevCtx, Node->Header.PortId, connParams, connRes, &assocStatus);
    } else {
        InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
        UkeWifiSignalPoll(DevCtx->Device);
        if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
            wmiErr = UKE_WMI_ERR_NOT_READY;
            UkeWpssWifiWriteDiag(L"WifiConnLockTo", 1U);
        } else {
            UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
            if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
                wmiErr = UkeWmiConnectSta(wmi, connParams, connRes);
            }
            UkeWpssWifiUnlock(DevCtx->Device);
        }
        InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
        UkeWifiSignalPoll(DevCtx->Device);
    }

    UkeWpssWifiWriteDiag(L"WifiLastConnErr", wmiErr);
    UkeWpssWifiWriteDiag(L"WifiConnStep", connRes->ConnectStep);
    UkeWpssWifiWriteDiag(L"WifiConnFreq", targetBss->FreqMhz);
    UkeWpssWifiWriteDiag(L"WifiConnCenter1", connRes->NegotiatedCenterFreq1Mhz);
    UkeWpssWifiWriteDiag(L"WifiConnCenter2", connRes->NegotiatedCenterFreq2Mhz);
    UkeWpssWifiWriteDiag(L"WifiConnBwMhz", (ULONG)connParams->ApBwMhz);
    UkeWpssWifiWriteDiag(L"WifiConnPhyMode", connRes->NegotiatedPhyMode);
    UkeWpssWifiWriteDiag(L"WifiConnLinkKbps", connRes->NegotiatedLinkSpeedKbps);
    UkeWpssWifiWriteDiag(L"WifiAssocQcnPresent", connRes->AssocQcnPresent);
    UkeWpssWifiWriteDiag(L"WifiAssocQcnSupp80", connRes->AssocQcnSupp80);
    UkeWpssWifiWriteDiag(L"WifiAssocQcnSupp160", connRes->AssocQcnSupp160);
    UkeWpssWifiWriteDiag(L"WifiHeMcs1213Map", connRes->NegotiatedHeMcs1213Map);
    if (wmiErr == UKE_WMI_OK) {
        UkeWpssWifiWriteDiag(L"WifiAuthStatus", (ULONG)connRes->AuthStatus);
        UkeWpssWifiWriteDiag(L"WifiAssocStatus", (ULONG)connRes->AssocStatus);
        UkeWpssWifiWriteDiag(L"WifiAssocId", (ULONG)connRes->AssocId);
    }
    UkeWifiDumpDiag(DevCtx, (wmiErr == UKE_WMI_OK) ? "CONN_OK" : "CONN_ERR", wmiErr, (connRes->ConnectStep << 16U) | (targetBss->FreqMhz & 0xFFFFU));

    if (wmiErr == UKE_WMI_OK) {
        UINT64 nowUs = UkeWpssWifiGetTimeUs(DevCtx->Device);
        UINT32 linkKbps = (connRes->NegotiatedLinkSpeedKbps != 0U)
            ? connRes->NegotiatedLinkSpeedKbps
            : UKE_WIFI_DEF_LINK_SPEED_KBPS;

        assocStatus = WDI_ASSOC_STATUS_SUCCESS;
        connectCompleteStatus = NDIS_STATUS_SUCCESS;

        KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
        DevCtx->Connected                = TRUE;
        RtlCopyMemory(DevCtx->ConnectedBssid, targetBss->Bssid, 6U);
        DevCtx->ConnectedFreqMhz         = targetBss->FreqMhz;
        DevCtx->ConnectedCenter1Mhz      = (connRes->NegotiatedCenterFreq1Mhz != 0U)
            ? connRes->NegotiatedCenterFreq1Mhz
            : targetBss->FreqMhz;
        DevCtx->ConnectedCenter2Mhz      = connRes->NegotiatedCenterFreq2Mhz;
        DevCtx->ConnectedChannel         = targetBss->Channel;
        DevCtx->ConnectedBandId          = targetBss->BandId;
        DevCtx->ConnectedPhyMode         = connRes->NegotiatedPhyMode;
        DevCtx->ConnectedHeOps           = connParams->ApHeOps;
        DevCtx->ConnectedAssocId         = connRes->AssocId;
        DevCtx->ConnectedBeaconInterval  = connParams->BeaconInterval;
        DevCtx->ConnectedIsMfp           = connParams->IsMfp;
        DevCtx->ConnectedSsidLen         = connParams->SsidLen;
        RtlZeroMemory(DevCtx->ConnectedSsid, sizeof(DevCtx->ConnectedSsid));
        if (connParams->SsidLen > 0U && connParams->SsidLen <= sizeof(DevCtx->ConnectedSsid)) {
            RtlCopyMemory(DevCtx->ConnectedSsid, connParams->Ssid, connParams->SsidLen);
        }
        DevCtx->ConnectedRssi            = UkeWifiBssClampRssi(targetBss->RssiDbm);
        DevCtx->ConnectedLinkSpeedKbps   = linkKbps;
        DevCtx->ConnectedHeMcs1213Map    = connRes->NegotiatedHeMcs1213Map;
        DevCtx->ConnectedMissedScans     = 0U;
        DevCtx->CsaPending               = FALSE;
        DevCtx->CsaWorkQueued            = FALSE;
        DevCtx->CsaTargetFreqMhz         = 0U;
        DevCtx->CsaCount                 = 0U;
        DevCtx->ConnectedAuthAlgo        = selAuth;
        DevCtx->ConnectedUnicastCipher   = selUnicast;
        DevCtx->ConnectedMulticastCipher = selMulticast;
        DevCtx->PtkInstalled             = 0U;
        DevCtx->GtkInstalled             = 0U;
        DevCtx->IgtkInstalled            = 0U;
        DevCtx->InstalledHwEncType       = UKE_DP_TX_ENC_NO_CIPHER;
        InterlockedExchange64(&DevCtx->LastConnectedActivityUs, (LONG64)nowUs);
        KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

        /* Wake poll thread immediately so EAPOL M1 / EAP-Identity & HTT PEER_MAP arrive with <1ms latency */
        UkeWifiSignalPoll(DevCtx->Device);
    } else if (assocStatus == WDI_ASSOC_STATUS_FAILURE) {
        if (wmiErr == UKE_WMI_ERR_AUTH_TIMEOUT) {
            assocStatus = WDI_ASSOC_STATUS_NO_AUTH_RESPONSE;
        } else if (wmiErr == UKE_WMI_ERR_AUTH_REJECTED) {
            assocStatus = WDI_ASSOC_STATUS_AUTH_FAILED_BY_PEER;
        } else if (wmiErr == UKE_WMI_ERR_ASSOC_TIMEOUT) {
            assocStatus = WDI_ASSOC_STATUS_NO_ASSOC_RESPONSE;
        }
    }

    /* Indicate WDI_INDICATION_ASSOCIATION_RESULT */
    {
        WDI_INDICATION_ASSOCIATION_RESULT_LIST assocList;
        ULONG bufLen = 0U;
        UINT8 *buf = NULL;
        if (assocList.AssociationResults.AllocateElements(1U, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
            WDI_ASSOCIATION_RESULT_CONTAINER *ar = &assocList.AssociationResults.pElements[0];

            RtlCopyMemory(ar->BSSID.Address, targetBss->Bssid, 6U);
            ar->AssociationResultParameters.AssociationStatus              = assocStatus;
            ar->AssociationResultParameters.StatusCode                     = connRes->AssocStatus;
            ar->AssociationResultParameters.ReAssociation                  = FALSE;
            ar->AssociationResultParameters.AuthAlgorithm                  = selAuth;
            ar->AssociationResultParameters.UnicastCipherAlgorithm         = selUnicast;
            ar->AssociationResultParameters.MulticastDataCipherAlgorithm   = selMulticast;
            ar->AssociationResultParameters.MulticastMgmtCipherAlgorithm   = selMgmt;
            ar->AssociationResultParameters.FourAddressSupported           = FALSE;

            /* ActivePhyTypeList: report actual negotiated 802.11ax (HE) / 802.11ac (VHT) / 802.11n (HT) */
            if (ar->ActivePhyTypeList.AllocateElements(1U, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                if (connRes->NegotiatedPhyMode >= UKE_WMI_PHYMODE_11AX_HE20) {
                    ar->ActivePhyTypeList.pElements[0] = WDI_PHY_TYPE_HE;
                } else if (connRes->NegotiatedPhyMode >= UKE_WMI_PHYMODE_11AC_VHT20) {
                    ar->ActivePhyTypeList.pElements[0] = WDI_PHY_TYPE_VHT;
                } else {
                    ar->ActivePhyTypeList.pElements[0] = WDI_PHY_TYPE_HT;
                }
            }

            /* AssociationRequestFrame body (excludes 24-byte 802.11 MAC header): CapInfo(2) + ListenInt(2) + IEs */
            if (wmiErr == UKE_WMI_OK) {
                UINT32 reqBodyLen = 4U + (UINT32)connRes->AssocReqIeLen;
                if (ar->AssociationRequestFrame.AllocateElements(reqBodyLen, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                    UINT8 *p = ar->AssociationRequestFrame.pElements;
                    p[0] = (UINT8)(connParams->CapInfo & 0xFFU);
                    p[1] = (UINT8)((connParams->CapInfo >> 8U) & 0xFFU);
                    p[2] = 0x0AU; /* listen interval = 10 */
                    p[3] = 0x00U;
                    if (connRes->AssocReqIeLen > 0U) {
                        RtlCopyMemory(p + 4U, connRes->AssocReqIes, connRes->AssocReqIeLen);
                    }
                    ar->Optional.AssociationRequestFrame_IsPresent = TRUE;
                }

                /* AssociationResponseFrame body (excludes 24-byte MAC header): CapInfo(2) + Status(2) + AID(2) + IEs */
                UINT32 respBodyLen = 6U + (UINT32)connRes->AssocRespIeLen;
                if (ar->AssociationResponseFrame.AllocateElements(respBodyLen, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                    UINT8 *p = ar->AssociationResponseFrame.pElements;
                    p[0] = (UINT8)(connRes->AssocRespCapInfo & 0xFFU);
                    p[1] = (UINT8)((connRes->AssocRespCapInfo >> 8U) & 0xFFU);
                    p[2] = (UINT8)(connRes->AssocStatus & 0xFFU);
                    p[3] = (UINT8)((connRes->AssocStatus >> 8U) & 0xFFU);
                    p[4] = (UINT8)((connRes->AssocId | 0xC000U) & 0xFFU);
                    p[5] = (UINT8)(((connRes->AssocId | 0xC000U) >> 8U) & 0xFFU);
                    if (connRes->AssocRespIeLen > 0U) {
                        RtlCopyMemory(p + 6U, connRes->AssocRespIes, connRes->AssocRespIeLen);
                    }
                    ar->Optional.AssociationResponseFrame_IsPresent = TRUE;
                }
            }

            /* BeaconProbeResponse body (excludes 24-byte MAC header) */
            {
                const UINT8 *bp = (targetBss->ProbeRespBodyLen > 0U) ? targetBss->ProbeRespBody : targetBss->BeaconBody;
                UINT32 bpLen      = (targetBss->ProbeRespBodyLen > 0U) ? targetBss->ProbeRespBodyLen : targetBss->BeaconBodyLen;
                if (bpLen > 0U &&
                    ar->BeaconProbeResponse.AllocateElements(bpLen, tlvCtx.AllocationContext) == NDIS_STATUS_SUCCESS) {
                    RtlCopyMemory(ar->BeaconProbeResponse.pElements, bp, bpLen);
                    ar->Optional.BeaconProbeResponse_IsPresent = TRUE;
                }
            }

            if (GenerateWdiIndicationAssociationResultFromIhv(
                    &assocList,
                    (ULONG)sizeof(WDI_MESSAGE_HEADER),
                    &tlvCtx,
                    &bufLen,
                    &buf) == NDIS_STATUS_SUCCESS && buf != NULL) {
                UkeWifiSendRawIndication(
                    DevCtx->Device,
                    WDI_INDICATION_ASSOCIATION_RESULT,
                    Node->Header.PortId,
                    0U,
                    NDIS_STATUS_SUCCESS,
                    buf,
                    bufLen
                );
                FreeGenerated(buf);
            }
        }
    }

    if (wmiErr == UKE_WMI_OK) {
        /* Indicate WDI_INDICATION_LINK_STATE_CHANGE + NetAdapterSetLinkState(Connected) */
        WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS linkParams;
        ULONG bufLen = 0U;
        UINT8 *buf = NULL;

        UINT32 linkKbps = (connRes->NegotiatedLinkSpeedKbps != 0U)
            ? connRes->NegotiatedLinkSpeedKbps
            : UKE_WIFI_DEF_LINK_SPEED_KBPS;
        RtlCopyMemory(linkParams.LinkStateChangeParameters.PeerMACAddress.Address, targetBss->Bssid, 6U);
        linkParams.LinkStateChangeParameters.TxLinkSpeed = linkKbps;
        linkParams.LinkStateChangeParameters.RxLinkSpeed = linkKbps;
        linkParams.LinkStateChangeParameters.LinkQuality = (UINT8)targetBss->LinkQuality;

        if (GenerateWdiIndicationLinkStateChangeFromIhv(
                &linkParams,
                (ULONG)sizeof(WDI_MESSAGE_HEADER),
                &tlvCtx,
                &bufLen,
                &buf) == NDIS_STATUS_SUCCESS && buf != NULL) {
            UkeWifiSendRawIndication(
                DevCtx->Device,
                WDI_INDICATION_LINK_STATE_CHANGE,
                Node->Header.PortId,
                0U,
                NDIS_STATUS_SUCCESS,
                buf,
                bufLen
            );
            FreeGenerated(buf);
        }

        UkeWifiUpdateAdapterLinkState(DevCtx, TRUE, (ULONG64)linkKbps * 1000ULL);
    }

cleanup:
    if (connParams != NULL) { ExFreePoolWithTag(connParams, UKE_WIFI_POOL_TAG); }
    if (connRes    != NULL) { ExFreePoolWithTag(connRes, UKE_WIFI_POOL_TAG); }
    if (targetBss  != NULL) { ExFreePoolWithTag(targetBss, UKE_WIFI_POOL_TAG); }

indicate_complete:
    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_CONNECT_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        connectCompleteStatus
    );
}

static VOID UkeWifiHandleTaskDisconnect(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    TLV_CONTEXT tlvCtx;
    WDI_TASK_DISCONNECT_PARAMETERS reqParams;
    UINT16 reasonCode = 3U;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    if (Node->PayloadLen > 0U &&
        ParseWdiTaskDisconnectToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &reqParams) == NDIS_STATUS_SUCCESS) {
        if (reqParams.DisconnectParameters.Disassociation80211Reason != 0U) {
            reasonCode = reqParams.DisconnectParameters.Disassociation80211Reason;
        }
    }

    NDIS_STATUS result = UkeWifiDisconnectIfConnected(DevCtx, reasonCode);

    UkeWifiSendEmptyTaskComplete(
        DevCtx->Device,
        WDI_INDICATION_DISCONNECT_COMPLETE,
        Node->Header.PortId,
        Node->Header.TransactionId,
        result
    );
}

static NDIS_STATUS UkeWifiHandleSetAddCipherKeys(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ const UKE_WIFI_CMD_NODE *Node)
{
    TLV_CONTEXT tlvCtx;
    WDI_SET_ADD_CIPHER_KEYS_PARAMETERS reqParams;
    NDIS_STATUS parseStatus;
    UINT32 i;
    UINT32 lastWmiErr = UKE_WMI_OK;
    UINT32 lastKeyMeta = 0U;

    UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
    parseStatus = ParseWdiSetAddCipherKeysToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &reqParams);
    if (parseStatus != NDIS_STATUS_SUCCESS) {
        return parseStatus;
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
        InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
        UkeWifiSignalPoll(DevCtx->Device);
        UkeWpssWifiWriteDiag(L"WifiKeyLockTo", 1U);
        return NDIS_STATUS_FAILURE;
    }
    {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        for (i = 0U; i < reqParams.SetCipherKey.ElementCount; ++i) {
            const WDI_SET_ADD_CIPHER_KEYS_CONTAINER *k = &reqParams.SetCipherKey.pElements[i];
            UKE_WMI_INSTALL_KEY_PARAMS kp;
            const UINT8 *keyBytes = NULL;
            UINT32 keyLen = 0U;
            KIRQL oldIrql;

            RtlZeroMemory(&kp, sizeof(kp));
            kp.VdevId    = 0U;
            kp.KeyIndex  = k->Optional.CipherKeyID_IsPresent ? k->CipherKeyID.CipherKeyID : 0U;
            kp.KeyCipher = UkeWifiWdiCipherToWmi((UINT32)k->CipherKeyTypeInfo.CipherAlgorithm);

            if (k->Optional.ReceiveSequenceCount_IsPresent) {
                RtlCopyMemory(kp.KeyRsc, k->ReceiveSequenceCount.ReceiveSequenceCount, 6U);
            }

            if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY) {
                kp.KeyFlags = UKE_WMI_KEY_FLAG_PAIRWISE;
            } else if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_IGTK) {
                kp.KeyFlags = UKE_WMI_KEY_FLAG_GROUP | UKE_WMI_KEY_FLAG_RX_USAGE;
            } else {
                kp.KeyFlags = UKE_WMI_KEY_FLAG_GROUP;
            }

            {
                BOOLEAN usePeerMac = FALSE;
                if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY &&
                    k->Optional.PeerMacAddress_IsPresent) {
                    const UINT8 *pm = k->PeerMacAddress.Address;
                    BOOLEAN allZero = (pm[0] == 0U && pm[1] == 0U && pm[2] == 0U && pm[3] == 0U && pm[4] == 0U && pm[5] == 0U);
                    BOOLEAN allBcast = (pm[0] == 0xFFU && pm[1] == 0xFFU && pm[2] == 0xFFU && pm[3] == 0xFFU && pm[4] == 0xFFU && pm[5] == 0xFFU);
                    if (!allZero && !allBcast) {
                        usePeerMac = TRUE;
                    }
                }
                if (usePeerMac) {
                    RtlCopyMemory(kp.PeerMac, k->PeerMacAddress.Address, 6U);
                } else {
                    /* QCA6750 FW expects AP BSS peer MAC for STA GTK/IGTK and wildcard peer addresses */
                    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                    RtlCopyMemory(kp.PeerMac, DevCtx->ConnectedBssid, 6U);
                    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                }
            }

            if (k->Optional.CCMPKey_IsPresent && k->CCMPKey.ElementCount > 0U) {
                keyBytes = k->CCMPKey.pElements;
                keyLen   = k->CCMPKey.ElementCount;
            } else if (k->Optional.GCMPKey_IsPresent && k->GCMPKey.ElementCount > 0U) {
                keyBytes = k->GCMPKey.pElements;
                keyLen   = k->GCMPKey.ElementCount;
            } else if (k->Optional.BIPKey_IsPresent && k->BIPKey.ElementCount > 0U) {
                keyBytes = k->BIPKey.pElements;
                keyLen   = k->BIPKey.ElementCount;
            } else if (k->Optional.WEPKey_IsPresent && k->WEPKey.ElementCount > 0U) {
                keyBytes = k->WEPKey.pElements;
                keyLen   = k->WEPKey.ElementCount;
            } else if (k->Optional.TKIPInfo_IsPresent && k->TKIPInfo.TKIPKey.ElementCount > 0U) {
                keyBytes = k->TKIPInfo.TKIPKey.pElements;
                keyLen   = k->TKIPInfo.TKIPKey.ElementCount;
                if (keyLen <= sizeof(kp.KeyData)) {
                    RtlCopyMemory(kp.KeyData, keyBytes, keyLen);
                    if (k->TKIPInfo.TKIPMIC.ElementCount > 0U &&
                        (keyLen + k->TKIPInfo.TKIPMIC.ElementCount) <= sizeof(kp.KeyData)) {
                        RtlCopyMemory(kp.KeyData + keyLen, k->TKIPInfo.TKIPMIC.pElements, k->TKIPInfo.TKIPMIC.ElementCount);
                        keyLen += k->TKIPInfo.TKIPMIC.ElementCount;
                        if (k->TKIPInfo.TKIPMIC.ElementCount >= 16U) {
                            kp.KeyTxMicLen = 8U;
                            kp.KeyRxMicLen = 8U;
                        }
                    }
                    kp.KeyLen = (UINT16)keyLen;
                }
                keyBytes = NULL; /* already copied */
            }

            if (keyBytes != NULL && keyLen > 0U && keyLen <= sizeof(kp.KeyData)) {
                RtlCopyMemory(kp.KeyData, keyBytes, keyLen);
                kp.KeyLen = (UINT16)keyLen;
            }

            if (wmi != NULL && wmi->WmiReadyReceived != 0U && kp.KeyLen > 0U) {
                UINT32 err = UkeWmiSendInstallKey(wmi, &kp);
                lastKeyMeta = ((kp.KeyFlags & 0xFFU) << 24U) |
                              ((kp.KeyCipher & 0xFFU) << 16U) |
                              ((kp.KeyIndex & 0xFFU) << 8U) |
                              (kp.KeyLen & 0xFFU);
                if (err != UKE_WMI_OK) {
                    lastWmiErr = err;
                } else if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY) {
                    if (k->CipherKeyTypeInfo.Direction != WDI_CIPHER_KEY_DIRECTION_INBOUND) {
                        /* Authorize peer in QCA6750 FW & enable hardware encryption on data TX! */
                        (VOID)UkeWmiSendPeerSetParam(wmi, 0U, kp.PeerMac, UKE_WMI_PEER_PARAM_AUTHORIZE, 1U);
                        KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                        DevCtx->InstalledHwEncType = UkeWifiWdiCipherToHwEncType((UINT32)k->CipherKeyTypeInfo.CipherAlgorithm);
                        DevCtx->PtkInstalled       = 1U;
                        KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                    }
                } else if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_GROUP_KEY) {
                    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                    DevCtx->GtkInstalled = 1U;
                    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                } else if (k->CipherKeyTypeInfo.KeyType == WDI_CIPHER_KEY_TYPE_IGTK) {
                    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
                    DevCtx->IgtkInstalled = 1U;
                    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
                }
                {
                    UINT32 drainIter;
                    LARGE_INTEGER shortDelay;
                    shortDelay.QuadPart = -10000LL; /* 1 ms */
                    for (drainIter = 0U; drainIter < 8U; ++drainIter) {
                        UINT32 b;
                        for (b = 0U; b < 8U; ++b) {
                            if (UkeWmiPumpRxOnce(wmi) != UKE_CE_OK) {
                                break;
                            }
                        }
                        KeDelayExecutionThread(KernelMode, FALSE, &shortDelay);
                    }
                }
            }
        }
    }
    UkeWpssWifiUnlock(DevCtx->Device);
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    UkeWpssWifiWriteDiag(L"WifiKeyCount", (ULONG)InterlockedIncrement(&DevCtx->KeyCount));
    UkeWpssWifiWriteDiag(L"WifiLastKeyErr", lastWmiErr);
    UkeWifiDumpDiag(DevCtx, "KEY_ADD", lastWmiErr, lastKeyMeta);
    return (lastWmiErr == UKE_WMI_OK) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
}

static VOID UkeWifiHandlePropertySync(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ UKE_WIFI_CMD_NODE *Node)
{
    WIFIREQUEST req = Node->PendingRequest;
    UINT inLen = 0U;
    UINT outLen = 0U;
    PVOID buf;
    WDI_MESSAGE_HEADER *hdr;
    NDIS_STATUS wdiStatus = NDIS_STATUS_SUCCESS;
    NTSTATUS ntStatus = STATUS_SUCCESS;
    UINT bytesWritten = (UINT)sizeof(WDI_MESSAGE_HEADER);

    if (req == NULL) {
        return;
    }

    buf = WifiRequestGetInOutBuffer(req, &inLen, &outLen);
    if (buf == NULL || outLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestSetBytesNeeded(req, (UINT)sizeof(WDI_MESSAGE_HEADER));
        WifiRequestComplete(req, STATUS_BUFFER_TOO_SMALL, 0U);
        return;
    }
    hdr = (WDI_MESSAGE_HEADER *)buf;

    switch (Node->MessageId) {
    case WDI_SET_ADD_CIPHER_KEYS:
        wdiStatus = UkeWifiHandleSetAddCipherKeys(DevCtx, Node);
        break;

    case WDI_SET_DELETE_CIPHER_KEYS: {
        TLV_CONTEXT tlvCtx;
        WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS delParams;
        KIRQL oldIrql;

        UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
        if (Node->PayloadLen > 0U &&
            ParseWdiSetDeleteCipherKeysToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &delParams) == NDIS_STATUS_SUCCESS &&
            delParams.CipherKeyInfo.ElementCount > 0U &&
            delParams.CipherKeyInfo.pElements != NULL) {
            UINT32 ki;
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            for (ki = 0U; ki < delParams.CipherKeyInfo.ElementCount; ++ki) {
                WDI_CIPHER_KEY_TYPE kt = delParams.CipherKeyInfo.pElements[ki].CipherKeyTypeInfo.KeyType;
                if (kt == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY) {
                    DevCtx->PtkInstalled = 0U;
                    DevCtx->InstalledHwEncType = UKE_DP_TX_ENC_NO_CIPHER;
                } else if (kt == WDI_CIPHER_KEY_TYPE_GROUP_KEY) {
                    DevCtx->GtkInstalled = 0U;
                } else if (kt == WDI_CIPHER_KEY_TYPE_IGTK) {
                    DevCtx->IgtkInstalled = 0U;
                } else if (kt == WDI_CIPHER_KEY_TYPE_NONE) {
                    DevCtx->PtkInstalled = 0U;
                    DevCtx->GtkInstalled = 0U;
                    DevCtx->IgtkInstalled = 0U;
                    DevCtx->InstalledHwEncType = UKE_DP_TX_ENC_NO_CIPHER;
                }
            }
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        } else {
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            DevCtx->PtkInstalled = 0U;
            DevCtx->GtkInstalled = 0U;
            DevCtx->IgtkInstalled = 0U;
            DevCtx->InstalledHwEncType = UKE_DP_TX_ENC_NO_CIPHER;
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        }
        wdiStatus = NDIS_STATUS_SUCCESS;
        break;
    }

    case WDI_SET_PRIVACY_EXEMPTION_LIST: {
        TLV_CONTEXT tlvCtx;
        WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS exParams;
        KIRQL oldIrql;

        UkeWifiInitTlvCtx(DevCtx, &tlvCtx);
        if (Node->PayloadLen > 0U &&
            ParseWdiSetPrivacyExemptionListToIhv(Node->PayloadLen, Node->Payload, &tlvCtx, &exParams) == NDIS_STATUS_SUCCESS) {
            UINT32 count = 0U;
            if (exParams.Optional.PrivacyExemptionEntry_IsPresent &&
                exParams.PrivacyExemptionEntry.pElements != NULL) {
                count = exParams.PrivacyExemptionEntry.ElementCount;
                if (count > 16U) {
                    count = 16U;
                }
            }
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            DevCtx->PrivacyExemptionCount = count;
            for (UINT32 ei = 0U; ei < count; ++ei) {
                const WDI_PRIVACY_EXEMPTION_PARAMETERS_STRUCT *src = &exParams.PrivacyExemptionEntry.pElements[ei];
                DevCtx->PrivacyExemptions[ei].EtherTypeBe = src->EtherType;
                DevCtx->PrivacyExemptions[ei].ActionType  = (UINT8)src->ExemptionActionType;
                DevCtx->PrivacyExemptions[ei].PacketType  = (UINT8)src->ExemptionPacketType;
            }
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        } else {
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            DevCtx->PrivacyExemptionCount = 0U;
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        }
        wdiStatus = NDIS_STATUS_SUCCESS;
        break;
    }

    case WDI_SET_FLUSH_BSS_ENTRY:
        if (DevCtx->BssCache != NULL) {
            KIRQL oldIrql;
            KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
            UkeWifiBssCacheReset(DevCtx->BssCache);
            KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
        }
        wdiStatus = NDIS_STATUS_SUCCESS;
        break;

    case WDI_GET_BSS_ENTRY_LIST:
        UkeWifiIndicateBssCache(DevCtx, Node->Header.PortId);
        wdiStatus = NDIS_STATUS_SUCCESS;
        break;

    case WDI_SET_DEFAULT_KEY_ID:
    case WDI_SET_RECEIVE_PACKET_FILTER:
    case WDI_SET_MULTICAST_LIST:
    case WDI_SET_OPERATION_MODE:
    case WDI_SET_POWER_STATE:
    case WDI_SET_CONNECTION_QUALITY:
    case WDI_SET_AUTO_POWER_SAVE:
    case WDI_ABORT_TASK:
    default:
        wdiStatus = NDIS_STATUS_SUCCESS;
        break;
    }

    hdr->Status = wdiStatus;
    WifiRequestComplete(req, ntStatus, bytesWritten);
}

static VOID UkeWifiHandleInternalCsaSwitch(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ WDI_PORT_ID PortId)
{
    UKE_WMI_STA_CSA_PARAMS csaP;
    UKE_WMI_STA_CSA_RESULT csaRes;
    BOOLEAN shouldSwitch = FALSE;
    INT32 connRssi = -65;
    UINT32 wmiErr = UKE_WMI_ERR_NOT_READY;
    KIRQL oldIrql;

    if (DevCtx == NULL ||
        InterlockedCompareExchange(&DevCtx->Releasing, 0L, 0L) != 0L ||
        UkeWifiCommandsQuiescing(DevCtx->Device)) {
        if (DevCtx != NULL) {
            KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
            DevCtx->CsaPending = FALSE;
            DevCtx->CsaWorkQueued = FALSE;
            KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);
        }
        return;
    }

    RtlZeroMemory(&csaP, sizeof(csaP));
    RtlZeroMemory(&csaRes, sizeof(csaRes));

    KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
    if (DevCtx->Connected && DevCtx->CsaPending &&
        DevCtx->CsaTargetFreqMhz != 0U &&
        DevCtx->CsaTargetFreqMhz != DevCtx->ConnectedFreqMhz) {
        shouldSwitch        = TRUE;
        csaP.VdevId         = 0U;
        RtlCopyMemory(csaP.Bssid, DevCtx->ConnectedBssid, 6U);
        csaP.AssocId        = DevCtx->ConnectedAssocId;
        csaP.NewChanFreqMhz = DevCtx->CsaTargetFreqMhz;
        csaP.NewCenter1Mhz  = DevCtx->CsaTargetCenter1Mhz;
        csaP.NewCenter2Mhz  = DevCtx->CsaTargetCenter2Mhz;
        csaP.NewBwMhz       = (UINT32)DevCtx->CsaTargetBwMhz;
        csaP.CurrentPhyMode = DevCtx->ConnectedPhyMode;
        csaP.HeMcs1213Map   = DevCtx->ConnectedHeMcs1213Map;
        csaP.BeaconInterval = DevCtx->ConnectedBeaconInterval;
        csaP.HeOps          = DevCtx->ConnectedHeOps;
        csaP.IsMfp          = DevCtx->ConnectedIsMfp;
        csaP.SsidLen        = DevCtx->ConnectedSsidLen;
        if (csaP.SsidLen > 0U && csaP.SsidLen <= sizeof(csaP.Ssid)) {
            RtlCopyMemory(csaP.Ssid, DevCtx->ConnectedSsid, csaP.SsidLen);
        }
        csaP.TimeoutMs      = 3000U;
        connRssi            = DevCtx->ConnectedRssi;
    }
    DevCtx->CsaPending    = FALSE;
    DevCtx->CsaWorkQueued = FALSE;
    KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

    if (!shouldSwitch) {
        return;
    }

    InterlockedExchange(&DevCtx->ControlOpBusy, 1L);
    UkeWifiSignalPoll(DevCtx->Device);
    if (UkeWpssWifiLock(DevCtx->Device) != STATUS_SUCCESS) {
        wmiErr = UKE_WMI_ERR_NOT_READY;
        UkeWpssWifiWriteDiag(L"WifiCsaLockTo", 1U);
    } else {
        UKE_WMI_CTX *wmi = UkeWpssWifiGetWmiCtx(DevCtx->Device);
        if (wmi != NULL && wmi->WmiReadyReceived != 0U) {
            wmiErr = UkeWmiStaChannelSwitch(wmi, &csaP, &csaRes);
        }
        UkeWpssWifiUnlock(DevCtx->Device);
    }
    InterlockedExchange(&DevCtx->ControlOpBusy, 0L);
    UkeWifiSignalPoll(DevCtx->Device);

    InterlockedExchange(&DevCtx->CsaLastFreq, (LONG)csaP.NewChanFreqMhz);
    InterlockedExchange(&DevCtx->CsaLastErr, (LONG)wmiErr);
    UkeWpssWifiWriteDiag(L"WifiCsaLastFreq", csaP.NewChanFreqMhz);
    UkeWpssWifiWriteDiag(L"WifiCsaErr", wmiErr);

    if (wmiErr == UKE_WMI_OK) {
        UINT64 nowUs = UkeWpssWifiGetTimeUs(DevCtx->Device);
        UINT64 hostTime100ns = UkeWifiQueryHostTime100ns();
        UINT32 newCh = 0U;
        UINT32 newBand = UKE_WIFI_BAND_ID_UNKNOWN;
        UINT32 newLinkKbps = (csaRes.NewLinkSpeedKbps != 0U)
            ? csaRes.NewLinkSpeedKbps
            : UKE_WIFI_DEF_LINK_SPEED_KBPS;
        LONG csaNum = InterlockedIncrement(&DevCtx->CsaSwitchCount);
        BOOLEAN stillSameAp = FALSE;

        (VOID)UkeWifiFreqToChannelAndBand(csaP.NewChanFreqMhz, &newCh, &newBand);

        KeAcquireSpinLock(&DevCtx->StateLock, &oldIrql);
        if (DevCtx->Connected && RtlEqualMemory(DevCtx->ConnectedBssid, csaP.Bssid, 6U)) {
            stillSameAp                   = TRUE;
            DevCtx->ConnectedFreqMhz      = csaP.NewChanFreqMhz;
            DevCtx->ConnectedCenter1Mhz   = csaRes.NewCenter1Mhz;
            DevCtx->ConnectedCenter2Mhz   = csaRes.NewCenter2Mhz;
            DevCtx->ConnectedChannel      = newCh;
            DevCtx->ConnectedBandId       = newBand;
            DevCtx->ConnectedPhyMode      = csaRes.NewPhyMode;
            DevCtx->ConnectedLinkSpeedKbps = newLinkKbps;
            DevCtx->ConnectedMissedScans  = 0U;
            connRssi                      = DevCtx->ConnectedRssi;
            InterlockedExchange64(&DevCtx->LastConnectedActivityUs, (LONG64)nowUs);
            /* PTK/GTK/IGTK and InstalledHwEncType remain intact across VDEV_RESTART! */
        }
        KeReleaseSpinLock(&DevCtx->StateLock, oldIrql);

        if (DevCtx->BssCache != NULL) {
            KeAcquireSpinLock(&DevCtx->BssLock, &oldIrql);
            (VOID)UkeWifiBssCacheUpdateChannel(DevCtx->BssCache, csaP.Bssid, csaP.NewChanFreqMhz, nowUs, hostTime100ns);
            KeReleaseSpinLock(&DevCtx->BssLock, oldIrql);
        }

        UkeWpssWifiWriteDiag(L"WifiCsaCount", (ULONG)csaNum);
        UkeWpssWifiWriteDiag(L"WifiConnFreq", csaP.NewChanFreqMhz);
        UkeWpssWifiWriteDiag(L"WifiConnCenter1", csaRes.NewCenter1Mhz);
        UkeWpssWifiWriteDiag(L"WifiConnCenter2", csaRes.NewCenter2Mhz);
        UkeWpssWifiWriteDiag(L"WifiConnPhyMode", csaRes.NewPhyMode);
        UkeWpssWifiWriteDiag(L"WifiConnLinkKbps", newLinkKbps);

        if (stillSameAp) {
            UkeWifiIndicateLinkState(DevCtx, PortId, csaP.Bssid, newLinkKbps, connRssi);
            UkeWifiUpdateAdapterLinkState(DevCtx, TRUE, (ULONG64)newLinkKbps * 1000ULL);
        }
        UkeWifiDumpDiag(DevCtx, "CSA_OK", csaP.NewChanFreqMhz, csaRes.NewPhyMode);
    } else {
        UkeWifiDumpDiag(DevCtx, "CSA_ERR", wmiErr, csaP.NewChanFreqMhz);
    }
}

/* WiFiCx can submit teardown tasks after self-managed I/O has suspended.
 * D0Exit, not self-managed suspend, closes this lane and drains every task. */
static BOOLEAN UkeWifiIsTeardown(UINT16 id)
{
    return id == UKE_WIFI_INTERNAL_HIBERNATE ||
           id == WDI_TASK_DISCONNECT || id == WDI_TASK_DOT11_RESET ||
           id == WDI_TASK_DELETE_PORT || id == WDI_TASK_CLOSE;
}

static VOID UkeWifiRetireCmd(_In_ PUKE_WIFI_DEV_CTX DevCtx, _In_ UKE_WIFI_CMD_NODE *Node)
{
    KIRQL irql;
    KeAcquireSpinLock(&DevCtx->CmdListLock, &irql);
    if (DevCtx->ActiveCmd == Node) {
        DevCtx->ActiveCmd = NULL;
        InterlockedExchange(&DevCtx->TeardownActive, 0L);
        InterlockedExchange(&DevCtx->TaskAbortRequested, 0L);
        UkeWpssRecord(DevCtx->Device, UkeLogFinish, Node->MessageId, Node->Header.TransactionId);
    }
    KeReleaseSpinLock(&DevCtx->CmdListLock, irql);
    if (Node->MessageId == UKE_WIFI_INTERNAL_HIBERNATE) {
        KeSetEvent(&DevCtx->HibernateDone, IO_NO_INCREMENT, FALSE);
    }
    if (Node->MessageId == WDI_TASK_CLOSE) {
        InterlockedDecrement(&DevCtx->CloseQueued);
    }
    ExFreePoolWithTag(Node, UKE_WIFI_POOL_TAG);
}

static VOID UkeWifiEvtCmdWorkItem(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(device);
    KIRQL oldIrql;

    KeAcquireSpinLock(&devCtx->CmdListLock, &oldIrql);
    if (devCtx->CmdWorkerActive ||
        InterlockedCompareExchange(&devCtx->D0Suspended, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) != 0L) {
        KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);
        return;
    }
    devCtx->CmdWorkerActive = TRUE;
    KeClearEvent(&devCtx->CmdIdleEvent);
    KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);

    for (;;) {
        UKE_WIFI_CMD_NODE *node = NULL;

        KeAcquireSpinLock(&devCtx->CmdListLock, &oldIrql);
        if (IsListEmpty(&devCtx->CmdListHead) ||
            InterlockedCompareExchange(&devCtx->ShutdownQuiesce, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->D0Suspended, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) != 0L) {
            devCtx->CmdWorkerActive = FALSE;
            KeSetEvent(&devCtx->CmdIdleEvent, IO_NO_INCREMENT, FALSE);
            KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);
            return;
        }
        PLIST_ENTRY entry = RemoveHeadList(&devCtx->CmdListHead);
        node = CONTAINING_RECORD(entry, UKE_WIFI_CMD_NODE, Link);
        NT_ASSERT(devCtx->QueueDepth != 0U && devCtx->ActiveCmd == NULL);
        --devCtx->QueueDepth;
        if (node->Generation != devCtx->Generation) {
            KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);
            if (node->PendingRequest) {
                WifiRequestComplete(node->PendingRequest, STATUS_CANCELLED, 0U);
            }
            UkeWifiRetireCmd(devCtx, node);
            continue;
        }
        devCtx->ActiveCmd = node;
        InterlockedExchange(&devCtx->TeardownActive, UkeWifiIsTeardown(node->MessageId));
        UkeWpssRecord(device, UkeLogTake, node->MessageId, node->Header.TransactionId);
        KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);

        /* Only a dequeued task gets a success M3 and therefore owns an M4.
         * Suspend/removal can cancel anything still queued as a pending M1. */
        if (node->IsTask && node->PendingRequest != NULL) {
            WIFIREQUEST request = node->PendingRequest;
            UINT outLen;
            WDI_MESSAGE_HEADER *header = (WDI_MESSAGE_HEADER *)WifiRequestGetInOutBuffer(request, NULL, &outLen);
            node->PendingRequest = NULL;
            if (header == NULL || outLen < sizeof(*header)) {
                WifiRequestSetBytesNeeded(request, (UINT)sizeof(*header));
                WifiRequestComplete(request, STATUS_BUFFER_TOO_SMALL, 0U);
                UkeWifiRetireCmd(devCtx, node);
                continue;
            }
            header->Status = NDIS_STATUS_SUCCESS;
            UkeWpssRecord(device, UkeLogAck, node->MessageId, node->Header.TransactionId);
            WifiRequestComplete(request, STATUS_SUCCESS, (UINT)sizeof(*header));
        }

        UkeWpssWifiWriteDiag(L"WifiCmdCount", (ULONG)InterlockedCompareExchange(&devCtx->CmdCount, 0L, 0L));
        UkeWpssWifiWriteDiag(L"WifiLastMsgId", (ULONG)node->MessageId);
        /* Breadcrumb before any handler can block: which WDI task is running. */
        UkeWpssWifiWriteDiag(L"WifiLastTask", (ULONG)node->MessageId);
        UkeWpssWifiWriteDiag(L"WifiTaskStep", 0x200U | ((ULONG)node->MessageId & 0xFFU));

        if (node->IsTask) {
            switch (node->MessageId) {
            case UKE_WIFI_INTERNAL_HIBERNATE:
                devCtx->HibernateStatus = UkeWifiDisconnectIfConnected(devCtx, 3U,
                    WDI_ASSOC_STATUS_DISASSOCIATE_BY_DEVICE_RESET) == NDIS_STATUS_SUCCESS
                    ? STATUS_SUCCESS : STATUS_DEVICE_HARDWARE_ERROR;
                break;
            case UKE_WIFI_INTERNAL_BOOT:
                (VOID)UkeWifiEnsureStackBooted(devCtx);
                break;
            case UKE_WIFI_INTERNAL_CSA_SWITCH:
                UkeWifiHandleInternalCsaSwitch(devCtx, node->Header.PortId);
                break;
            case WDI_TASK_OPEN:
                UkeWifiHandleTaskOpen(devCtx, node);
                break;
            case WDI_TASK_CLOSE:
                UkeWifiHandleTaskClose(devCtx, node);
                break;
            case WDI_TASK_CREATE_PORT:
                UkeWifiHandleTaskCreatePort(devCtx, node);
                break;
            case WDI_TASK_DELETE_PORT:
                UkeWifiHandleTaskDeletePort(devCtx, node);
                break;
            case WDI_TASK_DOT11_RESET:
                UkeWifiHandleTaskDot11Reset(devCtx, node);
                break;
            case WDI_TASK_SET_RADIO_STATE:
                UkeWifiHandleTaskSetRadioState(devCtx, node);
                break;
            case WDI_TASK_SCAN:
                UkeWifiHandleTaskScan(devCtx, node);
                break;
            case WDI_TASK_CONNECT:
                UkeWifiHandleTaskConnect(devCtx, node);
                break;
            case WDI_TASK_DISCONNECT:
                UkeWifiHandleTaskDisconnect(devCtx, node);
                break;
            case WDI_TASK_SET_READY_TO_RECEIVE_INDICATIONS:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_SET_READY_TO_RECEIVE_INDICATIONS_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_SUCCESS
                );
                break;
            case WDI_TASK_CHANGE_OPERATION_MODE:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_CHANGE_OPERATION_MODE_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_SUCCESS
                );
                break;
            case WDI_TASK_ROAM:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_ROAM_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_P2P_DISCOVER:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_P2P_DISCOVERY_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_START_AP:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_START_AP_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_STOP_AP:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_STOP_AP_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_SUCCESS
                );
                break;
            case WDI_TASK_SEND_AP_ASSOCIATION_RESPONSE:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_SEND_AP_ASSOCIATION_RESPONSE_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_P2P_SEND_REQUEST_ACTION_FRAME:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_P2P_SEND_REQUEST_ACTION_FRAME_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_P2P_SEND_RESPONSE_ACTION_FRAME:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_P2P_SEND_RESPONSE_ACTION_FRAME_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_SEND_REQUEST_ACTION_FRAME:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_SEND_REQUEST_ACTION_FRAME_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_SEND_RESPONSE_ACTION_FRAME:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_SEND_RESPONSE_ACTION_FRAME_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_IHV:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_IHV_TASK_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case WDI_TASK_REQUEST_FTM:
                UkeWifiSendEmptyTaskComplete(
                    devCtx->Device,
                    WDI_INDICATION_REQUEST_FTM_COMPLETE,
                    node->Header.PortId,
                    node->Header.TransactionId,
                    NDIS_STATUS_NOT_SUPPORTED
                );
                break;
            case UKE_WIFI_INTERNAL_AP_DEAUTH:
                UkeWifiDisconnectIfConnected(devCtx, 3U, WDI_ASSOC_STATUS_UNREACHABLE);
                break;
            default:
                break;
            }
        } else {
            UkeWifiHandlePropertySync(devCtx, node);
        }

        UkeWpssWifiWriteDiag(L"WifiTaskDone", (ULONG)node->MessageId);
        UkeWifiRetireCmd(devCtx, node);
    }
}

static BOOLEAN UkeWifiIsAsyncTaskMessageId(_In_ UINT16 MsgId)
{
    switch (MsgId) {
    case WDI_TASK_OPEN:
    case WDI_TASK_CLOSE:
    case WDI_TASK_CREATE_PORT:
    case WDI_TASK_DELETE_PORT:
    case WDI_TASK_DOT11_RESET:
    case WDI_TASK_SET_RADIO_STATE:
    case WDI_TASK_SCAN:
    case WDI_TASK_CONNECT:
    case WDI_TASK_DISCONNECT:
    case WDI_TASK_SET_READY_TO_RECEIVE_INDICATIONS:
    case WDI_TASK_CHANGE_OPERATION_MODE:
    case WDI_TASK_ROAM:
    case WDI_TASK_P2P_DISCOVER:
    case WDI_TASK_START_AP:
    case WDI_TASK_STOP_AP:
    case WDI_TASK_SEND_AP_ASSOCIATION_RESPONSE:
    case WDI_TASK_P2P_SEND_REQUEST_ACTION_FRAME:
    case WDI_TASK_P2P_SEND_RESPONSE_ACTION_FRAME:
    case WDI_TASK_SEND_REQUEST_ACTION_FRAME:
    case WDI_TASK_SEND_RESPONSE_ACTION_FRAME:
    case WDI_TASK_IHV:
    case WDI_TASK_REQUEST_FTM:
        return TRUE;
    default:
        return FALSE;
    }
}

/* An unacknowledged task still has a valid WiFiCx command buffer. Reject
 * it in M3 without turning a normal task cancellation into a transport
 * failure. A rejected task does not own a subsequent M4 indication. */
static VOID UkeWifiRejectTask(WIFIREQUEST request)
{
    UINT outLen;
    WDI_MESSAGE_HEADER *header = (WDI_MESSAGE_HEADER *)WifiRequestGetInOutBuffer(request, NULL, &outLen);
    NT_ASSERT(header && outLen >= sizeof(*header));
    header->Status = NDIS_STATUS_REQUEST_ABORTED;
    WifiRequestComplete(request, STATUS_SUCCESS, (UINT)sizeof(*header));
}

static BOOLEAN UkeWifiMatchesAbort(const UKE_WIFI_CMD_NODE *node,
                                   const WDI_CANCEL_PARAMETERS_STRUCT *cancel)
{
    return node != NULL && node->IsTask &&
           UkeWifiAbortMatches(node->MessageId, WDI_DEFINE_OID(node->MessageId),
               node->Header.TransactionId, node->Header.PortId, cancel->OriginalTaskOID,
               cancel->OriginalTransactionId, cancel->OriginalPortId);
}

static NDIS_STATUS UkeWifiAbortTask(PUKE_WIFI_DEV_CTX ctx, const UINT8 *payload, UINT32 length)
{
    WDI_TASK_ABORT_PARAMETERS abortTask;
    TLV_CONTEXT tlv;
    KIRQL irql;
    UKE_WIFI_CMD_NODE *pending = NULL;
    UkeWifiInitTlvCtx(ctx, &tlv);
    NDIS_STATUS status = ParseWdiAbortTaskToIhv(length, payload, &tlv, &abortTask);
    if (status != NDIS_STATUS_SUCCESS) {
        return status;
    }
    KeAcquireSpinLock(&ctx->CmdListLock, &irql);
    if (UkeWifiMatchesAbort(ctx->ActiveCmd, &abortTask.CancelParameters)) {
        InterlockedExchange(&ctx->TaskAbortRequested, 1L);
        KeSetEvent(&ctx->SaeParamsEvent, IO_NO_INCREMENT, FALSE);
    } else {
        for (PLIST_ENTRY link = ctx->CmdListHead.Flink; link != &ctx->CmdListHead; link = link->Flink) {
            UKE_WIFI_CMD_NODE *item = CONTAINING_RECORD(link, UKE_WIFI_CMD_NODE, Link);
            if (item->PendingRequest && UkeWifiMatchesAbort(item, &abortTask.CancelParameters)) {
                RemoveEntryList(link);
                --ctx->QueueDepth;
                pending = item;
                break;
            }
        }
    }
    KeReleaseSpinLock(&ctx->CmdListLock, irql);
    UkeWpssRecord(ctx->Device, UkeLogAbort, abortTask.CancelParameters.OriginalTaskOID,
                  abortTask.CancelParameters.OriginalTransactionId);
    if (pending) {
        UkeWifiRejectTask(pending->PendingRequest);
        UkeWifiRetireCmd(ctx, pending);
    }
    return NDIS_STATUS_SUCCESS;
}

static VOID NTAPI UkeWifiEvtSendCommand(_In_ WDFDEVICE Device, _In_ WIFIREQUEST SendRequest)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    UINT16 msgId = WifiRequestGetMessageId(SendRequest);
    UINT inLen = 0U;
    UINT outLen = 0U;
    PVOID buf = WifiRequestGetInOutBuffer(SendRequest, &inLen, &outLen);
    BOOLEAN isTask = UkeWifiIsAsyncTaskMessageId(msgId);
    UINT32 payloadLen;
    SIZE_T nodeBytes;
    UKE_WIFI_CMD_NODE *node;
    KIRQL oldIrql;

    InterlockedIncrement(&devCtx->CmdCount);
    UkeWpssRecord(Device, UkeLogReceive, msgId, outLen);

    if (buf == NULL || inLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(SendRequest, STATUS_INVALID_PARAMETER, 0U);
        return;
    }

    payloadLen = (UINT32)(inLen - sizeof(WDI_MESSAGE_HEADER));
    if (payloadLen > UKE_WIFI_MAX_CMD_BUF) {
        WifiRequestComplete(SendRequest, STATUS_INVALID_BUFFER_SIZE, 0U);
        return;
    }

    if (outLen < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestSetBytesNeeded(SendRequest, (UINT)sizeof(WDI_MESSAGE_HEADER));
        WifiRequestComplete(SendRequest, STATUS_BUFFER_TOO_SMALL, 0U);
        return;
    }
    if (devCtx->Releasing) {
        /* WiFiCx can send a final DOT11_RESET after surprise removal. Give
         * tasks a terminal WDI response without touching a removed device. */
        if (isTask) {
            UkeWifiRejectTask(SendRequest);
        } else {
            WifiRequestComplete(SendRequest, STATUS_DEVICE_REMOVED, 0U);
        }
        return;
    }
    /* Statistics have no firmware implementation. Finish the property
     * with the same WDI status even while a resume boot owns the worker. */
    if (msgId == WDI_GET_STATISTICS) {
        WDI_MESSAGE_HEADER *hdr = (WDI_MESSAGE_HEADER *)buf;
        hdr->Status = NDIS_STATUS_NOT_SUPPORTED;
        WifiRequestComplete(SendRequest, STATUS_SUCCESS, (UINT)sizeof(*hdr));
        return;
    }
    /* Power and abort must not wait behind the task they are stopping. */
    if (msgId == WDI_SET_POWER_STATE || msgId == WDI_ABORT_TASK) {
        WDI_MESSAGE_HEADER *hdr = (WDI_MESSAGE_HEADER *)buf;
        if (msgId == WDI_ABORT_TASK) {
            hdr->Status = UkeWifiAbortTask(devCtx, (const UINT8 *)(hdr + 1), payloadLen);
        } else {
            UkeWpssRecord(Device, UkeLogPower, msgId, hdr->TransactionId);
            hdr->Status = NDIS_STATUS_SUCCESS;
        }
        WifiRequestComplete(SendRequest, STATUS_SUCCESS, (UINT)sizeof(*hdr));
        return;
    }
    if (devCtx->D0Suspended || (devCtx->Suspending && !UkeWifiIsTeardown(msgId))) {
        if (isTask) {
            UkeWifiRejectTask(SendRequest);
        } else {
            WifiRequestComplete(SendRequest, STATUS_DEVICE_NOT_READY, 0U);
        }
        return;
    }

    /*
     * WDI_SET_SAE_AUTH_PARAMS arrives WHILE WDI_TASK_CONNECT is running on
     * CmdWorkItem, so queueing it behind CmdWorkItem would deadlock. Parse and
     * deliver it synchronously into DevCtx->SaeInbox, then signal SaeParamsEvent.
     */
    if (msgId == WDI_SET_SAE_AUTH_PARAMS) {
        WDI_MESSAGE_HEADER *hdr = (WDI_MESSAGE_HEADER *)buf;
        TLV_CONTEXT tlvCtx;
        WDI_SET_SAE_AUTH_PARAMS_COMMAND saeCmd;
        NDIS_STATUS saeStatus = NDIS_STATUS_FAILURE;

        UkeWifiInitTlvCtx(devCtx, &tlvCtx);
        if (devCtx->SaeInbox != NULL &&
            payloadLen > 0U &&
            ParseWdiSetSaeAuthParamsToIhv(
                payloadLen,
                (const UINT8 *)buf + sizeof(WDI_MESSAGE_HEADER),
                &tlvCtx,
                &saeCmd) == NDIS_STATUS_SUCCESS) {
            KeAcquireSpinLock(&devCtx->SaeLock, &oldIrql);
            RtlZeroMemory(devCtx->SaeInbox, sizeof(*devCtx->SaeInbox));
            devCtx->SaeInbox->Valid       = TRUE;
            devCtx->SaeInbox->RequestType = saeCmd.SAERequestType;
            devCtx->SaeInbox->SaeStatus   = saeCmd.Optional.SAEStatus_IsPresent ? saeCmd.SAEStatus : WDI_SAE_STATUS_SUCCESS;
            RtlCopyMemory(devCtx->SaeInbox->Bssid, saeCmd.BssId.Address, 6U);

            if (saeCmd.Optional.SAECommitParams_IsPresent) {
                devCtx->SaeInbox->FiniteCyclicGroup = saeCmd.SAECommitParams.FiniteCyclicGroup;
                devCtx->SaeInbox->CommitStatusCode  = saeCmd.SAECommitParams.StatusCode;
                if (saeCmd.SAECommitParams.Optional.Scalar_IsPresent &&
                    saeCmd.SAECommitParams.Scalar.pElements != NULL &&
                    saeCmd.SAECommitParams.Scalar.ElementCount <= sizeof(devCtx->SaeInbox->Scalar)) {
                    devCtx->SaeInbox->ScalarLen = (UINT16)saeCmd.SAECommitParams.Scalar.ElementCount;
                    RtlCopyMemory(devCtx->SaeInbox->Scalar, saeCmd.SAECommitParams.Scalar.pElements, devCtx->SaeInbox->ScalarLen);
                }
                if (saeCmd.SAECommitParams.Optional.Element_IsPresent &&
                    saeCmd.SAECommitParams.Element.pElements != NULL &&
                    saeCmd.SAECommitParams.Element.ElementCount <= sizeof(devCtx->SaeInbox->Element)) {
                    devCtx->SaeInbox->ElementLen = (UINT16)saeCmd.SAECommitParams.Element.ElementCount;
                    RtlCopyMemory(devCtx->SaeInbox->Element, saeCmd.SAECommitParams.Element.pElements, devCtx->SaeInbox->ElementLen);
                }
                if (saeCmd.SAECommitParams.Optional.AntiCloggingToken_IsPresent &&
                    saeCmd.SAECommitParams.AntiCloggingToken.pElements != NULL &&
                    saeCmd.SAECommitParams.AntiCloggingToken.ElementCount <= sizeof(devCtx->SaeInbox->AntiClogging)) {
                    devCtx->SaeInbox->AntiCloggingLen = (UINT16)saeCmd.SAECommitParams.AntiCloggingToken.ElementCount;
                    RtlCopyMemory(devCtx->SaeInbox->AntiClogging, saeCmd.SAECommitParams.AntiCloggingToken.pElements, devCtx->SaeInbox->AntiCloggingLen);
                }
                if (saeCmd.SAECommitParams.Optional.RejectedGroups_IsPresent &&
                    saeCmd.SAECommitParams.RejectedGroups.pElements != NULL &&
                    saeCmd.SAECommitParams.RejectedGroups.ElementCount <= sizeof(devCtx->SaeInbox->RejectedGroups)) {
                    devCtx->SaeInbox->RejectedGroupsLen = (UINT16)saeCmd.SAECommitParams.RejectedGroups.ElementCount;
                    RtlCopyMemory(devCtx->SaeInbox->RejectedGroups, saeCmd.SAECommitParams.RejectedGroups.pElements, devCtx->SaeInbox->RejectedGroupsLen);
                }
            }

            if (saeCmd.Optional.SAEConfirmParams_IsPresent) {
                devCtx->SaeInbox->SendConfirm = saeCmd.SAEConfirmParams.SendConfirm;
                if (saeCmd.SAEConfirmParams.Confirm.pElements != NULL &&
                    saeCmd.SAEConfirmParams.Confirm.ElementCount <= sizeof(devCtx->SaeInbox->Confirm)) {
                    devCtx->SaeInbox->ConfirmLen = (UINT16)saeCmd.SAEConfirmParams.Confirm.ElementCount;
                    RtlCopyMemory(devCtx->SaeInbox->Confirm, saeCmd.SAEConfirmParams.Confirm.pElements, devCtx->SaeInbox->ConfirmLen);
                }
            }
            KeReleaseSpinLock(&devCtx->SaeLock, oldIrql);

            KeSetEvent(&devCtx->SaeParamsEvent, IO_NO_INCREMENT, FALSE);
            saeStatus = NDIS_STATUS_SUCCESS;
        }

        hdr->Status = saeStatus;
        WifiRequestComplete(SendRequest, STATUS_SUCCESS, (UINT)sizeof(WDI_MESSAGE_HEADER));
        return;
    }

    nodeBytes = FIELD_OFFSET(UKE_WIFI_CMD_NODE, Payload) + (SIZE_T)(payloadLen > 0U ? payloadLen : 1U);
    node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, nodeBytes, UKE_WIFI_POOL_TAG);
    if (node == NULL) {
        WifiRequestComplete(SendRequest, STATUS_INSUFFICIENT_RESOURCES, 0U);
        return;
    }
    RtlZeroMemory(node, nodeBytes);

    node->MessageId  = msgId;
    node->IsTask     = isTask;
    node->PayloadLen = payloadLen;
    RtlCopyMemory(&node->Header, buf, sizeof(WDI_MESSAGE_HEADER));
    if (payloadLen > 0U) {
        RtlCopyMemory(node->Payload, (const UINT8 *)buf + sizeof(WDI_MESSAGE_HEADER), payloadLen);
    }

    node->PendingRequest = SendRequest;
    KeAcquireSpinLock(&devCtx->CmdListLock, &oldIrql);
    if (devCtx->ShutdownQuiesce || (devCtx->Suspending && !UkeWifiIsTeardown(msgId)) ||
        InterlockedCompareExchange(&devCtx->D0Suspended, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) != 0L) {
        KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);
        ExFreePoolWithTag(node, UKE_WIFI_POOL_TAG);
        if (isTask) {
            UkeWifiRejectTask(SendRequest);
        } else {
            WifiRequestComplete(SendRequest, STATUS_DEVICE_NOT_READY, 0U);
        }
        return;
    }
    if (msgId == WDI_TASK_CLOSE) {
        /* Interrupt a scan or SAE wait before the worker takes the close. */
        InterlockedIncrement(&devCtx->CloseQueued);
        KeSetEvent(&devCtx->SaeParamsEvent, IO_NO_INCREMENT, FALSE);
    }
    if (devCtx->CmdHistCount < 16U) {
        devCtx->CmdHist[devCtx->CmdHistCount++] = msgId;
    } else {
        RtlMoveMemory(&devCtx->CmdHist[0], &devCtx->CmdHist[1], 15U * sizeof(UINT16));
        devCtx->CmdHist[15] = msgId;
    }
    node->Generation = devCtx->Generation;
    ++devCtx->QueueDepth;
    UkeWpssRecord(Device, UkeLogQueue, msgId, devCtx->QueueDepth);
    InsertTailList(&devCtx->CmdListHead, &node->Link);
    KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);

    WdfWorkItemEnqueue(devCtx->CmdWorkItem);
}

/* =========================================================================
 * NetAdapterCx 2.5 TX / RX Packet Queues (IRQL <= DISPATCH_LEVEL)
 * ========================================================================= */

static void NTAPI UkeWifiEvtTxQueueAdvance(_In_ NETPACKETQUEUE PacketQueue)
{
    PUKE_WIFI_TX_QUEUE_CTX txCtx = UkeWifiGetTxQueueCtx(PacketQueue);
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(txCtx->Device);
    InterlockedOr(&devCtx->QueueFlags, 0x08L);
    NET_RING *pktRing = NetRingCollectionGetPacketRing(txCtx->Rings);
    NET_RING *fragRing = NetRingCollectionGetFragmentRing(txCtx->Rings);
    UINT32 pktIdx = pktRing->BeginIndex;
    UINT32 endIdx = pktRing->EndIndex;

    BOOLEAN connected;
    UINT8 peerBssid[6];
    UINT8 ptkInstalled;
    UINT8 installedHwEnc;
    UINT32 exCount;
    UKE_WIFI_EXEMPTION_ENTRY exemptions[16];
    KIRQL oldIrql;

    KeAcquireSpinLock(&devCtx->StateLock, &oldIrql);
    connected      = devCtx->Connected;
    RtlCopyMemory(peerBssid, devCtx->ConnectedBssid, 6U);
    ptkInstalled   = devCtx->PtkInstalled;
    installedHwEnc = devCtx->InstalledHwEncType;
    exCount        = devCtx->PrivacyExemptionCount;
    if (exCount > 16U) {
        exCount = 16U;
    }
    if (exCount > 0U) {
        RtlCopyMemory(exemptions, devCtx->PrivacyExemptions, exCount * sizeof(exemptions[0]));
    }
    KeReleaseSpinLock(&devCtx->StateLock, oldIrql);

    while (pktIdx != endIdx) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pktRing, pktIdx);
        UINT32 fragIdx = pkt->FragmentIndex;
        UINT16 f;
        UINT32 totalLen = 0U;

        if (!pkt->Ignore && pkt->FragmentCount > 0U) {
            if (connected) {
                for (f = 0U; f < pkt->FragmentCount; ++f) {
                    UINT32 curFrag = NetRingAdvanceIndex(fragRing, fragIdx, (INT32)f);
                    NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fragRing, curFrag);
                    UINT32 flen = (UINT32)frag->ValidLength;
                    if (flen > 0U && totalLen + flen <= UKE_WIFI_TX_MAX_FRAME_BYTES) {
                        void *va = NetExtensionGetFragmentVirtualAddressOffset(frag, &txCtx->VirtualAddrExt, curFrag);
                        if (va != NULL) {
                            RtlCopyMemory(txCtx->TxScratch + totalLen, va, flen);
                            totalLen += flen;
                        }
                    }
                }

                if (totalLen >= 32U) {
                    UINT32 ethLen = 0U;
                    if (UkeWifi80211DataToEth(
                            txCtx->TxScratch,
                            totalLen,
                            txCtx->EthScratch,
                            (UINT32)sizeof(txCtx->EthScratch),
                            &ethLen) != 0 &&
                        ethLen >= 14U) {
                        UINT8 exemption = UKE_WIFI_EXEMPT_NO_EXEMPTION;
                        UINT8 hwEnc;
                        NTSTATUS txStatus;

                        if (txCtx->HasExemptionExt) {
                            NET_PACKET_WIFI_EXEMPTION_ACTION *ex = WifiExtensionGetExemptionAction(&txCtx->ExemptionExt, pktIdx);
                            if (ex != NULL) {
                                exemption = ex->ExemptionAction;
                            }
                        }

                        hwEnc = UkeWifiSelectTxEncryptTypeEx(
                            txCtx->EthScratch,
                            ethLen,
                            ptkInstalled,
                            installedHwEnc,
                            exemption,
                            (exCount > 0U) ? exemptions : NULL,
                            exCount
                        );

                        txStatus = UkeWpssWifiTransmitEthFrame(
                            txCtx->Device,
                            txCtx->EthScratch,
                            ethLen,
                            peerBssid,
                            0U,
                            hwEnc,
                            0U,
                            NULL
                        );
                        if (NT_SUCCESS(txStatus)) {
                            InterlockedIncrement(&devCtx->TxFramesOk);
                        } else {
                            InterlockedIncrement(&devCtx->TxFramesDrop);
                        }
                    }
                }
            }

            /* Only advance fragment ring when packet is NOT ignored (FragmentIndex is undefined if Ignore==1!) */
            fragRing->BeginIndex = NetRingAdvanceIndex(fragRing, fragIdx, (INT32)pkt->FragmentCount);
        }

        pktIdx = NetRingIncrementIndex(pktRing, pktIdx);
    }

    pktRing->BeginIndex = pktIdx;
    pktRing->NextIndex  = pktIdx;
    fragRing->NextIndex = fragRing->BeginIndex;
}

static void NTAPI UkeWifiEvtTxQueueCancel(_In_ NETPACKETQUEUE PacketQueue)
{
    PUKE_WIFI_TX_QUEUE_CTX txCtx = UkeWifiGetTxQueueCtx(PacketQueue);
    NET_RING *pktRing = NetRingCollectionGetPacketRing(txCtx->Rings);
    NET_RING *fragRing = NetRingCollectionGetFragmentRing(txCtx->Rings);

    while (pktRing->BeginIndex != pktRing->EndIndex) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pktRing, pktRing->BeginIndex);
        pkt->Ignore = 1U;
        pktRing->BeginIndex = NetRingIncrementIndex(pktRing, pktRing->BeginIndex);
    }
    pktRing->NextIndex   = pktRing->BeginIndex;
    fragRing->BeginIndex = fragRing->EndIndex;
    fragRing->NextIndex  = fragRing->BeginIndex;
    UkeWpssRecord(txCtx->Device, UkeLogTxCancel, pktRing->BeginIndex, fragRing->BeginIndex);
}

static void NTAPI UkeWifiEvtTxQueueSetNotificationEnabled(
    _In_ NETPACKETQUEUE PacketQueue,
    _In_ BOOLEAN NotificationEnabled
)
{
    PUKE_WIFI_TX_QUEUE_CTX txCtx = UkeWifiGetTxQueueCtx(PacketQueue);
    if (txCtx != NULL && txCtx->Device != NULL) {
        PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(txCtx->Device);
        InterlockedOr(&devCtx->QueueFlags, NotificationEnabled ? 0x20L : 0x40L);
    }
}

static void NTAPI UkeWifiEvtRxQueueAdvance(_In_ NETPACKETQUEUE PacketQueue)
{
    PUKE_WIFI_RX_QUEUE_CTX rxCtx = UkeWifiGetRxQueueCtx(PacketQueue);
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(rxCtx->Device);
    InterlockedOr(&devCtx->QueueFlags, 0x10L);
    NET_RING *pktRing = NetRingCollectionGetPacketRing(rxCtx->Rings);
    NET_RING *fragRing = NetRingCollectionGetFragmentRing(rxCtx->Rings);
    UINT8 curBssid[6];
    KIRQL stateIrql;

    if (devCtx->RxRing == NULL) {
        return;
    }

    KeAcquireSpinLock(&devCtx->StateLock, &stateIrql);
    RtlCopyMemory(curBssid, devCtx->ConnectedBssid, 6U);
    KeReleaseSpinLock(&devCtx->StateLock, stateIrql);

    while (pktRing->BeginIndex != pktRing->EndIndex && fragRing->BeginIndex != fragRing->EndIndex) {
        NET_FRAGMENT *frag = NetRingGetFragmentAtIndex(fragRing, fragRing->BeginIndex);
        NET_FRAGMENT_VIRTUAL_ADDRESS *fva = NetExtensionGetFragmentVirtualAddress(&rxCtx->VirtualAddrExt, fragRing->BeginIndex);
        UINT32 cap = (UINT32)frag->Capacity;
        UINT32 poppedLen = 0U;
        UINT32 dot11Len = 0U;
        int got = 0;
        KIRQL oldIrql;

        if (fva == NULL || fva->VirtualAddress == NULL || cap < 32U) {
            break;
        }

        KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
        got = UkeWifiRxRingPop(devCtx->RxRing, rxCtx->RxScratch, (UINT32)sizeof(rxCtx->RxScratch), &poppedLen);
        KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);

        if (got == 0 || poppedLen < 14U) {
            break;
        }

        if (UkeWifiEthTo80211Data(
                rxCtx->RxScratch,
                poppedLen,
                curBssid,
                rxCtx->RxSeqNum++,
                (UINT8 *)fva->VirtualAddress,
                cap,
                &dot11Len) == 0 ||
            dot11Len < 32U) {
            continue;
        }

        frag->Offset      = 0U;
        frag->ValidLength = dot11Len;

        NET_PACKET *pkt = NetRingGetPacketAtIndex(pktRing, pktRing->BeginIndex);
        /* Leave Layout zeroed so NetAdapterCx NxInitializePacketLayout -> Layer2::ParseIeee80211Layout fills L2/L3/L4 cleanly */
        RtlZeroMemory(&pkt->Layout, sizeof(pkt->Layout));
        pkt->FragmentIndex = fragRing->BeginIndex;
        pkt->FragmentCount = 1U;
        pkt->Ignore        = 0U;

        fragRing->BeginIndex = NetRingIncrementIndex(fragRing, fragRing->BeginIndex);
        fragRing->NextIndex  = fragRing->BeginIndex;
        pktRing->BeginIndex  = NetRingIncrementIndex(pktRing, pktRing->BeginIndex);
        pktRing->NextIndex   = pktRing->BeginIndex;
        InterlockedIncrement(&devCtx->RxFramesDelivered);
    }
}

static void NTAPI UkeWifiEvtRxQueueCancel(_In_ NETPACKETQUEUE PacketQueue)
{
    PUKE_WIFI_RX_QUEUE_CTX rxCtx = UkeWifiGetRxQueueCtx(PacketQueue);
    NET_RING *pktRing = NetRingCollectionGetPacketRing(rxCtx->Rings);
    NET_RING *fragRing = NetRingCollectionGetFragmentRing(rxCtx->Rings);

    while (pktRing->BeginIndex != pktRing->EndIndex) {
        NET_PACKET *pkt = NetRingGetPacketAtIndex(pktRing, pktRing->BeginIndex);
        pkt->Ignore = 1U;
        pkt->FragmentCount = 0U;
        pktRing->BeginIndex = NetRingIncrementIndex(pktRing, pktRing->BeginIndex);
    }
    pktRing->NextIndex = pktRing->BeginIndex;
    fragRing->BeginIndex = fragRing->EndIndex;
    fragRing->NextIndex = fragRing->BeginIndex;
    InterlockedExchange(&rxCtx->NotificationEnabled, 0L);
    UkeWpssRecord(rxCtx->Device, UkeLogRxCancel, pktRing->BeginIndex, fragRing->BeginIndex);
}

static void NTAPI UkeWifiEvtRxQueueSetNotificationEnabled(
    _In_ NETPACKETQUEUE PacketQueue,
    _In_ BOOLEAN NotificationEnabled
)
{
    PUKE_WIFI_RX_QUEUE_CTX rxCtx = UkeWifiGetRxQueueCtx(PacketQueue);
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(rxCtx->Device);
    InterlockedOr(&devCtx->QueueFlags, 0x10L);

    InterlockedExchange(&rxCtx->NotificationEnabled, NotificationEnabled ? 1L : 0L);
    if (NotificationEnabled) {
        InterlockedOr(&devCtx->QueueFlags, 0x04L);
    }

    if (NotificationEnabled && devCtx->RxRing != NULL) {
        KIRQL oldIrql;
        UINT32 pending;
        KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
        pending = UkeWifiRxRingCount(devCtx->RxRing);
        KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);
        if (pending > 0U) {
            NetRxQueueNotifyMoreReceivedPacketsAvailable(PacketQueue);
        }
    }
}

static VOID NTAPI UkeWifiEvtTxQueueCleanup(_In_ WDFOBJECT QueueObject)
{
    PUKE_WIFI_TX_QUEUE_CTX txCtx = UkeWifiGetTxQueueCtx((NETPACKETQUEUE)QueueObject);
    if (txCtx != NULL && txCtx->Adapter != NULL) {
        PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx(txCtx->Adapter);
        if (adapCtx != NULL && adapCtx->TxQueue == (NETPACKETQUEUE)QueueObject) {
            adapCtx->TxQueue = NULL;
        }
    }
}

static VOID NTAPI UkeWifiEvtRxQueueCleanup(_In_ WDFOBJECT QueueObject)
{
    PUKE_WIFI_RX_QUEUE_CTX rxCtx = UkeWifiGetRxQueueCtx((NETPACKETQUEUE)QueueObject);
    if (rxCtx != NULL && rxCtx->Device != NULL && rxCtx->Adapter != NULL) {
        PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(rxCtx->Device);
        PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx(rxCtx->Adapter);
        KIRQL oldIrql;

        InterlockedExchange(&rxCtx->NotificationEnabled, 0L);
        if (devCtx != NULL) {
            KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
            if (adapCtx != NULL && adapCtx->RxQueue == (NETPACKETQUEUE)QueueObject) {
                adapCtx->RxQueue = NULL;
            }
            KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);
        }
    }
}

static VOID NTAPI UkeWifiEvtAdapterCleanup(_In_ WDFOBJECT AdapterObject)
{
    PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx((NETADAPTER)AdapterObject);
    if (adapCtx != NULL && adapCtx->Device != NULL) {
        PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(adapCtx->Device);
        if (devCtx != NULL) {
            KIRQL oldIrql;
            KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
            adapCtx->RxQueue = NULL;
            if (devCtx->StaAdapter == (NETADAPTER)AdapterObject) {
                devCtx->StaAdapter = NULL;
                UkeWifiForgetLoss(&devCtx->PendingLoss);
                InterlockedIncrement(&devCtx->AdapterGeneration);
            }
            KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);
        }
    }
}

static NTSTATUS NTAPI UkeWifiEvtCreateTxQueue(
    _In_ NETADAPTER Adapter,
    _Inout_ NETTXQUEUE_INIT *TxQueueInit
)
{
    PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx(Adapter);
    NET_PACKET_QUEUE_CONFIG cfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETPACKETQUEUE queue = NULL;
    PUKE_WIFI_TX_QUEUE_CTX txCtx;
    NET_EXTENSION_QUERY query;
    NTSTATUS status;

    NET_PACKET_QUEUE_CONFIG_INIT(
        &cfg,
        UkeWifiEvtTxQueueAdvance,
        UkeWifiEvtTxQueueSetNotificationEnabled,
        UkeWifiEvtTxQueueCancel
    );

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_WIFI_TX_QUEUE_CTX);
    attrs.EvtCleanupCallback = UkeWifiEvtTxQueueCleanup;
    status = NetTxQueueCreate(TxQueueInit, &attrs, &cfg, &queue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    txCtx = UkeWifiGetTxQueueCtx(queue);
    RtlZeroMemory(txCtx, sizeof(*txCtx));
    txCtx->Device  = adapCtx->Device;
    txCtx->Adapter = Adapter;
    txCtx->Rings   = NetTxQueueGetRingCollection(queue);

    NET_EXTENSION_QUERY_INIT(
        &query,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
        NetExtensionTypeFragment
    );
    NetTxQueueGetExtension(queue, &query, &txCtx->VirtualAddrExt);

    NET_EXTENSION_QUERY_INIT(
        &query,
        NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_NAME,
        NET_PACKET_EXTENSION_WIFI_EXEMPTION_ACTION_VERSION_1,
        NetExtensionTypePacket
    );
    NetTxQueueGetExtension(queue, &query, &txCtx->ExemptionExt);
    txCtx->HasExemptionExt = (txCtx->ExemptionExt.Enabled != FALSE) ? TRUE : FALSE;

    adapCtx->TxQueue = queue;
    InterlockedOr(&UkeWifiGetDevCtx(adapCtx->Device)->QueueFlags, 0x01L);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI UkeWifiEvtCreateRxQueue(
    _In_ NETADAPTER Adapter,
    _Inout_ NETRXQUEUE_INIT *RxQueueInit
)
{
    PUKE_WIFI_ADAPTER_CTX adapCtx = UkeWifiGetAdapterCtx(Adapter);
    NET_PACKET_QUEUE_CONFIG cfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETPACKETQUEUE queue = NULL;
    PUKE_WIFI_RX_QUEUE_CTX rxCtx;
    NET_EXTENSION_QUERY query;
    NTSTATUS status;

    NET_PACKET_QUEUE_CONFIG_INIT(
        &cfg,
        UkeWifiEvtRxQueueAdvance,
        UkeWifiEvtRxQueueSetNotificationEnabled,
        UkeWifiEvtRxQueueCancel
    );

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_WIFI_RX_QUEUE_CTX);
    attrs.EvtCleanupCallback = UkeWifiEvtRxQueueCleanup;
    status = NetRxQueueCreate(RxQueueInit, &attrs, &cfg, &queue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    rxCtx = UkeWifiGetRxQueueCtx(queue);
    RtlZeroMemory(rxCtx, sizeof(*rxCtx));
    rxCtx->Device  = adapCtx->Device;
    rxCtx->Adapter = Adapter;
    rxCtx->Rings   = NetRxQueueGetRingCollection(queue);

    NET_EXTENSION_QUERY_INIT(
        &query,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
        NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1,
        NetExtensionTypeFragment
    );
    NetRxQueueGetExtension(queue, &query, &rxCtx->VirtualAddrExt);

    {
        PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(adapCtx->Device);
        KIRQL oldIrql;
        KeAcquireSpinLock(&devCtx->RxRingLock, &oldIrql);
        adapCtx->RxQueue = queue;
        KeReleaseSpinLock(&devCtx->RxRingLock, oldIrql);
        InterlockedOr(&devCtx->QueueFlags, 0x02L);
    }
    return STATUS_SUCCESS;
}

/* =========================================================================
 * WiFiCx Adapter Creation & Static Capability Registration
 * ========================================================================= */

static void NTAPI UkeWifiEvtSetReceiveFilter(
    _In_ NETADAPTER Adapter,
    _In_ NETRECEIVEFILTER ReceiveFilter
)
{
    UNREFERENCED_PARAMETER(Adapter);
    UNREFERENCED_PARAMETER(ReceiveFilter);
}

static NTSTATUS NTAPI UkeWifiEvtCreateAdapter(
    _In_ WDFDEVICE Device,
    _Inout_ NETADAPTER_INIT *AdapterInit
)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    NET_ADAPTER_DATAPATH_CALLBACKS dpCallbacks;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETADAPTER adapter = NULL;
    PUKE_WIFI_ADAPTER_CTX adapCtx;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES llCaps;
    NET_ADAPTER_LINK_LAYER_ADDRESS macAddr;
    NET_ADAPTER_TX_CAPABILITIES txCaps;
    NET_ADAPTER_RX_CAPABILITIES rxCaps;
    NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES rfCaps;
    NET_ADAPTER_LINK_STATE linkState;
    NTSTATUS status;

    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(
        &dpCallbacks,
        UkeWifiEvtCreateTxQueue,
        UkeWifiEvtCreateRxQueue
    );
    NetAdapterInitSetDatapathCallbacks(AdapterInit, &dpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_WIFI_ADAPTER_CTX);
    attrs.EvtCleanupCallback = UkeWifiEvtAdapterCleanup;
    status = NetAdapterCreate(AdapterInit, &attrs, &adapter);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    adapCtx = UkeWifiGetAdapterCtx(adapter);
    RtlZeroMemory(adapCtx, sizeof(*adapCtx));
    adapCtx->Device  = Device;
    adapCtx->Adapter = adapter;

    status = WifiAdapterInitialize(adapter);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&llCaps, 2882300000ULL, 2882300000ULL);
    NetAdapterSetLinkLayerCapabilities(adapter, &llCaps);
    NetAdapterSetLinkLayerMtuSize(adapter, 1500U);

    UkeWpssWifiGetPermanentMac(Device, devCtx->PermanentMac);
    NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&macAddr, 6U, devCtx->PermanentMac);
    NetAdapterSetPermanentLinkLayerAddress(adapter, &macAddr);
    NetAdapterSetCurrentLinkLayerAddress(adapter, &macAddr);

    NET_ADAPTER_TX_CAPABILITIES_INIT(&txCaps, 1U);
    txCaps.MappingRequirement = NetMemoryMappingRequirementNone;
    txCaps.FragmentRingNumberOfElementsHint = 512U;

    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rxCaps, UKE_WIFI_RX_MAX_FRAME_BYTES, 1U);
    rxCaps.FragmentRingNumberOfElementsHint = 512U;

    NetAdapterSetDataPathCapabilities(adapter, &txCaps, &rxCaps);

    NET_ADAPTER_RECEIVE_FILTER_CAPABILITIES_INIT(&rfCaps, UkeWifiEvtSetReceiveFilter);
    rfCaps.SupportedPacketFilters =
        NetPacketFilterFlagDirected |
        NetPacketFilterFlagMulticast |
        NetPacketFilterFlagAllMulticast |
        NetPacketFilterFlagBroadcast |
        NetPacketFilterFlagPromiscuous;
    rfCaps.MaximumMulticastAddresses = 32U;
    NetAdapterSetReceiveFilterCapabilities(adapter, &rfCaps);

    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&linkState);
    NetAdapterSetLinkState(adapter, &linkState);

    {
        KIRQL irql;
        KeAcquireSpinLock(&devCtx->RxRingLock, &irql);
        UkeWifiForgetLoss(&devCtx->PendingLoss);
        devCtx->StaAdapter = adapter;
        InterlockedIncrement(&devCtx->AdapterGeneration);
        KeReleaseSpinLock(&devCtx->RxRingLock, irql);
    }
    UkeWpssRecord(Device, UkeLogAdapter, (ULONG)devCtx->AdapterGeneration, 1U);
    status = NetAdapterStart(adapter);
    if (!NT_SUCCESS(status)) {
        KIRQL irql;
        KeAcquireSpinLock(&devCtx->RxRingLock, &irql);
        if (devCtx->StaAdapter == adapter) {
            devCtx->StaAdapter = NULL;
            UkeWifiForgetLoss(&devCtx->PendingLoss);
            InterlockedIncrement(&devCtx->AdapterGeneration);
        }
        KeReleaseSpinLock(&devCtx->RxRingLock, irql);
        return status;
    }

    UkeWpssWifiWriteDiag(L"WifiAdapterStarted", 1U);

    return UkeWifiScheduleStart(devCtx);
}

static NTSTATUS UkeWifiRegisterCapabilities(_In_ WDFDEVICE Device)
{
    NTSTATUS status;

    /* 1. Device Capabilities */
    WIFI_DEVICE_CAPABILITIES devCaps;
    WIFI_DEVICE_CAPABILITIES_INIT(&devCaps);
    devCaps.HardwareRadioState           = TRUE;
    devCaps.SoftwareRadioState           = TRUE;
    RtlCopyMemory(devCaps.FirmwareVersion, "QCA6750-WPSS-UKE", 17U);
    devCaps.ActionFramesSupported        = FALSE;
    devCaps.NumRxStreams                 = 2U;
    devCaps.NumTxStreams                 = 2U;
    devCaps.Support_eCSA                 = TRUE;
    devCaps.MACAddressRandomization      = FALSE;
    devCaps.BluetoothCoexistenceSupport  = WDI_BLUETOOTH_COEXISTENCE_UNKNOWN;
    devCaps.SupportsNonWdiOidRequests    = FALSE;
    devCaps.FastTransitionSupported      = FALSE;
    devCaps.MU_MIMOSupported             = TRUE;
    devCaps.BSSTransitionSupported       = FALSE;
    devCaps.SAEAuthenticationSupported   = TRUE; /* WPA3-Personal (SAE HnP & H2E) + Transition APs */
    devCaps.MBOSupported                 = FALSE;
    devCaps.BeaconReportsImplemented     = FALSE;
    devCaps.NumRadios                    = 1U;

    status = WifiDeviceSetDeviceCapabilities(Device, &devCaps);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 2. Station Capabilities (Open + WPA2-PSK/Ent + WPA3-SAE/Ent-128 + CCMP/GCMP/TKIP + PMF/BIP) */
    static DOT11_AUTH_CIPHER_PAIR kUnicastPairs[] = {
        { DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE },
        { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_CCMP },
        { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_GCMP },
        { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_TKIP },
        { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_CCMP },
        { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_GCMP },
        { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_TKIP },
        { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_CCMP },
        { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_GCMP },
        { DOT11_AUTH_ALGO_WPA3_ENT,   DOT11_CIPHER_ALGO_CCMP },
        { DOT11_AUTH_ALGO_WPA3_ENT,   DOT11_CIPHER_ALGO_GCMP },
        { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_CCMP },
        { DOT11_AUTH_ALGO_WPA_PSK,    DOT11_CIPHER_ALGO_TKIP },
    };
    static DOT11_AUTH_CIPHER_PAIR kMulticastMgmtPairs[] = {
        { DOT11_AUTH_ALGO_RSNA_PSK,   DOT11_CIPHER_ALGO_BIP },
        { DOT11_AUTH_ALGO_RSNA,       DOT11_CIPHER_ALGO_BIP },
        { DOT11_AUTH_ALGO_WPA3_SAE,   DOT11_CIPHER_ALGO_BIP },
        { DOT11_AUTH_ALGO_WPA3_ENT,   DOT11_CIPHER_ALGO_BIP },
    };
    static RSNA_AKM_SUITE kSupportedAkms[] = {
        rsna_akm_1x,
        rsna_akm_psk,
        rsna_akm_1x_sha256,
        rsna_akm_psk_sha256,
        rsna_akm_sae_pmk256,
    };

    WIFI_STATION_CAPABILITIES staCaps;
    WIFI_STATION_CAPABILITIES_INIT(&staCaps);
    staCaps.ScanSSIDListSize              = 16U;
    staCaps.DesiredSSIDListSize           = 1U;
    staCaps.PrivacyExemptionListSize      = 16U;
    staCaps.KeyMappingTableSize           = 32U;
    staCaps.DefaultKeyTableSize           = 4U;
    staCaps.WEPKeyValueMaxLength          = 13U;
    staCaps.MaxNumPerSTA                  = 4U;
    staCaps.SupportedQOSFlags             = 1U;
    staCaps.HostFIPSModeImplemented       = 0U;
    staCaps.MFPCapable                    = 1U;
    staCaps.AutoPowerSaveMode             = FALSE;
    staCaps.BSSListCachemanagement        = FALSE;
    staCaps.ConnectBSSSelectionOverride   = TRUE;
    staCaps.MaxNetworkOffloadListSize     = 0U;
    staCaps.NumSupportedUnicastAlgorithms       = RTL_NUMBER_OF(kUnicastPairs);
    staCaps.UnicastAlgorithmsList               = kUnicastPairs;
    staCaps.NumSupportedMulticastDataAlgorithms = RTL_NUMBER_OF(kUnicastPairs);
    staCaps.MulticastDataAlgorithmsList         = kUnicastPairs;
    staCaps.NumSupportedMulticastMgmtAlgorithms = RTL_NUMBER_OF(kMulticastMgmtPairs);
    staCaps.MulticastMgmtAlgorithmsList         = kMulticastMgmtPairs;
    staCaps.NumAkmsSupported                    = RTL_NUMBER_OF(kSupportedAkms);
    staCaps.AkmsList                            = kSupportedAkms;

    status = WifiDeviceSetStationCapabilities(Device, &staCaps);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 3. Band Capabilities (2.4 GHz ch 1..13 + 5 GHz 20/40/80/160 MHz channels, Wi-Fi 6 HE enabled) */
    static WDI_PHY_TYPE kPhy24[] = { WDI_PHY_TYPE_HRDSSS, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_HE };
    static WDI_PHY_TYPE kPhy50[] = { WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT, WDI_PHY_TYPE_HE };
    static UINT32 kBw24[] = { 20U, 40U };
    static UINT32 kBw50[] = { 20U, 40U, 80U, 160U };
    static WDI_CHANNEL_MAPPING_ENTRY kChan24[] = {
        {  1U, 2412U }, {  2U, 2417U }, {  3U, 2422U }, {  4U, 2427U },
        {  5U, 2432U }, {  6U, 2437U }, {  7U, 2442U }, {  8U, 2447U },
        {  9U, 2452U }, { 10U, 2457U }, { 11U, 2462U }, { 12U, 2467U },
        { 13U, 2472U },
    };
    static WDI_CHANNEL_MAPPING_ENTRY kChan50[] = {
        {  36U, 5180U }, {  40U, 5200U }, {  44U, 5220U }, {  48U, 5240U },
        {  52U, 5260U }, {  56U, 5280U }, {  60U, 5300U }, {  64U, 5320U },
        { 100U, 5500U }, { 104U, 5520U }, { 108U, 5540U }, { 112U, 5560U },
        { 116U, 5580U }, { 120U, 5600U }, { 124U, 5620U }, { 128U, 5640U },
        { 132U, 5660U }, { 136U, 5680U }, { 140U, 5700U },
        { 149U, 5745U }, { 153U, 5765U }, { 157U, 5785U }, { 161U, 5805U },
        { 165U, 5825U },
    };

    WIFI_BAND_INFO bands[2];
    RtlZeroMemory(bands, sizeof(bands));
    bands[0].BandID              = WDI_BAND_ID_2400;
    bands[0].BandState           = TRUE;
    bands[0].NumValidPhyTypes    = RTL_NUMBER_OF(kPhy24);
    bands[0].ValidPhyTypeList    = kPhy24;
    bands[0].NumValidChannelTypes = RTL_NUMBER_OF(kChan24);
    bands[0].ValidChannelTypes   = kChan24;
    bands[0].NumChannelWidths    = RTL_NUMBER_OF(kBw24);
    bands[0].ChannelWidthList    = kBw24;

    bands[1].BandID              = WDI_BAND_ID_5000;
    bands[1].BandState           = TRUE;
    bands[1].NumValidPhyTypes    = RTL_NUMBER_OF(kPhy50);
    bands[1].ValidPhyTypeList    = kPhy50;
    bands[1].NumValidChannelTypes = RTL_NUMBER_OF(kChan50);
    bands[1].ValidChannelTypes   = kChan50;
    bands[1].NumChannelWidths    = RTL_NUMBER_OF(kBw50);
    bands[1].ChannelWidthList    = kBw50;

    WIFI_BAND_CAPABILITIES bandCaps;
    WIFI_BAND_CAPABILITIES_INIT(&bandCaps);
    bandCaps.NumBands     = 2U;
    bandCaps.BandInfoList = bands;

    status = WifiDeviceSetBandCapabilities(Device, &bandCaps);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 4. PHY Capabilities (11b, 11g, 11a, 11n, 11ac, 11ax HE) */
    static const UINT16 kRatesB[]   = { 2U, 4U, 11U, 22U };
    static const UINT16 kRatesG[]   = { 2U, 4U, 11U, 22U, 12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U };
    static const UINT16 kRatesA[]   = { 12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U };
    const UINT8 kTxRxFlag = (UINT8)(WDI_DATA_RATE_TX_RATE | WDI_DATA_RATE_RX_RATE);

    WIFI_PHY_INFO *phys = (WIFI_PHY_INFO *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(WIFI_PHY_INFO) * 6U,
        UKE_WIFI_POOL_TAG
    );
    if (phys == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    phys[0].PhyType = WDI_PHY_TYPE_HRDSSS;
    phys[0].NumberDataRateEntries = RTL_NUMBER_OF(kRatesB);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesB); ++r) {
        phys[0].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[0].DataRateList[r].DataRateValue = kRatesB[r];
    }

    phys[1].PhyType = WDI_PHY_TYPE_ERP;
    phys[1].NumberDataRateEntries = RTL_NUMBER_OF(kRatesG);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesG); ++r) {
        phys[1].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[1].DataRateList[r].DataRateValue = kRatesG[r];
    }

    phys[2].PhyType = WDI_PHY_TYPE_OFDM;
    phys[2].NumberDataRateEntries = RTL_NUMBER_OF(kRatesA);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesA); ++r) {
        phys[2].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[2].DataRateList[r].DataRateValue = kRatesA[r];
    }

    phys[3].PhyType = WDI_PHY_TYPE_HT;
    phys[3].NumberDataRateEntries = RTL_NUMBER_OF(kRatesG);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesG); ++r) {
        phys[3].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[3].DataRateList[r].DataRateValue = kRatesG[r];
    }

    phys[4].PhyType = WDI_PHY_TYPE_VHT;
    phys[4].NumberDataRateEntries = RTL_NUMBER_OF(kRatesA);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesA); ++r) {
        phys[4].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[4].DataRateList[r].DataRateValue = kRatesA[r];
    }

    phys[5].PhyType = WDI_PHY_TYPE_HE;
    phys[5].NumberDataRateEntries = RTL_NUMBER_OF(kRatesG);
    for (UINT32 r = 0U; r < RTL_NUMBER_OF(kRatesG); ++r) {
        phys[5].DataRateList[r].DataRateFlag  = kTxRxFlag;
        phys[5].DataRateList[r].DataRateValue = kRatesG[r];
    }

    WIFI_PHY_CAPABILITIES phyCaps;
    WIFI_PHY_CAPABILITIES_INIT(&phyCaps);
    phyCaps.NumPhyTypes = 6U;
    phyCaps.PhyInfoList = phys;

    status = WifiDeviceSetPhyCapabilities(Device, &phyCaps);
    ExFreePoolWithTag(phys, UKE_WIFI_POOL_TAG);
    return status;
}

/* =========================================================================
 * Cleanup & Lifecycle Hooks Exported to uke_wpss.c
 * ========================================================================= */

static VOID UkeWifiDrainPendingCmds(_In_ PUKE_WIFI_DEV_CTX DevCtx, BOOLEAN KeepTeardown = FALSE)
{
    LIST_ENTRY cancelled;
    KIRQL irql;
    InitializeListHead(&cancelled);
    KeAcquireSpinLock(&DevCtx->CmdListLock, &irql);
    InterlockedExchange(&DevCtx->Suspending, 1L);
    ++DevCtx->Generation;
    for (PLIST_ENTRY link = DevCtx->CmdListHead.Flink; link != &DevCtx->CmdListHead;) {
        UKE_WIFI_CMD_NODE *item = CONTAINING_RECORD(link, UKE_WIFI_CMD_NODE, Link);
        link = link->Flink;
        if (KeepTeardown && UkeWifiIsTeardown(item->MessageId)) {
            item->Generation = DevCtx->Generation;
            continue;
        }
        RemoveEntryList(&item->Link);
        --DevCtx->QueueDepth;
        InsertTailList(&cancelled, &item->Link);
    }
    KeReleaseSpinLock(&DevCtx->CmdListLock, irql);
    KeSetEvent(&DevCtx->SaeParamsEvent, IO_NO_INCREMENT, FALSE);
    while (!IsListEmpty(&cancelled)) {
        PLIST_ENTRY link = RemoveHeadList(&cancelled);
        UKE_WIFI_CMD_NODE *node = CONTAINING_RECORD(link, UKE_WIFI_CMD_NODE, Link);
        UkeWpssRecord(DevCtx->Device, UkeLogCancel, node->MessageId, node->Header.TransactionId);
        if (node->PendingRequest != NULL) {
            if (node->IsTask) {
                UkeWifiRejectTask(node->PendingRequest);
            } else {
                WifiRequestComplete(node->PendingRequest, STATUS_CANCELLED, 0U);
            }
        }
        UkeWifiRetireCmd(DevCtx, node);
    }
}

static const GUID kUkeWifiConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u}
};

static VOID UkeWifiUpdatePowerRef(_In_ PUKE_WIFI_DEV_CTX Ctx, _In_ BOOLEAN WantHold)
{
    if (Ctx == NULL || Ctx->PowerRefLock == NULL) {
        return;
    }
    WdfWaitLockAcquire(Ctx->PowerRefLock, NULL);
    if (WantHold && !Ctx->PowerRefHeld) {
        NTSTATUS st = WdfDeviceStopIdle(Ctx->Device, FALSE);
        if (NT_SUCCESS(st)) {
            Ctx->PowerRefHeld = TRUE;
        }
    } else if (!WantHold && Ctx->PowerRefHeld) {
        Ctx->PowerRefHeld = FALSE;
        WdfDeviceResumeIdle(Ctx->Device);
    }
    WdfWaitLockRelease(Ctx->PowerRefLock);
}

static NTSTATUS UkeWifiDisplayChanged(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context
)
{
    PUKE_WIFI_DEV_CTX ctx = (PUKE_WIFI_DEV_CTX)Context;
    LONG off;

    UNREFERENCED_PARAMETER(SettingGuid);
    if (ctx == NULL || Value == NULL || ValueLength < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    off = (*(const ULONG *)Value == 0U) ? 1L : 0L;
    InterlockedExchange(&ctx->DisplayOff, off);
    if (InterlockedCompareExchange(&ctx->Releasing, 0L, 0L) == 0L) {
        UkeWifiUpdatePowerRef(ctx, off == 0L);
    }
    if (off == 0L) {
        if (InterlockedCompareExchange(&ctx->D0Suspended, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&ctx->Suspending, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&ctx->Releasing, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&ctx->ReleaseFailed, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&ctx->PollLeaked, 0L, 0L) == 0L &&
            InterlockedExchange(&ctx->DeferredResumeBoot, 0L) != 0L &&
            InterlockedCompareExchange(&ctx->ResumeBootNeeded, 0L, 0L) != 0L) {
            (VOID)UkeWifiScheduleStart(ctx);
        }
        KeSetEvent(&ctx->PollWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

static VOID UkeWifiUnregisterDisplayState(_In_ PUKE_WIFI_DEV_CTX Ctx)
{
    PVOID reg = NULL;

    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (Ctx->PowerRefLock != NULL) {
        WdfWaitLockAcquire(Ctx->PowerRefLock, NULL);
        reg = Ctx->DisplayStateReg;
        Ctx->DisplayStateReg = NULL;
        WdfWaitLockRelease(Ctx->PowerRefLock);
    }
    if (reg != NULL) {
        (VOID)PoUnregisterPowerSettingCallback(reg);
    }
    UkeWifiUpdatePowerRef(Ctx, FALSE);
}

static VOID NTAPI UkeWifiEvtDevCtxCleanup(_In_ WDFOBJECT DeviceObject)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx((WDFDEVICE)DeviceObject);
    NTSTATUS stopStatus;

    if (devCtx == NULL) {
        return;
    }

    UkeWifiUnregisterDisplayState(devCtx);
    UkeWpssWifiRegisterCallbacks(devCtx->Device, NULL, NULL, NULL, NULL);
    UkeWpssWifiRegisterLinkLostCallback(devCtx->Device, NULL);
    stopStatus = UkeWifiStopPollThread(devCtx);
    UkeWifiDrainPendingCmds(devCtx);

    /*
     * LAST-RESORT GUARD ONLY. The primary defence is fail-safe
     * UkeWifiOnReleaseHardware(): when the stop wait cannot prove the thread
     * exited, ReleaseHardware returns failure and performs none of the
     * driver frees. If this cleanup callback still runs with PollLeaked (or a
     * repeated stop just failed), WDF is already destroying the device object
     * and its contexts (a WDM device reference does not prevent that), so
     * skipping BssCache/RxRing here does NOT make this path use-after-free
     * safe; it only avoids gratuitously handing the still-running thread
     * memory this callback just freed. The normal path (thread stopped and
     * waited for) frees everything.
     */
    if (stopStatus != STATUS_SUCCESS || UkeWifiIsPollThreadLeaked(devCtx->Device)) {
        UkeWpssWifiWriteDiag(L"WifiPollLeakCleanup", 1U);
        return;
    }

    if (devCtx->BssCache != NULL) {
        ExFreePoolWithTag(devCtx->BssCache, UKE_WIFI_POOL_TAG);
        devCtx->BssCache = NULL;
    }
    if (devCtx->RxRing != NULL) {
        ExFreePoolWithTag(devCtx->RxRing, UKE_WIFI_POOL_TAG);
        devCtx->RxRing = NULL;
    }
    if (devCtx->SaeInbox != NULL) {
        ExFreePoolWithTag(devCtx->SaeInbox, UKE_WIFI_POOL_TAG);
        devCtx->SaeInbox = NULL;
    }
}

extern "C" NTSTATUS UkeWifiOnDeviceInit(_Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;

    status = NetDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WifiDeviceInitConfig(DeviceInit);
    return status;
}

extern "C" NTSTATUS UkeWifiOnDeviceCreated(_In_ WDFDEVICE Device)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    PUKE_WIFI_DEV_CTX devCtx = NULL;
    WDF_WORKITEM_CONFIG wiCfg;
    WIFI_DEVICE_CONFIG wifiCfg;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_WIFI_DEV_CTX);
    attrs.EvtCleanupCallback = UkeWifiEvtDevCtxCleanup;
    status = WdfObjectAllocateContext(Device, &attrs, (PVOID *)&devCtx);
    if (!NT_SUCCESS(status) || devCtx == NULL) {
        return status;
    }

    RtlZeroMemory(devCtx, sizeof(*devCtx));
    devCtx->Device          = Device;
    devCtx->SoftwareRadioOn = TRUE;
    devCtx->HardwareRadioOn = TRUE;
    KeInitializeSpinLock(&devCtx->CmdListLock);
    InitializeListHead(&devCtx->CmdListHead);
    KeInitializeSpinLock(&devCtx->SaeLock);
    KeInitializeEvent(&devCtx->SaeParamsEvent, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&devCtx->StateLock);
    KeInitializeSpinLock(&devCtx->BssLock);
    KeInitializeSpinLock(&devCtx->RxRingLock);
    KeInitializeMutex(&devCtx->PollLifecycleLock, 0);
    KeInitializeEvent(&devCtx->PollStopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&devCtx->PollWakeEvent, SynchronizationEvent, FALSE);
    /* Signaled while no command work item is running (bounded F2B flush). */
    KeInitializeEvent(&devCtx->HibernateDone, NotificationEvent, FALSE);
    KeInitializeEvent(&devCtx->CmdIdleEvent, NotificationEvent, TRUE);

    devCtx->BssCache = (UKE_WIFI_BSS_CACHE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_BSS_CACHE),
        UKE_WIFI_POOL_TAG
    );
    devCtx->RxRing = (UKE_WIFI_RX_RING *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_RX_RING),
        UKE_WIFI_POOL_TAG
    );
    devCtx->SaeInbox = (UKE_WIFI_SAE_INBOX *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WIFI_SAE_INBOX),
        UKE_WIFI_POOL_TAG
    );
    if (devCtx->BssCache == NULL || devCtx->RxRing == NULL || devCtx->SaeInbox == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    UkeWifiBssCacheReset(devCtx->BssCache);
    UkeWifiRxRingReset(devCtx->RxRing);

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, UkeWifiEvtCmdWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = Device;
    status = WdfWorkItemCreate(&wiCfg, &attrs, &devCtx->CmdWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = Device;
    status = WdfWaitLockCreate(&attrs, &devCtx->PowerRefLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WIFI_DEVICE_CONFIG_INIT(
        &wifiCfg,
        WDI_VERSION_LATEST,
        UkeWifiEvtSendCommand,
        UkeWifiEvtCreateAdapter,
        NULL
    );

    status = WifiDeviceInitialize(Device, &wifiCfg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    devCtx->OsWdiVersion = WifiDeviceGetOsWdiVersion(Device);
    if (devCtx->OsWdiVersion == 0U) {
        devCtx->OsWdiVersion = WDI_VERSION_LATEST;
    }

    UkeWpssWifiRegisterCallbacks(
        Device,
        UkeWifiOnMgmtRxFromHw,
        UkeWifiOnRxEthFromHw,
        UkeWifiOnTxCompFromHw,
        devCtx
    );
    UkeWpssWifiRegisterLinkLostCallback(Device, UkeWifiOnLinkLostFromHw);

    return STATUS_SUCCESS;
}

extern "C" NTSTATUS UkeWifiOnPrepareHardware(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);

    /*
     * A successful (re)prepare re-arms the WDI stack: clear the release latch
     * and the boot gate left by the previous release. A leaked poll thread is
     * permanent, though: keep every latch set so this device instance can
     * never boot or poll again. A failed release never reaches a new prepare
     * in the normal removal path, so this cannot resurrect a leaked thread.
     */
    if (devCtx != NULL &&
        InterlockedCompareExchange(&devCtx->PollLeaked, 0L, 0L) == 0L) {
        InterlockedExchange(&devCtx->Suspending, 0L);
        InterlockedExchange(&devCtx->ShutdownQuiesce, 0L);
        InterlockedExchange(&devCtx->D0Suspended, 0L);
        InterlockedExchange(&devCtx->ResumeBootNeeded, 0L);
        InterlockedExchange(&devCtx->DeferredResumeBoot, 0L);
        devCtx->SuspendDrainStatus = STATUS_SUCCESS;
        UkeWifiDiscardPendingLoss(devCtx);
        InterlockedExchange(&devCtx->TaskAbortRequested, 0L);
        InterlockedExchange(&devCtx->Releasing, 0L);
        InterlockedExchange(&devCtx->ReleaseFailed, 0L);
    }
    if (devCtx != NULL && devCtx->DisplayStateReg == NULL) {
        NTSTATUS regSt = PoRegisterPowerSettingCallback(
            WdfDeviceWdmGetDeviceObject(Device),
            &kUkeWifiConsoleDisplayState,
            UkeWifiDisplayChanged,
            devCtx,
            &devCtx->DisplayStateReg
        );
        if (!NT_SUCCESS(regSt)) {
            InterlockedExchange(&devCtx->DisplayOff, 0L);
            UkeWifiUpdatePowerRef(devCtx, TRUE);
        }
    }
    return UkeWifiRegisterCapabilities(Device);
}

extern "C" VOID UkeWifiOnD0Entry(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);

    if (devCtx == NULL) {
        return;
    }
    /* A leaked thread or failed release keeps every latch set. */
    if (InterlockedCompareExchange(&devCtx->PollLeaked, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&devCtx->ReleaseFailed, 0L, 0L) != 0L) {
        return;
    }
    if (!devCtx->ResumeBootNeeded) {
        InterlockedExchange(&devCtx->D0Suspended, 0L);
        InterlockedExchange(&devCtx->Suspending, 0L);
        InterlockedExchange(&devCtx->TaskAbortRequested, 0L);
        UkeWifiResumeCmdWorkItem(Device);
    }
}

extern "C" NTSTATUS UkeWifiOnD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    if (ctx->Releasing || ctx->ReleaseFailed || ctx->PollLeaked) {
        return STATUS_DEVICE_NOT_READY;
    }
    return ctx->SuspendDrainStatus;
}

/* On S4, waiting until WiFiCx stops its packet queues leaves the service
 * with an associated interface in D3. Retire the peer on the command worker
 * while indications are still deliverable. No driver lock spans this wait. */
static NTSTATUS UkeWifiPrepareHibernate(PUKE_WIFI_DEV_CTX ctx)
{
    KIRQL irql;
    KeAcquireSpinLock(&ctx->StateLock, &irql);
    BOOLEAN connected = ctx->Connected;
    KeReleaseSpinLock(&ctx->StateLock, irql);
    if (!connected) {
        return STATUS_SUCCESS;
    }

    UKE_WIFI_CMD_NODE *node = (UKE_WIFI_CMD_NODE *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*node), UKE_WIFI_POOL_TAG);
    if (node == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    node->MessageId = UKE_WIFI_INTERNAL_HIBERNATE;
    node->IsTask = TRUE;
    ctx->HibernateStatus = STATUS_CANCELLED;
    KeClearEvent(&ctx->HibernateDone);
    NTSTATUS status = UkeWifiEnqueueInternal(ctx, node);
    if (status != STATUS_SUCCESS) {
        return status;
    }
    LARGE_INTEGER timeout;
    timeout.QuadPart = -((LONGLONG)UKE_WPSS_D0EXIT_QUIESCE_TIMEOUT_MS * 10000LL);
    status = KeWaitForSingleObject(&ctx->HibernateDone, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS) {
        return status == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : status;
    }
    return ctx->HibernateStatus;
}

extern "C" NTSTATUS UkeWifiOnSelfManagedIoSuspend(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    UkeWpssRecord(Device, UkeLogSuspend, (ULONG)ctx->CmdCount, (ULONG)ctx->PollGeneration);
    POWER_ACTION action = WdfDeviceGetSystemPowerAction(Device);
    UkeWifiDrainPendingCmds(ctx, TRUE);
    NTSTATUS status = STATUS_SUCCESS;
    if ((action == PowerActionHibernate || action == PowerActionNone) &&
        !ctx->Releasing && !ctx->D0Suspended) {
        status = UkeWifiPrepareHibernate(ctx);
    }
    UkeWpssRecord(Device, UkeLogHibernate, (ULONG)action, (ULONG)status);
    return status;
}

extern "C" VOID UkeWifiOnSurpriseRemoval(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    InterlockedExchange(&ctx->Releasing, 1L);
    InterlockedExchange(&ctx->Removing, 1L);
    KeSetEvent(&ctx->PollStopEvent, IO_NO_INCREMENT, FALSE);
    UkeWifiDrainPendingCmds(ctx);
}

extern "C" NTSTATUS UkeWifiOnSelfManagedIoRestart(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    NTSTATUS status = STATUS_SUCCESS;
    if (ctx->Releasing || ctx->ReleaseFailed || ctx->PollLeaked) {
        return STATUS_DEVICE_NOT_READY;
    }
    InterlockedExchange(&ctx->TaskAbortRequested, 0L);
    InterlockedExchange(&ctx->D0Suspended, 0L);
    InterlockedExchange(&ctx->Suspending, 0L);
    UkeWifiResumeCmdWorkItem(Device);
    if (ctx->ResumeBootNeeded) {
        if (UkeWifiShouldDeferResumeBoot(1, InterlockedCompareExchange(&ctx->DisplayOff, 0L, 0L))) {
            InterlockedExchange(&ctx->DeferredResumeBoot, 1L);
            /* Dekker re-check against concurrent UkeWifiDisplayChanged(0). */
            if (InterlockedCompareExchange(&ctx->DisplayOff, 0L, 0L) == 0L &&
                InterlockedExchange(&ctx->DeferredResumeBoot, 0L) != 0L) {
                status = UkeWifiScheduleStart(ctx);
            } else {
                UkeWpssWifiWriteDiag(L"WifiResumeDeferred", 1U);
                UkeWpssRecord(Device, UkeLogRestart, (ULONG)ctx->AdapterGeneration, (ULONG)STATUS_PENDING);
                return STATUS_SUCCESS;
            }
        } else {
            InterlockedExchange(&ctx->DeferredResumeBoot, 0L);
            status = UkeWifiScheduleStart(ctx);
        }
    }
    UkeWpssRecord(Device, UkeLogRestart, (ULONG)ctx->AdapterGeneration, (ULONG)status);
    return status;
}

static ULONG UkeWifiRemainingMs(UINT64 deadline, ULONG limit)
{
    UINT64 now = KeQueryInterruptTime();
    UINT64 ms = now < deadline ? (deadline - now) / 10000ULL : 0ULL;
    return ms > limit ? limit : (ms ? (ULONG)ms : 1U);
}

extern "C" NTSTATUS UkeWifiOnD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    const UINT64 deadline = KeQueryInterruptTime() + UKE_WPSS_D0EXIT_SHUTDOWN_BUDGET_MS * 10000ULL;
    KIRQL irql;
    NTSTATUS status;
    InterlockedExchange(&ctx->D0Suspended, 1L);
    InterlockedExchange(&ctx->DeferredResumeBoot, 0L);
    UkeWifiDrainPendingCmds(ctx);
    status = UkeWifiQuiesceCmdWorkItem(Device,
        UkeWifiRemainingMs(deadline, UKE_WPSS_D0EXIT_QUIESCE_TIMEOUT_MS));
    if (status == STATUS_SUCCESS) {
        status = UkeWifiStopPollThread(ctx,
            UkeWifiRemainingMs(deadline, UKE_WPSS_D0EXIT_POLL_STOP_TIMEOUT_MS));
    }
    ctx->SuspendDrainStatus = status;
    if (status != STATUS_SUCCESS) {
        UkeWpssWifiDisableBarMmio(Device);
        UkeWpssQuiesce(Device, status, TRUE);
        UkeWpssWifiWriteDiag(L"WifiD0ExitDegraded", (ULONG)status);
        return status;
    }
    UkeWifiSuspendLink(ctx, Target);
    KeAcquireSpinLock(&ctx->BssLock, &irql);
    UkeWifiBssCacheReset(ctx->BssCache);
    KeReleaseSpinLock(&ctx->BssLock, irql);
    RtlSecureZeroMemory(ctx->SaeInbox, sizeof(*ctx->SaeInbox));
    if (ctx->Releasing) {
        /* Surprise removal has already revoked access to the hardware. */
        return STATUS_SUCCESS;
    }
    status = UkeWpssWifiShutdownStackEx(Device,
        UkeWifiRemainingMs(deadline, UKE_WPSS_D0EXIT_SHUTDOWN_BUDGET_MS));
    UkeWpssWifiWriteDiag(L"WifiD0ExitShutdownStatus", (ULONG)status);
    if (!UkeWpssCanReuse(Device)) {
        ctx->SuspendDrainStatus = status;
    }
    return status;
}

extern "C" VOID UkeWifiOnWdogFault(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    UKE_WIFI_LOST_LINK lostLink;

    if (devCtx == NULL) {
        return;
    }

    UkeWifiClearConnectionState(devCtx, &lostLink);
    UkeWifiPublishLinkLoss(devCtx, &lostLink);
    if (InterlockedCompareExchange(&devCtx->WdogDumped, 1L, 0L) == 0L) {
        (VOID)UkeWifiDumpDiag(
            devCtx,
            "WDOG_FAULT",
            lostLink.Connected ? 1U : 0U,
            (ULONG)InterlockedCompareExchange(&devCtx->ConnCount, 0L, 0L)
        );
    }
}

extern "C" NTSTATUS UkeWifiOnReleaseHardware(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    NTSTATUS status;

    if (devCtx == NULL) {
        return STATUS_SUCCESS;
    }

    /* From this point the device is leaving service: no new boot may start,
     * and an in-flight F2B IOCTL must not clear the quiesce gate below. */
    InterlockedExchange(&devCtx->Releasing, 1L);
    UkeWifiUnregisterDisplayState(devCtx);

    /*
     * 1. Quiesce the WDI command work item FIRST, bounded (10 s). The old
     *    order stopped polling and then flushed, so an in-flight BootStack
     *    could finish after the stop and start a fresh poll thread. The gate
     *    also refuses any new BootStack attempt and is deliberately NOT
     *    resumed: once release has started the stack must never reopen.
     */
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_PRE_FLUSH);
    status = UkeWifiQuiesceCmdWorkItem(Device, UKE_WPSS_CMD_QUIESCE_TIMEOUT_MS);
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_POST_FLUSH);
    if (status != STATUS_SUCCESS) {
        /* The command work item is still executing (CmdIdleEvent was never
         * signaled). Do not stop/shutdown/free: a BootStack in flight can
         * still touch WmiCtx/DpState/MMIO. Fail the removal instead. */
        InterlockedExchange(&devCtx->ReleaseFailed, 1L);
        UkeWpssWifiWriteDiag(L"WifiReleaseQuiesce", (ULONG)status);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CMD_QUIESCE_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }

    /*
     * 2. Stop and wait for the poll thread (25 s bound) BEFORE any stack
     *    teardown. Only STATUS_SUCCESS proves it exited.
     */
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_PRE_STOP);
    status = UkeWifiStopPollThread(devCtx);
    UkeWifiDrainPendingCmds(devCtx);
    if (status != STATUS_SUCCESS) {
        /* Leave DiagStep=0x109 / WifiStopPollStatus as the final markers (the
         * stop path wrote them) and return without ShutdownStack/unmap: the
         * caller (EvtReleaseHardware) must not free anything the thread can
         * touch. ReleaseFailed covers the conservative "stop in progress"
         * case where PollLeaked is not (yet) set. */
        InterlockedExchange(&devCtx->ReleaseFailed, 1L);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_STOP_POLL_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_POST_STOP);

    /* The hardware owner performs the final teardown and records its result. */
    return STATUS_SUCCESS;
}

extern "C" VOID UkeWifiOnStackBooted(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    if (devCtx != NULL) {
        /* Re-arm the one-shot watchdog dump for the next latch. Only called
         * after a REAL BootStack (PIL actually ran), never by the fast path. */
        InterlockedExchange(&devCtx->WdogDumped, 0L);
    }
}

extern "C" BOOLEAN UkeWifiIsPollThreadLeaked(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    if (devCtx == NULL) {
        return FALSE;
    }
    /* Either latch means the removal failed: a stop could not prove exit
     * (PollLeaked) or the fail-safe release aborted (ReleaseFailed, including
     * the conservative "another stop is still in progress" case). Cleanup
     * must not free driver memory in either case. */
    return (InterlockedCompareExchange(&devCtx->PollLeaked, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->ReleaseFailed, 0L, 0L) != 0L) ? TRUE : FALSE;
}

extern "C" VOID UkeWifiSignalPoll(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    if (ctx != NULL && InterlockedCompareExchange(&ctx->PollRunning, 0, 0) != 0) {
        InterlockedExchange(&ctx->PollActivity, 1);
        KeSetEvent(&ctx->PollWakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

extern "C" BOOLEAN UkeWpssWifiPollAbortRequested(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    if (devCtx == NULL) {
        return FALSE;
    }
    return (InterlockedCompareExchange(&devCtx->Removing, 0L, 0L) != 0L) ? TRUE : FALSE;
}

extern "C" BOOLEAN UkeWifiTaskAborting(WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX ctx = UkeWifiGetDevCtx(Device);
    return ctx->TaskAbortRequested && !ctx->Suspending && !ctx->D0Suspended &&
           !ctx->Releasing && !ctx->ShutdownQuiesce && !ctx->CloseQueued;
}

extern "C" BOOLEAN UkeWifiCommandsQuiescing(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    return devCtx != NULL &&
           ((InterlockedCompareExchange(&devCtx->Suspending, 0L, 0L) != 0L &&
             InterlockedCompareExchange(&devCtx->TeardownActive, 0L, 0L) == 0L) ||
            InterlockedCompareExchange(&devCtx->TaskAbortRequested, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->CloseQueued, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->D0Suspended, 0L, 0L) != 0L ||
            InterlockedCompareExchange(&devCtx->ShutdownQuiesce, 0L, 0L) != 0L);
}

extern "C" NTSTATUS UkeWifiQuiesceCmdWorkItem(_In_ WDFDEVICE Device, _In_ ULONG TimeoutMs)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    LARGE_INTEGER timeout;
    NTSTATUS status;

    if (devCtx == NULL) {
        return STATUS_SUCCESS;
    }

    /* Gate first: even if the idle wait below times out, no new BootStack can
     * start while an F2B shutdown owns the stack. Also wake any in-flight SAE
     * handshake wait so CmdWorkItem drains immediately instead of timing out. */
    InterlockedExchange(&devCtx->ShutdownQuiesce, 1L);
    InterlockedExchange(&devCtx->TaskAbortRequested, 1L);
    KeSetEvent(&devCtx->SaeParamsEvent, IO_NO_INCREMENT, FALSE);

    if (TimeoutMs == 0U) {
        TimeoutMs = 1U;
    }
    timeout.QuadPart = -((LONGLONG)TimeoutMs * 10000LL);
    status = KeWaitForSingleObject(&devCtx->CmdIdleEvent, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS) {
        /* STATUS_TIMEOUT (0x102) is positive/success-severity: NT_SUCCESS()
         * is TRUE but the event is NOT signaled. Only STATUS_SUCCESS means the
         * command work item is idle. Bounded failure is safe: the gate above
         * refuses new boots and a boot already holding ctx->Lock is excluded
         * by ShutdownInProgress/the lock wait in the F2B orchestrator. */
        UkeWpssWifiWriteDiag(L"WifiCmdQuiesceTo", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CMD_QUIESCE_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

extern "C" VOID UkeWifiResumeCmdWorkItem(_In_ WDFDEVICE Device)
{
    PUKE_WIFI_DEV_CTX devCtx = UkeWifiGetDevCtx(Device);
    KIRQL oldIrql;
    BOOLEAN schedule = FALSE;
    if (devCtx != NULL) {
        /* Once release has started the gate stays shut for this device
         * instance: a concurrent/queued F2B IOCTL must not reopen it. */
        KeAcquireSpinLock(&devCtx->CmdListLock, &oldIrql);
        if (InterlockedCompareExchange(&devCtx->Releasing, 0L, 0L) == 0L &&
            InterlockedCompareExchange(&devCtx->D0Suspended, 0L, 0L) == 0L) {
            InterlockedExchange(&devCtx->ShutdownQuiesce, 0L);
            schedule = !devCtx->CmdWorkerActive && !IsListEmpty(&devCtx->CmdListHead);
        }
        KeReleaseSpinLock(&devCtx->CmdListLock, oldIrql);
        if (schedule) {
            WdfWorkItemEnqueue(devCtx->CmdWorkItem);
        }
    }
}
