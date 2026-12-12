// SPDX-License-Identifier: MIT
#pragma once

#include <ntddk.h>
#include "uke_audio_proto.h"
#include <uke/adsp_ioctl.h>
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier0_hdr/uke_dma_quarantine.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_AUDIO_POOL_TAG              'duAU'
#define UKE_AUDIO_FS19XX_FW_PATH_W      L"\\SystemRoot\\System32\\drivers\\uke_audio\\fs19xx.fsm"

/* WaveRT format constants (48 kHz 16-bit stereo host <-> 4-ch VA TDM speakers / capture mics) */
#define UKE_AUDIO_SAMPLE_RATE           48000U
#define UKE_AUDIO_BITS_PER_SAMPLE       16U
#define UKE_AUDIO_HOST_CHANNELS         2U
#define UKE_AUDIO_SPK_TDM_CHANNELS      4U
#define UKE_AUDIO_HOST_FRAME_BYTES      4U      /* 2 ch * 2 B */
#define UKE_AUDIO_TDM_FRAME_BYTES       8U      /* 4 ch * 2 B */
#define UKE_AUDIO_HOST_BYTES_PER_SEC    (UKE_AUDIO_SAMPLE_RATE * UKE_AUDIO_HOST_FRAME_BYTES)

/* Contiguous AudioReach DMA chunk geometry: 3840 B = 480 quad S16 frames = exact 10.000 ms (1920 B stereo) */
#define UKE_AUDIO_DMA_CHUNK_BYTES       3840U
#define UKE_AUDIO_CAP_CHUNK_BYTES       960U    /* 480 mono S16 frames = exact 10.000 ms (1920 B stereo) */
#define UKE_AUDIO_DMA_RING_BYTES        (UKE_AUDIO_DMA_CHUNK_BYTES * UKE_AUDIO_DMA_RING_CHUNKS)
#define UKE_AUDIO_DMA_MAP_BYTES         32768U  /* 8 x 4 KiB pages covering 30720 B ring */
#define UKE_AUDIO_PLAY_INFLIGHT_TARGET  4U      /* exact 40.0 ms hardware cushion in ADSP */
#define UKE_AUDIO_PLAY_IDLE_GRACE_MS    1000U   /* Keep the amp and TDM clock stable across short player gaps. */
#define UKE_AUDIO_CAP_INFLIGHT_TARGET   6U      /* 60.0 ms read cushion in ADSP (eliminates capture drops / slow timeline) */

typedef struct _UKE_AUDIO_STREAM_RING {
    volatile LONG   Running;
    volatile LONG   Active;
    UINT8          *BufferVa;
    ULONG           BufferBytes;
    ULONG           NotifyCount;
    ULONG           BufferGeneration;
    PKEVENT         NotifyEvent;
    volatile ULONG  ReadPosBytes;       /* Render: consumed by DSP; Capture: written by DSP */
    volatile ULONG  WritePosBytes;
    LARGE_INTEGER   StartQpc;
    LARGE_INTEGER   LastChunkQpc;
    LARGE_INTEGER   QpcFreq;
    ULONGLONG       TotalBytesMoved;
} UKE_AUDIO_STREAM_RING;

typedef struct _UKE_AUDIO_HW_CTX {
    KSPIN_LOCK      StateLock;
    KMUTEX          HwMutex;
    KEVENT          WorkerWakeEvent;
    volatile LONG   QuiescePending;
    PKTHREAD        WorkerThread;
    volatile LONG   Stopping;

    /* Registry service path for telemetry */
    WCHAR           SvcPathBuf[260];
    UNICODE_STRING  SvcPath;

    /* Mapped hardware windows */
    volatile UINT8 *I2c9Base;
    volatile UINT8 *TlmmBase;
    volatile UINT8 *LpiTlmmBase;
    volatile UINT8 *SwrTxBase;
    volatile UINT8 *TxMacroBase;
    volatile UINT8 *VaMacroBase;
    volatile UINT8 *SmmuGrBase;
    volatile UINT8 *SmmuCbBase;

    /* Audio SMMU Stage-1 LPAE state (SID 0x1001 mask 0x80 + SID 0x1061 on apps-smmu@15000000) */
    UKE_ARB_CLIENT_SESSION  Arb;
    UKE_ARB_SMMU_HANDLE     SmmuHandle;
    UINT8                  *SmmuPtVa;
    PHYSICAL_ADDRESS        SmmuPtPa;
    UINT32                  SmmuAudioOk;
    UINT32                  SmmuSmrIdx0;
    UINT32                  SmmuSmrIdx1;
    UINT32                  SmmuCbIdx;
    UINT32                  SmmuFsr;
    UINT32                  SmmuFarLo;
    UINT64                  PlayDspAddr;
    UINT64                  CapDspAddr;

    /* ADSP device reference (\DosDevices\UkeAdsp) + EventCategoryTargetDeviceChange (S9) */
    PDRIVER_OBJECT  DriverObject;
    FAST_MUTEX      AdspTargetLock;
    PFILE_OBJECT    AdspFileObj;
    PDEVICE_OBJECT  AdspDevObj;
    PVOID           AdspPnpNotify;
    volatile LONG   AdspTargetRemoved;
    volatile LONG   PowerSuspended;
    UKE_DMA_QUARANTINE_LEDGER DmaQuarantine;

    /* FS19xx firmware & probe state */
    UINT8                  *PresetRaw;
    UINT32                  PresetRawSize;
    UKE_FS19XX_PRESET_TABLE PresetTable;
    BOOLEAN                 PresetLoaded;
    UINT32                  AmpFoundMask;
    UINT16                  AmpChipIds[UKE_FS19XX_AMP_COUNT];
    UINT32                  AmpPllLockedMask;
    BOOLEAN                 AmpsPowered;
    UINT32                  AmpStartedMask;
    UINT32                  AmpLastReadyMask;
    UINT32                  AmpLastStartStatus;
    UINT32                  AmpRecoveryCount;

    /* AudioReach DMA buffers (physically contiguous <4GB) */
    UINT8                  *PlayDmaVa;
    PHYSICAL_ADDRESS        PlayDmaPa;
    UINT32                  PlayMemHandle;
    UINT8                  *CapDmaVa;
    PHYSICAL_ADDRESS        CapDmaPa;
    UINT32                  CapMemHandle;

    /* AudioReach graph & PRM states */
    BOOLEAN                 AdspReady;
    BOOLEAN                 PrmVoted;
    BOOLEAN                 LpiTdmConfigured;
    BOOLEAN                 LpiSwrConfigured;
    BOOLEAN                 PlayGraphOpen;
    BOOLEAN                 CapGraphOpen;
    BOOLEAN                 GraphCloseFailed;
    BOOLEAN                 MicCodecReady;
    BOOLEAN                 PlayReleaseFailed;
    BOOLEAN                 CapReleaseFailed;
    UINT32                  NextGprToken;
    UINT32                  SwrTxHwVer;
    UINT32                  SwrTxLinkSts;
    UINT32                  SwrTxSlvSts;
    UINT32                  WcdTxDevNum;
    UINT32                  WcdChipId;
    UINT32                  SmmuAudioSmr0;

    /* Volume & mute controls (shared with PortCls Topology miniport) */
    volatile LONG           SpeakerVolumePct;   /* 0..100 (100 = OS4 FSM_Volume 243 / 0xF3) */
    volatile LONG           SpeakerMuted;       /* 0 or 1 */
    volatile LONG           MicVolumePct;       /* legacy 0..100 shadow */
    volatile LONG           MicGainDb;          /* -36..+6 dB relative to OS4 TX_DEC5 +18 dB */
    volatile LONG           MicMuted;           /* 0 or 1 */
    volatile LONG           VolumeDirty;
    volatile LONG           MicVolumeDirty;
    UINT32                  Tx5VolLive;

    /* Active WaveRT streams (1 render + 1 capture) */
    UKE_AUDIO_STREAM_RING   Render;
    UKE_AUDIO_STREAM_RING   Capture;

    /* Telemetry & diagnostic counters */
    UINT32                  HwInitStage;
    UINT32                  LastError;
    UINT32                  ArbRetryCount;
    UINT32                  ArbLastRetryStatus;
    UINT32                  LastArOpcode;
    UINT32                  LastArStatus;
    UINT32                  PlayBuffersSent;
    UINT32                  PlayDoneCount;
    UINT32                  PlaySubmitFailures;
    UINT32                  CapSubmitFailures;
    UINT32                  StreamReceiveTimeouts;
    UINT32                  PlayInFlight;
    UKE_AUDIO_DMA_PENDING   PlayPending;
    UKE_AUDIO_DMA_PENDING   CapPending;
    UINT32                  PlayLateResponseCount;
    UINT32                  CapInFlight;
    UINT32                  CapBuffersRecvd;
    UINT32                  CapDoneStatus;
    UINT32                  CapReportedBytes;
    UINT32                  CapDspTimestampLo;
    UINT32                  CapBadResponseCount;
    BOOLEAN                 CapDmaProbePending;
    BOOLEAN                 CapPcmStatsCaptured;
    UINT32                  CapPcmChunkSamples;
    UINT32                  CapPcmZeroSamples;
    UINT32                  CapPcmNonZeroSamples;
    UINT32                  CapPcmMinS16;
    UINT32                  CapPcmMaxS16;
    UINT32                  CapPcmFirstPair;
    UINT32                  CapPcmSecondPair;
    UINT32                  CapDmaProbeChangedWords;
    UINT32                  CapDmaProbeUnchangedWords;
    UINT32                  CapLateResponseCount;
    UINT32                  CapGraphStatus[4];
    UINT32                  WcdAdcClockReadback;
    UINT32                  WcdMicRoutingReadback;
    UINT32                  WcdMicBiasTrimReadback;
    UINT32                  WcdAdcLiveReadback;
    UINT32                  TxDec5LiveReadback;
    UINT32                  CapDmaPeakAbs;
    UINT32                  CapPeakAbs;
    UINT32                  MicPrmClkSts;
    UINT32                  MicVrmVoteMask;
    /* .50 registry A/B: selectors read once at init and effective map */
    UINT32                  MicMapSelRequested;
    UINT32                  MicMapSel;
    UINT32                  MicMapRejected;
    UINT32                  MicBiasFixRequested;
    UINT32                  MicBiasFix;
    UINT32                  MicBiasFixRejected;
    UINT32                  MicFrameSelRequested;
    UINT32                  MicFrameSel;
    UINT32                  MicFrameRejected;
    UINT32                  MicSwrFrameEffective;
    UINT32                  MicHCtrlSelRequested;
    UINT32                  MicHCtrlSel;
    UINT32                  MicHCtrlRejected;
    /* .53 read-only codec/SoundWire snapshot + vendor TXFE static init */
    UINT32                  MicSnapEnRequested;
    UINT32                  MicSnapEn;
    UINT32                  MicSnapRejected;
    UINT32                  MicTxfeInitRequested;
    UINT32                  MicTxfeInit;
    UINT32                  MicTxfeInitRejected;
    /* .54 AMIC3 (0) vs AMIC1 + MICBIAS1 (1) input selector */
    UINT32                  MicInputSelRequested;
    UINT32                  MicInputSel;
    UINT32                  MicInputSelRejected;
    UINT32                  MicAdc3GainRequested;
    UINT32                  MicBias1OrderRequested;
    UINT32                  MicBias1Order;
    UINT32                  MicBias1OrderRejected;
    UINT32                  MicBias1OrderApplied;
    UKE_MIC_BIAS_RESULT     MicBias1OrderResult;
    UINT32                  MicHpfBypassRequested;
    UINT32                  MicHpfBypass;
    UINT32                  MicHpfBypassRejected;
    UINT32                  MicSelectorReloadCount;
    UINT32                  MicCodecReinitCount;
    KMUTEX                  MicSnapMutex;      /* dedicated snapshot lock, never HwMutex */
    KEVENT                  MicSnapWakeEvent;
    PKTHREAD                MicSnapThread;
    volatile LONG           MicSnapStopping;
    volatile LONG           MicSnapArmed;
    volatile LONG           MicSnapP2Done;
    ULONGLONG               MicSnapFirstDoneMs;
    UINT32                  SnapSeq;
    UINT32                  SnapMs;
    UINT32                  SnapCapBuffers;
    UINT32                  SnapCapRunning;
    UKE_AUDIO_MIC_MAP       MicMap;
    /* .50 register audit: both banks for the four A/B-discriminating ports */
    UINT32                  SwrMapMasterP3[2];
    UINT32                  SwrMapMasterP4[2];
    UINT32                  SwrMapSlaveP1[2];
    UINT32                  SwrMapSlaveP2[2];
    UINT32                  SwrMapAuditErrors;
    UINT32                  WcdBiasCtl1;
    UINT32                  WcdBiasCtl2;
    UINT32                  WcdBiasCtl3;
    UINT32                  VaMuxBefore;
    UINT32                  VaMuxAfter;
    UINT32                  VaMuxReg;
    UINT32                  VaMacroRegs[4];
    UINT32                  VaSwrMicCtlRegs[3];
    UINT32                  TxMacroRegs[4];
    UINT32                  Tx5PathCfg0Live;
    UINT32                  WcdReg3481;
    UINT32                  WcdReg34AB;
    UINT32                  WcdTxModeDbgReadback;
    UINT32                  SwrTxCompParams;
    UINT32                  SwrTxCompSts;
    UINT32                  SwrTxEe0Sts;
    UINT32                  SwrTxIntSts;
    UINT32                  SwrTxMcpSts;
    UINT32                  SwrTxFirstIgnoredCommand;
    UINT32                  SwrTxReadIdMismatchCount;
    UINT32                  SwrTxReadFailureCount;
    UINT8                   SwrTxWriteId;
    UINT8                   SwrTxReadId;
    UINT32                  SwrBankSwitchIrq;
    UINT32                  SwrCapAfterSwitch;
    UINT32                  SwrCapAfterMirror;
    UINT32                  SwrCapReapplied;
    UINT32                  SwrCapMasterFrame;
    UINT32                  SwrCapMasterPort;
    UINT32                  SwrCapDpSnapshot[3];
    UINT32                  SwrRxHwVer;
    UINT32                  SwrDiagTlmmWake;
    UINT32                  SwrDiagGpio12;
    UKE_AUDIO_DSP_STATE     PlayDspState;
    INT16                   PlayLastQuad[UKE_AUDIO_SPK_TDM_CHANNELS];
    UINT32                  PlayClientGeneration;
    BOOLEAN                 PlayHadClientData;
    UINT32                  PlayGraphStarts;
    UINT32                  PlayGraphStops;
    UINT32                  PlayWarmResumes;
    UINT32                  PlaySilentChunks;
    UINT32                  RenderStopResets;
    INT16                   PlayScratchStereo[UKE_AUDIO_DMA_CHUNK_BYTES / UKE_AUDIO_TDM_FRAME_BYTES * UKE_AUDIO_HOST_CHANNELS];

    /* Pre-allocated ADSP IOCTL buffers (zero hot-path ExAllocatePool2 during 10ms DMA pumping) */
    UKE_ADSP_STATUS         IoctlStatusBuf;
    UKE_ADSP_GPR_XCHG_REQ   IoctlGprReq;
    UKE_ADSP_GPR_XCHG_RSP   IoctlGprRsp;
    UKE_ADSP_GLINK_MSG      IoctlGlinkTx;
    UKE_ADSP_GLINK_MSG      IoctlGlinkRxReq;
    UKE_ADSP_GLINK_MSG      IoctlGlinkRxRsp;
} UKE_AUDIO_HW_CTX, *PUKE_AUDIO_HW_CTX;

NTSTATUS UkeAudioHwInit(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_opt_ PUNICODE_STRING RegistryPath,
    _In_opt_ PDRIVER_OBJECT DriverObject
);

VOID UkeAudioHwCleanup(_Inout_ PUKE_AUDIO_HW_CTX Ctx);

VOID UkeAudioHwSetPowerState(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN PowerOn);

VOID UkeAudioHwFlushTelemetry(_Inout_ PUKE_AUDIO_HW_CTX Ctx);

/* Stream buffer & state hooks called by CUkeWaveRtStream */
VOID UkeAudioHwAttachStreamBuffer(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _In_opt_ UINT8 *BufferVa,
    _In_ ULONG BufferBytes,
    _In_ ULONG NotifyCount
);

VOID UkeAudioHwSetNotifyEvent(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _In_opt_ PKEVENT Event
);

NTSTATUS UkeAudioHwSetStreamRun(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _In_ BOOLEAN Run,
    _In_ BOOLEAN ResetPosition
);

VOID UkeAudioHwGetPosition(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _Out_ PULONGLONG PlayOffset,
    _Out_ PULONGLONG WriteOffset
);

/* Topology volume/mute hooks */
VOID UkeAudioHwSetSpeakerVolume(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG Percent);
LONG UkeAudioHwGetSpeakerVolume(_In_ PUKE_AUDIO_HW_CTX Ctx);
VOID UkeAudioHwSetSpeakerMute(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN Muted);
BOOLEAN UkeAudioHwGetSpeakerMute(_In_ PUKE_AUDIO_HW_CTX Ctx);

VOID UkeAudioHwSetMicVolume(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG Percent);
LONG UkeAudioHwGetMicVolume(_In_ PUKE_AUDIO_HW_CTX Ctx);
VOID UkeAudioHwSetMicGainDb(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG RelGainDb);
LONG UkeAudioHwGetMicGainDb(_In_ PUKE_AUDIO_HW_CTX Ctx);
VOID UkeAudioHwSetMicMute(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN Muted);
BOOLEAN UkeAudioHwGetMicMute(_In_ PUKE_AUDIO_HW_CTX Ctx);

#ifdef __cplusplus
}
#endif
