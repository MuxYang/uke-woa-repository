// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntifs.h>
#pragma warning(pop)

#include "uke_audio_hw.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DECLARE_PROVIDER(g_UkeAudioTrace);

static const GUID UKE_GUID_TARGET_DEV_QUERY_REMOVE = {
    0xCB3A4005U, 0x46F0U, 0x11D0U, { 0xB0U, 0x8FU, 0x00U, 0x60U, 0x97U, 0x13U, 0x05U, 0x3FU }
};
static const GUID UKE_GUID_TARGET_DEV_REMOVE_COMPLETE = {
    0xCB3A4006U, 0x46F0U, 0x11D0U, { 0xB0U, 0x8FU, 0x00U, 0x60U, 0x97U, 0x13U, 0x05U, 0x3FU }
};
#include <uke/adsp_ioctl.h>
#include "uke_qup_i2c_hw.h"
#include "uke_wpss_smmu.h"

/* {554B4502-4155-4449-0000-00000000000A} */
static const GUID GUID_UKE_ARB_CLIENT_AUDIO = {
    0x554B4502U, 0x4155U, 0x4449U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0AU }
};

extern VOID UkeArmDcCivacRange(PVOID Va, SIZE_T Len);

/* Physical MMIO addresses (SM7675 / xiaomi-uke verified from uke-cliffs7-board.dts) */
#define UKE_AUDIO_CMDDB_PHYS        0x81C60000ULL
#define UKE_AUDIO_CMDDB_SIZE        0x00020000U
#define UKE_AUDIO_RSC_PHYS          0x17A20000ULL
#define UKE_AUDIO_RSC_SIZE          0x00010000U
#define UKE_AUDIO_I2C9_PHYS         0x0088C000ULL
#define UKE_AUDIO_TLMM_PHYS         0x0F100000ULL
#define UKE_AUDIO_TLMM_SPAN         0x000B3000U
#define UKE_AUDIO_LPI_TLMM_PHYS     0x06E80000ULL
#define UKE_AUDIO_LPI_TLMM_SPAN     0x00017000U
#define UKE_AUDIO_TX_MACRO_PHYS     0x06AE0000ULL
#define UKE_AUDIO_TX_MACRO_SPAN     0x00001000U
#define UKE_AUDIO_VA_MACRO_PHYS     0x06D44000ULL
#define UKE_AUDIO_VA_MACRO_SPAN     0x00001000U
#define UKE_AUDIO_VA_MUX_PHYS       0x06E28000ULL
#define UKE_AUDIO_SWR_RX_PHYS       0x06AD0000ULL
#define UKE_AUDIO_SWR_TX_PHYS       0x06D30000ULL
#define UKE_AUDIO_SWR_TX_SPAN       0x00010000U
#define UKE_AUDIO_APPS_SMMU_PHYS    0x15000000ULL
#define UKE_AUDIO_SMMU_SMR_VAL0     0x80801001U /* VALID=1 | MASK=0x0080 | SID=0x1001 */
#define UKE_AUDIO_SMMU_SMR_VAL1     0x80001061U /* VALID=1 | MASK=0x0000 | SID=0x1061 */
#define UKE_AUDIO_SMMU_PT_BYTES     (16U * UKE_SMMU_PAGE_SIZE)
#define UKE_AUDIO_IOVA_PLAY         0x10000000ULL
#define UKE_AUDIO_IOVA_CAP          0x10020000ULL
#define UKE_AUDIO_SMMU_SID_PREFIX   (1ULL << 32) /* qcom,smmu-sid-mask=0x0f, sid=0x1 */

#define UKE_AUDIO_GPR_PORT_PLAY     0x2010U
#define UKE_AUDIO_GPR_PORT_CAP      0x2020U
#define UKE_AUDIO_GPR_PORT_PRM      0x2030U

static const UINT8  g_AmpAddrs[UKE_FS19XX_AMP_COUNT] = {
    UKE_FS19XX_ADDR_TL, UKE_FS19XX_ADDR_TR, UKE_FS19XX_ADDR_BL, UKE_FS19XX_ADDR_BR
};
static const UINT32 g_AmpResetGpios[UKE_FS19XX_AMP_COUNT] = {
    UKE_FS19XX_GPIO_RST_TL, UKE_FS19XX_GPIO_RST_TR, UKE_FS19XX_GPIO_RST_BL, UKE_FS19XX_GPIO_RST_BR
};

/* =========================================================================
 * Timing & Registry Telemetry Helpers
 * ========================================================================= */

static VOID UkeAudioSleepMs(_In_ ULONG Ms)
{
    LARGE_INTEGER li;
    if (Ms == 0U) {
        return;
    }
    li.QuadPart = -((LONGLONG)Ms * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &li);
}

static ULONGLONG UkeAudioNowMs(VOID)
{
    return (ULONGLONG)(KeQueryInterruptTime() / 10000ULL);
}

static UINT32 RdLe32(const UINT8 *p)
{
    return ((UINT32)p[0]) | (((UINT32)p[1]) << 8U) |
           (((UINT32)p[2]) << 16U) | (((UINT32)p[3]) << 24U);
}

static UINT16 RdLe16(const UINT8 *p)
{
    return (UINT16)(((UINT32)p[0]) | (((UINT32)p[1]) << 8U));
}

static VOID UkeAudioWriteParamDword(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ PCWSTR Name, _In_ ULONG Val)
{
    OBJECT_ATTRIBUTES oaSvc, oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING sub, valName;
    NTSTATUS st;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Ctx->SvcPath.Length == 0 || Ctx->SvcPath.Buffer == NULL) {
        return;
    }
    InitializeObjectAttributes(&oaSvc, &Ctx->SvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(st)) {
        return;
    }
    RtlInitUnicodeString(&sub, L"Parameters");
    InitializeObjectAttributes(&oaParams, &sub, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    st = ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(st)) {
        RtlInitUnicodeString(&valName, Name);
        (void)ZwSetValueKey(paramsKey, &valName, 0, REG_DWORD, &Val, sizeof(Val));
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static ULONG UkeAudioReadParamDword(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ PCWSTR Name, _In_ ULONG Default)
{
    OBJECT_ATTRIBUTES oaSvc, oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING sub, valName;
    NTSTATUS st;
    ULONG value = Default;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG len = 0U;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Ctx->SvcPath.Length == 0 || Ctx->SvcPath.Buffer == NULL) {
        return Default;
    }
    InitializeObjectAttributes(&oaSvc, &Ctx->SvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwOpenKey(&svcKey, KEY_QUERY_VALUE, &oaSvc);
    if (!NT_SUCCESS(st)) {
        return Default;
    }
    RtlInitUnicodeString(&sub, L"Parameters");
    InitializeObjectAttributes(&oaParams, &sub, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    st = ZwOpenKey(&paramsKey, KEY_QUERY_VALUE, &oaParams);
    if (NT_SUCCESS(st)) {
        RtlInitUnicodeString(&valName, Name);
        RtlZeroMemory(buf, sizeof(buf));
        st = ZwQueryValueKey(paramsKey, &valName, KeyValuePartialInformation, buf, sizeof(buf), &len);
        if (NT_SUCCESS(st) && len >= FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)) {
            const KEY_VALUE_PARTIAL_INFORMATION *info = (const KEY_VALUE_PARTIAL_INFORMATION *)buf;
            if (info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
                value = *(const ULONG *)info->Data;
            }
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
    return value;
}

VOID UkeAudioHwFlushTelemetry(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    if (Ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    UkeAudioWriteParamDword(Ctx, L"HwInitStage", Ctx->HwInitStage);
    UkeAudioWriteParamDword(Ctx, L"LastError", Ctx->LastError);
    UkeAudioWriteParamDword(Ctx, L"ArbRetryCount", Ctx->ArbRetryCount);
    UkeAudioWriteParamDword(Ctx, L"ArbLastRetryStatus", Ctx->ArbLastRetryStatus);
    UkeAudioWriteParamDword(Ctx, L"AdspReady", Ctx->AdspReady ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"PresetLoaded", Ctx->PresetLoaded ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"AmpFoundMask", Ctx->AmpFoundMask);
    UkeAudioWriteParamDword(Ctx, L"AmpStartedMask", Ctx->AmpStartedMask);
    UkeAudioWriteParamDword(Ctx, L"AmpLastReadyMask", Ctx->AmpLastReadyMask);
    UkeAudioWriteParamDword(Ctx, L"AmpLastStartStatus", Ctx->AmpLastStartStatus);
    UkeAudioWriteParamDword(Ctx, L"AmpRecoveryCount", Ctx->AmpRecoveryCount);
    UkeAudioWriteParamDword(Ctx, L"AmpChipId0", Ctx->AmpChipIds[0]);
    UkeAudioWriteParamDword(Ctx, L"AmpChipId1", Ctx->AmpChipIds[1]);
    UkeAudioWriteParamDword(Ctx, L"AmpChipId2", Ctx->AmpChipIds[2]);
    UkeAudioWriteParamDword(Ctx, L"AmpChipId3", Ctx->AmpChipIds[3]);
    UkeAudioWriteParamDword(Ctx, L"AmpPllLockedMask", Ctx->AmpPllLockedMask);
    UkeAudioWriteParamDword(Ctx, L"AmpsPowered", Ctx->AmpsPowered ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"PrmVoted", Ctx->PrmVoted ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"LpiTdmConfigured", Ctx->LpiTdmConfigured ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"PlayGraphOpen", Ctx->PlayGraphOpen ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"CapGraphOpen", Ctx->CapGraphOpen ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"LastArOpcode", Ctx->LastArOpcode);
    UkeAudioWriteParamDword(Ctx, L"LastArStatus", Ctx->LastArStatus);
    UkeAudioWriteParamDword(Ctx, L"PlayBuffersSent", Ctx->PlayBuffersSent);
    UkeAudioWriteParamDword(Ctx, L"PlayDoneCount", Ctx->PlayDoneCount);
    UkeAudioWriteParamDword(Ctx, L"PlayGraphStarts", Ctx->PlayGraphStarts);
    UkeAudioWriteParamDword(Ctx, L"PlayGraphStops", Ctx->PlayGraphStops);
    UkeAudioWriteParamDword(Ctx, L"PlayWarmResumes", Ctx->PlayWarmResumes);
    UkeAudioWriteParamDword(Ctx, L"PlaySilentChunks", Ctx->PlaySilentChunks);
    UkeAudioWriteParamDword(Ctx, L"RenderStopResets", Ctx->RenderStopResets);
    UkeAudioWriteParamDword(Ctx, L"RenderRunning", (ULONG)InterlockedCompareExchange(&Ctx->Render.Running, 0, 0));
    UkeAudioWriteParamDword(Ctx, L"PlaySubmitFailures", Ctx->PlaySubmitFailures);
    UkeAudioWriteParamDword(Ctx, L"CapSubmitFailures", Ctx->CapSubmitFailures);
    UkeAudioWriteParamDword(Ctx, L"StreamReceiveTimeouts", Ctx->StreamReceiveTimeouts);
    UkeAudioWriteParamDword(Ctx, L"PlayLateResponseCount", Ctx->PlayLateResponseCount);
    UkeAudioWriteParamDword(Ctx, L"CapBuffersRecvd", Ctx->CapBuffersRecvd);
    UkeAudioWriteParamDword(Ctx, L"CapDoneStatus", Ctx->CapDoneStatus);
    UkeAudioWriteParamDword(Ctx, L"CapReportedBytes", Ctx->CapReportedBytes);
    UkeAudioWriteParamDword(Ctx, L"CapDspTimestampLo", Ctx->CapDspTimestampLo);
    UkeAudioWriteParamDword(Ctx, L"CapBadResponseCount", Ctx->CapBadResponseCount);
    UkeAudioWriteParamDword(Ctx, L"CapDmaProbeChangedWords", Ctx->CapDmaProbeChangedWords);
    UkeAudioWriteParamDword(Ctx, L"CapDmaProbeUnchangedWords", Ctx->CapDmaProbeUnchangedWords);
    UkeAudioWriteParamDword(Ctx, L"CapLateResponseCount", Ctx->CapLateResponseCount);
    UkeAudioWriteParamDword(Ctx, L"CapPrepareDeviceStatus", Ctx->CapGraphStatus[0]);
    UkeAudioWriteParamDword(Ctx, L"CapPrepareStreamStatus", Ctx->CapGraphStatus[1]);
    UkeAudioWriteParamDword(Ctx, L"CapStartDeviceStatus", Ctx->CapGraphStatus[2]);
    UkeAudioWriteParamDword(Ctx, L"CapStartStreamStatus", Ctx->CapGraphStatus[3]);
    UkeAudioWriteParamDword(Ctx, L"WcdAdcClockReadback", Ctx->WcdAdcClockReadback);
    UkeAudioWriteParamDword(Ctx, L"WcdMicRoutingReadback", Ctx->WcdMicRoutingReadback);
    UkeAudioWriteParamDword(Ctx, L"WcdMicBiasTrimReadback", Ctx->WcdMicBiasTrimReadback);
    UkeAudioWriteParamDword(Ctx, L"WcdAdcLiveReadback", Ctx->WcdAdcLiveReadback);
    UkeAudioWriteParamDword(Ctx, L"TxDec5LiveReadback", Ctx->TxDec5LiveReadback);
    UkeAudioWriteParamDword(Ctx, L"CapDmaPeakAbs", Ctx->CapDmaPeakAbs);
    UkeAudioWriteParamDword(Ctx, L"CapPcmStatsCaptured", Ctx->CapPcmStatsCaptured ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"CapPcmChunkSamples", Ctx->CapPcmChunkSamples);
    UkeAudioWriteParamDword(Ctx, L"CapPcmZeroSamples", Ctx->CapPcmZeroSamples);
    UkeAudioWriteParamDword(Ctx, L"CapPcmNonZeroSamples", Ctx->CapPcmNonZeroSamples);
    UkeAudioWriteParamDword(Ctx, L"CapPcmMinS16", Ctx->CapPcmMinS16);
    UkeAudioWriteParamDword(Ctx, L"CapPcmMaxS16", Ctx->CapPcmMaxS16);
    UkeAudioWriteParamDword(Ctx, L"CapPcmFirstPair", Ctx->CapPcmFirstPair);
    UkeAudioWriteParamDword(Ctx, L"CapPcmSecondPair", Ctx->CapPcmSecondPair);
    UkeAudioWriteParamDword(Ctx, L"CapPeakAbs", Ctx->CapPeakAbs);
    UkeAudioWriteParamDword(Ctx, L"MicMuted", (ULONG)InterlockedCompareExchange(&Ctx->MicMuted, 0, 0));
    UkeAudioWriteParamDword(Ctx, L"CapInFlight", Ctx->CapInFlight);
    UkeAudioWriteParamDword(Ctx, L"SwrTxHwVer", Ctx->SwrTxHwVer);
    UkeAudioWriteParamDword(Ctx, L"SwrTxLinkSts", Ctx->SwrTxLinkSts);
    UkeAudioWriteParamDword(Ctx, L"SwrTxSlvSts", Ctx->SwrTxSlvSts);
    UkeAudioWriteParamDword(Ctx, L"WcdTxDevNum", Ctx->WcdTxDevNum);
    UkeAudioWriteParamDword(Ctx, L"WcdChipId", Ctx->WcdChipId);
    UkeAudioWriteParamDword(Ctx, L"MicCodecReady", Ctx->MicCodecReady ? 1U : 0U);
    UkeAudioWriteParamDword(Ctx, L"MicPrmClkSts", Ctx->MicPrmClkSts);
    UkeAudioWriteParamDword(Ctx, L"MicVrmVoteMask", Ctx->MicVrmVoteMask);
    /* .50 registry A/B: requested and effective selector values.  The
     * MicMapSel/MicBiasFix values themselves are never overwritten, so the
     * configured request survives reboots for the next A/B arm. */
    UkeAudioWriteParamDword(Ctx, L"MicMapSelEffective", Ctx->MicMapSel);
    UkeAudioWriteParamDword(Ctx, L"MicMapSelRequested", Ctx->MicMapSelRequested);
    UkeAudioWriteParamDword(Ctx, L"MicMapRejected", Ctx->MicMapRejected);
    UkeAudioWriteParamDword(Ctx, L"MicSlavePort", Ctx->MicMap.SlavePort);
    UkeAudioWriteParamDword(Ctx, L"MicMasterPort", Ctx->MicMap.MasterPort);
    UkeAudioWriteParamDword(Ctx, L"MicChannelMask", Ctx->MicMap.ChannelMask);
    UkeAudioWriteParamDword(Ctx, L"MicSwrOffset", Ctx->MicMap.Offset);
    UkeAudioWriteParamDword(Ctx, L"MicSwrInterval", Ctx->MicMap.Interval);
    UkeAudioWriteParamDword(Ctx, L"MicSwrLane", Ctx->MicMap.Lane);
    UkeAudioWriteParamDword(Ctx, L"MicDecimatorMask", Ctx->MicMap.DecimatorMask);
    UkeAudioWriteParamDword(Ctx, L"MicBiasFixEffective", Ctx->MicBiasFix);
    UkeAudioWriteParamDword(Ctx, L"MicBiasFixRequested", Ctx->MicBiasFixRequested);
    UkeAudioWriteParamDword(Ctx, L"MicBiasFixRejected", Ctx->MicBiasFixRejected);
    UkeAudioWriteParamDword(Ctx, L"MicFrameSelEffective", Ctx->MicFrameSel);
    UkeAudioWriteParamDword(Ctx, L"MicFrameSelRequested", Ctx->MicFrameSelRequested);
    UkeAudioWriteParamDword(Ctx, L"MicFrameRejected", Ctx->MicFrameRejected);
    UkeAudioWriteParamDword(Ctx, L"MicSwrFrameEffective", Ctx->MicSwrFrameEffective);
    UkeAudioWriteParamDword(Ctx, L"MicHCtrlSelEffective", Ctx->MicHCtrlSel);
    UkeAudioWriteParamDword(Ctx, L"MicHCtrlSelRequested", Ctx->MicHCtrlSelRequested);
    UkeAudioWriteParamDword(Ctx, L"MicHCtrlRejected", Ctx->MicHCtrlRejected);
    UkeAudioWriteParamDword(Ctx, L"MicSnapEnEffective", Ctx->MicSnapEn);
    UkeAudioWriteParamDword(Ctx, L"MicSnapEnRequested", Ctx->MicSnapEnRequested);
    UkeAudioWriteParamDword(Ctx, L"MicSnapRejected", Ctx->MicSnapRejected);
    UkeAudioWriteParamDword(Ctx, L"MicTxfeInitEffective", Ctx->MicTxfeInit);
    UkeAudioWriteParamDword(Ctx, L"MicTxfeInitRequested", Ctx->MicTxfeInitRequested);
    UkeAudioWriteParamDword(Ctx, L"MicTxfeInitRejected", Ctx->MicTxfeInitRejected);
    UkeAudioWriteParamDword(Ctx, L"MicInputSelEffective", Ctx->MicInputSel);
    UkeAudioWriteParamDword(Ctx, L"MicInputSelRequested", Ctx->MicInputSelRequested);
    UkeAudioWriteParamDword(Ctx, L"MicInputSelRejected", Ctx->MicInputSelRejected);
    UkeAudioWriteParamDword(Ctx, L"MicBias1OrderEffective", Ctx->MicBias1Order);
    UkeAudioWriteParamDword(Ctx, L"MicBias1OrderRequested", Ctx->MicBias1OrderRequested);
    UkeAudioWriteParamDword(Ctx, L"MicBias1OrderRejected", Ctx->MicBias1OrderRejected);
    UkeAudioWriteParamDword(Ctx, L"MicBias1OrderApplied", Ctx->MicBias1OrderApplied);
    UkeAudioWriteParamDword(Ctx, L"MicBias1OrderFailedReg", Ctx->MicBias1OrderResult.FailedReg);
    UkeAudioWriteParamDword(Ctx, L"MicBias1RollbackPending", Ctx->MicBias1OrderResult.RollbackPending);
    UkeAudioWriteParamDword(Ctx, L"MicBias1AlreadyPowered", Ctx->MicBias1OrderResult.AlreadyPowered);
    UkeAudioWriteParamDword(Ctx, L"MicHpfBypassEffective", Ctx->MicHpfBypass);
    UkeAudioWriteParamDword(Ctx, L"MicHpfBypassRequested", Ctx->MicHpfBypassRequested);
    UkeAudioWriteParamDword(Ctx, L"MicHpfBypassRejected", Ctx->MicHpfBypassRejected);
    UkeAudioWriteParamDword(Ctx, L"MicAdc3GainRequested", Ctx->MicAdc3GainRequested);
    UkeAudioWriteParamDword(Ctx, L"MicSelectorReloadCount", Ctx->MicSelectorReloadCount);
    UkeAudioWriteParamDword(Ctx, L"MicCodecReinitCount", Ctx->MicCodecReinitCount);
    UkeAudioWriteParamDword(Ctx, L"SwrMapMasterP3B0", Ctx->SwrMapMasterP3[0]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapMasterP3B1", Ctx->SwrMapMasterP3[1]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapMasterP4B0", Ctx->SwrMapMasterP4[0]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapMasterP4B1", Ctx->SwrMapMasterP4[1]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapSlaveP1B0", Ctx->SwrMapSlaveP1[0]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapSlaveP1B1", Ctx->SwrMapSlaveP1[1]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapSlaveP2B0", Ctx->SwrMapSlaveP2[0]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapSlaveP2B1", Ctx->SwrMapSlaveP2[1]);
    UkeAudioWriteParamDword(Ctx, L"SwrMapAuditErrors", Ctx->SwrMapAuditErrors);
    UkeAudioWriteParamDword(Ctx, L"WcdBiasCtl1", Ctx->WcdBiasCtl1);
    UkeAudioWriteParamDword(Ctx, L"WcdBiasCtl2", Ctx->WcdBiasCtl2);
    UkeAudioWriteParamDword(Ctx, L"WcdBiasCtl3", Ctx->WcdBiasCtl3);
    UkeAudioWriteParamDword(Ctx, L"VaMuxBefore", Ctx->VaMuxBefore);
    UkeAudioWriteParamDword(Ctx, L"VaMuxAfter", Ctx->VaMuxAfter);
    UkeAudioWriteParamDword(Ctx, L"VaMuxReg", Ctx->VaMuxReg);
    UkeAudioWriteParamDword(Ctx, L"VaMacroReg00", Ctx->VaMacroRegs[0]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroReg04", Ctx->VaMacroRegs[1]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroReg08", Ctx->VaMacroRegs[2]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroReg80", Ctx->VaMacroRegs[3]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroRegD0", Ctx->VaSwrMicCtlRegs[0]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroRegD4", Ctx->VaSwrMicCtlRegs[1]);
    UkeAudioWriteParamDword(Ctx, L"VaMacroRegD8", Ctx->VaSwrMicCtlRegs[2]);
    UkeAudioWriteParamDword(Ctx, L"TxMacroReg00", Ctx->TxMacroRegs[0]);
    UkeAudioWriteParamDword(Ctx, L"TxMacroReg04", Ctx->TxMacroRegs[1]);
    UkeAudioWriteParamDword(Ctx, L"TxMacroReg08", Ctx->TxMacroRegs[2]);
    UkeAudioWriteParamDword(Ctx, L"TxMacroReg90", Ctx->TxMacroRegs[3]);
    UkeAudioWriteParamDword(Ctx, L"Tx5PathCfg0Live", Ctx->Tx5PathCfg0Live);
    UkeAudioWriteParamDword(Ctx, L"WcdReg3481", Ctx->WcdReg3481);
    UkeAudioWriteParamDword(Ctx, L"WcdReg34AB", Ctx->WcdReg34AB);
    UkeAudioWriteParamDword(Ctx, L"WcdTxModeDbgReadback", Ctx->WcdTxModeDbgReadback);
    UkeAudioWriteParamDword(Ctx, L"SwrTxCompParams", Ctx->SwrTxCompParams);
    UkeAudioWriteParamDword(Ctx, L"SwrTxCompSts", Ctx->SwrTxCompSts);
    UkeAudioWriteParamDword(Ctx, L"SwrTxEe0Sts", Ctx->SwrTxEe0Sts);
    UkeAudioWriteParamDword(Ctx, L"SwrTxIntSts", Ctx->SwrTxIntSts);
    UkeAudioWriteParamDword(Ctx, L"SwrTxMcpSts", Ctx->SwrTxMcpSts);
    UkeAudioWriteParamDword(Ctx, L"SwrTxFirstIgnoredCommand", Ctx->SwrTxFirstIgnoredCommand);
    UkeAudioWriteParamDword(Ctx, L"SwrTxReadIdMismatchCount", Ctx->SwrTxReadIdMismatchCount);
    UkeAudioWriteParamDword(Ctx, L"SwrTxReadFailureCount", Ctx->SwrTxReadFailureCount);
    UkeAudioWriteParamDword(Ctx, L"SwrBankSwitchIrq", Ctx->SwrBankSwitchIrq);
    UkeAudioWriteParamDword(Ctx, L"SwrCapAfterSwitch", Ctx->SwrCapAfterSwitch);
    UkeAudioWriteParamDword(Ctx, L"SwrCapAfterMirror", Ctx->SwrCapAfterMirror);
    UkeAudioWriteParamDword(Ctx, L"SwrCapReapplied", Ctx->SwrCapReapplied);
    UkeAudioWriteParamDword(Ctx, L"SwrCapMasterFrame", Ctx->SwrCapMasterFrame);
    UkeAudioWriteParamDword(Ctx, L"SwrCapMasterPort", Ctx->SwrCapMasterPort);
    UkeAudioWriteParamDword(Ctx, L"SwrCapDp0", Ctx->SwrCapDpSnapshot[0]);
    UkeAudioWriteParamDword(Ctx, L"SwrCapDp1", Ctx->SwrCapDpSnapshot[1]);
    UkeAudioWriteParamDword(Ctx, L"SwrCapDp2", Ctx->SwrCapDpSnapshot[2]);
    UkeAudioWriteParamDword(Ctx, L"SwrRxHwVer", Ctx->SwrRxHwVer);
    UkeAudioWriteParamDword(Ctx, L"SwrDiagTlmmWake", Ctx->SwrDiagTlmmWake);
    UkeAudioWriteParamDword(Ctx, L"SwrDiagGpio12", Ctx->SwrDiagGpio12);
    UkeAudioWriteParamDword(Ctx, L"SmmuAudioSmr0", Ctx->SmmuAudioSmr0);
    if (Ctx->SmmuCbBase != NULL) {
        Ctx->SmmuFsr   = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_FSR));
        Ctx->SmmuFarLo = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_FAR_LO));
    }
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuOk", Ctx->SmmuAudioOk);
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuSmrIdx0", Ctx->SmmuSmrIdx0);
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuSmrIdx1", Ctx->SmmuSmrIdx1);
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuCbIdx", Ctx->SmmuCbIdx);
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuFsr", Ctx->SmmuFsr);
    UkeAudioWriteParamDword(Ctx, L"AudioSmmuFarLo", Ctx->SmmuFarLo);
    UkeAudioWriteParamDword(Ctx, L"PlayMemHandle", Ctx->PlayMemHandle);
    UkeAudioWriteParamDword(Ctx, L"CapMemHandle", Ctx->CapMemHandle);
    UkeAudioWriteParamDword(Ctx, L"RenderBufBytes", Ctx->Render.BufferBytes);
    UkeAudioWriteParamDword(Ctx, L"RenderNotifyCount", Ctx->Render.NotifyCount);
    UkeAudioWriteParamDword(Ctx, L"RenderReadPos", Ctx->Render.ReadPosBytes);
    UkeAudioWriteParamDword(Ctx, L"VolumePercent", (ULONG)Ctx->SpeakerVolumePct);
    UkeAudioWriteParamDword(Ctx, L"Muted", (ULONG)Ctx->SpeakerMuted);
    UkeAudioWriteParamDword(Ctx, L"MicGainDb", (ULONG)InterlockedCompareExchange((volatile LONG *)&Ctx->MicGainDb, 0, 0));
    UkeAudioWriteParamDword(Ctx, L"Tx5VolLive", Ctx->Tx5VolLive);
    UkeAudioWriteParamDword(Ctx, L"SpeakerMaxVol", UKE_FS19XX_VOL_DEFAULT);
}

/* =========================================================================
 * Single-Page MMIO Helper & TLMM GPIO Control
 * ========================================================================= */

static NTSTATUS MapRead32(UINT64 PhysAddr, UINT32 *OutVal)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    UINT32 off = (UINT32)(PhysAddr & 0xFFFULL);

    pa.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    va = MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *OutVal = READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + off));
    MmUnmapIoSpace(va, 0x1000U);
    return STATUS_SUCCESS;
}

static NTSTATUS MapModify32(UINT64 PhysAddr, UINT32 ClearMask, UINT32 SetMask)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    UINT32 off = (UINT32)(PhysAddr & 0xFFFULL);
    UINT32 v;

    pa.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    va = MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (va == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    v = READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + off));
    v = (v & ~ClearMask) | SetMask;
    WRITE_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + off), v);
    (void)READ_REGISTER_ULONG((volatile ULONG *)((UINT8 *)va + off));
    MmUnmapIoSpace(va, 0x1000U);
    return STATUS_SUCCESS;
}

/* Drive SM7675 TLMM GPIO as output high/low. FS19xx reset is active-low:
 * inReset=TRUE -> output LOW (0), inReset=FALSE -> output HIGH (1).
 */
static VOID UkeAudioSetTlmmOutput(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Pin, _In_ BOOLEAN High)
{
    volatile ULONG *cfgReg;
    volatile ULONG *ioReg;
    UINT32 cfg;

    if (Ctx->TlmmBase == NULL || Pin >= 179U) {
        return;
    }
    cfgReg = (volatile ULONG *)(Ctx->TlmmBase + ((SIZE_T)Pin * 0x1000U) + 0x00U);
    ioReg  = (volatile ULONG *)(Ctx->TlmmBase + ((SIZE_T)Pin * 0x1000U) + 0x04U);

    /* Claim APPS EGPIO ownership (BIT12) FIRST if EGPIO_PRESENT (BIT11), then drive output cleanly */
    cfg = READ_REGISTER_ULONG(cfgReg);
    cfg &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6));
    cfg |= (1U << 9);
    if ((cfg & (1U << 11)) != 0U) {
        cfg |= (1U << 12);
        WRITE_REGISTER_ULONG(cfgReg, cfg);
        (void)READ_REGISTER_ULONG(cfgReg);
    }
    WRITE_REGISTER_ULONG(ioReg, High ? (1U << 1) : 0U);
    WRITE_REGISTER_ULONG(cfgReg, cfg);
    (void)READ_REGISTER_ULONG(ioReg);
}

/* =========================================================================
 * Direct Polled I2C9 (QUPv3_1 SE3 @ 0x0088C000) for 4x FourSemi FS19xx
 * ========================================================================= */

static UINT32 I2c9Rd(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Ctx->I2c9Base + Off));
}

static VOID I2c9Wr(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Off, _In_ UINT32 Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->I2c9Base + Off), Val);
}

static NTSTATUS UkeAudioInitI2c9(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UKE_I2C_HW_CONFIG cfg;
    UKE_I2C_WRAP_CLOCK_SPEC wrap;
    PHYSICAL_ADDRESS pa;
    UINT32 tries, cbcr = 0U, core = 0U, core2x = 0U, mahb = 0U, sahb = 0U;
    UINT32 dfsCtrl = 0U, cmd = 0U;
    BOOLEAN ready = FALSE;
    NTSTATUS st;

    if (!UkeI2cLookupHardwareConfig(UKE_AUDIO_I2C9_PHYS, &cfg) ||
        !UkeI2cGetWrapClockSpec(UKE_AUDIO_I2C9_PHYS, &wrap)) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Ensure GCC clocks & wrap1 clocks are enabled (idempotent with uke-qup-i2c) */
    (void)MapRead32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 0x14ULL, &dfsCtrl);
    if ((dfsCtrl & 1U) == 0U) {
        (void)MapModify32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 4ULL, 0xFFFFFFFFU, 0U);
        (void)MapModify32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, 0U, 1U);
        for (tries = 0U; tries < 40U; ++tries) {
            (void)MapRead32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, &cmd);
            if ((cmd & 1U) == 0U) {
                break;
            }
            KeStallExecutionProcessor(25U);
        }
    }
    st = UkeArbClkVoteByGccOffset(&Ctx->Arb, cfg.VoteRegOffset, cfg.VoteMask, TRUE);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    for (tries = 0U; tries < 200U; ++tries) {
        (void)MapRead32(UKE_SM7675_GCC_BASE + cfg.HaltRegOffset, &cbcr);
        (void)MapRead32(UKE_SM7675_GCC_BASE + wrap.CoreCbcrOffset, &core);
        (void)MapRead32(UKE_SM7675_GCC_BASE + wrap.Core2xCbcrOffset, &core2x);
        (void)MapRead32(UKE_SM7675_GCC_BASE + wrap.MAhbCbcrOffset, &mahb);
        (void)MapRead32(UKE_SM7675_GCC_BASE + wrap.SAhbCbcrOffset, &sahb);
        if (UkeI2cIsBranchClockReady(cbcr, 0) &&
            UkeI2cIsBranchClockReady(core, 0) &&
            UkeI2cIsBranchClockReady(core2x, 0) &&
            UkeI2cIsBranchClockReady(mahb, 1) &&
            UkeI2cIsBranchClockReady(sahb, 1)) {
            ready = TRUE;
            break;
        }
        KeStallExecutionProcessor(50U);
    }
    if (!ready) {
        return STATUS_IO_TIMEOUT;
    }

    /* Configure I2C9 pins (GPIO 44/45 func 1 pull-up) */
    for (tries = 0U; tries < 2U; ++tries) {
        UINT64 addr = UKE_SM7675_TLMM_BASE + ((UINT64)cfg.Pins[tries].Pin * UKE_TLMM_PIN_STRIDE);
        UINT32 oldCtl = 0U, newCtl;
        if (NT_SUCCESS(MapRead32(addr, &oldCtl))) {
            newCtl = UkeI2cBuildTlmmCtl(oldCtl, &cfg.Pins[tries]);
            if (newCtl != oldCtl) {
                (void)MapModify32(addr, 0xFFFFFFFFU, newCtl);
            }
        }
    }

    pa.QuadPart = (LONGLONG)UKE_AUDIO_I2C9_PHYS;
    Ctx->I2c9Base = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_GENI_SE_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->I2c9Base == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Verify GENI engine reports I2C protocol and not GPI-DMA locked */
    {
        UINT32 fwRev = I2c9Rd(Ctx, 0x0068U);
        UINT32 dmaRo = I2c9Rd(Ctx, UKE_GENI_DMA_IF_EN_RO);
        if (!UkeI2cIsEngineUsable(fwRev, dmaRo)) {
            /* Some boots have GENI_FW_REVISION_RO at 0x0068 = IF_DISABLE_RO; check 0x0000/0x0078 gracefully */
            UINT32 proto = (I2c9Rd(Ctx, 0x0078U) >> 8U) & 0xFFU;
            if (proto != UKE_GENI_PROTO_I2C && ((fwRev >> 8U) & 0xFFU) != UKE_GENI_PROTO_I2C) {
                /* Proceed anyway if QUP1 SE3 was already configured by uke_qup_i2c */
            }
        }
    }
    return STATUS_SUCCESS;
}

static VOID UkeAudioI2c9Cancel(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i;
    I2c9Wr(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    I2c9Wr(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
    KeMemoryBarrier();
    for (i = 0U; i < 100U; ++i) {
        if ((I2c9Rd(Ctx, UKE_GENI_M_IRQ_STATUS) & UKE_M_IRQ_CMD_CANCEL) != 0U ||
            (I2c9Rd(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
            break;
        }
        KeStallExecutionProcessor(25U);
    }
    if ((I2c9Rd(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
        I2c9Wr(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
        KeMemoryBarrier();
        for (i = 0U; i < 100U; ++i) {
            if ((I2c9Rd(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                break;
            }
            KeStallExecutionProcessor(25U);
        }
    }
    I2c9Wr(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    I2c9Wr(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
}

static NTSTATUS UkeAudioI2c9XferSeg(
    _In_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ UINT8 Addr7,
    _In_ BOOLEAN IsWrite,
    _In_ BOOLEAN Stretch,
    _In_ BOOLEAN FirstSeg,
    _Inout_updates_bytes_(Len) UINT8 *Buf,
    _In_ UINT32 Len
)
{
    UKE_I2C_TIMING_SPEC timing;
    UINT32 pos = 0U;
    ULONGLONG deadline;

    if (Ctx->I2c9Base == NULL || Len == 0U || Len > 16U) {
        return STATUS_INVALID_PARAMETER;
    }

    I2c9Wr(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    I2c9Wr(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    I2c9Wr(Ctx, UKE_GENI_TX_WATERMARK, 0U);
    I2c9Wr(Ctx, UKE_GENI_RX_WATERMARK, 0U);

    if (FirstSeg) {
        UkeI2cSelectTiming(400000U, &timing);
        I2c9Wr(Ctx, UKE_GENI_DMA_MODE_EN, 0U);
        I2c9Wr(Ctx, UKE_GENI_SE_IRQ_EN, 0U);
        I2c9Wr(Ctx, UKE_GENI_GSI_EVENT_EN, 0U);
        I2c9Wr(Ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
        I2c9Wr(Ctx, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
        I2c9Wr(Ctx, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
        I2c9Wr(Ctx, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
        I2c9Wr(Ctx, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
        I2c9Wr(Ctx, UKE_GENI_CLK_SEL, 0U);
        I2c9Wr(Ctx, UKE_GENI_SER_M_CLK_CFG, UkeI2cBuildSerClkCfg(&timing));
        I2c9Wr(Ctx, UKE_I2C_SCL_COUNTERS, UkeI2cBuildSclCounters(&timing));
    }
    I2c9Wr(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    I2c9Wr(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    KeMemoryBarrier();

    if (IsWrite) {
        I2c9Wr(Ctx, UKE_I2C_TX_TRANS_LEN, Len);
        I2c9Wr(Ctx, UKE_I2C_RX_TRANS_LEN, 0U);
    } else {
        I2c9Wr(Ctx, UKE_I2C_TX_TRANS_LEN, 0U);
        I2c9Wr(Ctx, UKE_I2C_RX_TRANS_LEN, Len);
    }

    I2c9Wr(Ctx, UKE_GENI_M_CMD0,
           UkeI2cBuildMCmd0(IsWrite ? UKE_I2C_M_CMD_WRITE : UKE_I2C_M_CMD_READ, Addr7, Stretch ? 1U : 0U));
    KeMemoryBarrier();

    deadline = UkeAudioNowMs() + 50U;
    for (;;) {
        UINT32 mStat;
        if (IsWrite && pos < Len) {
            UINT32 step = ((Len - pos) < 4U) ? (Len - pos) : 4U;
            I2c9Wr(Ctx, UKE_GENI_TX_FIFO0, UkeI2cPackFifoWord(Buf + pos, step));
            pos += step;
        } else if (!IsWrite && pos < Len) {
            UINT32 rxStat = I2c9Rd(Ctx, UKE_GENI_RX_FIFO_STATUS);
            UINT32 words = rxStat & 0x01FFFFFFU;
            while (words > 0U && pos < Len) {
                UINT32 w = I2c9Rd(Ctx, UKE_GENI_RX_FIFO0);
                UINT32 step = ((Len - pos) < 4U) ? (Len - pos) : 4U;
                UkeI2cUnpackFifoWord(w, Buf + pos, step);
                pos += step;
                words--;
            }
        }

        mStat = I2c9Rd(Ctx, UKE_GENI_M_IRQ_STATUS);
        if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) {
            NTSTATUS err = ((mStat & UKE_M_IRQ_GP_IRQ_1_NACK) != 0U) ?
                           STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
            UkeAudioI2c9Cancel(Ctx);
            return err;
        }
        if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) {
            if (!IsWrite && pos < Len) {
                UINT32 rxStat = I2c9Rd(Ctx, UKE_GENI_RX_FIFO_STATUS);
                UINT32 words = rxStat & 0x01FFFFFFU;
                while (words > 0U && pos < Len) {
                    UINT32 w = I2c9Rd(Ctx, UKE_GENI_RX_FIFO0);
                    UINT32 step = ((Len - pos) < 4U) ? (Len - pos) : 4U;
                    UkeI2cUnpackFifoWord(w, Buf + pos, step);
                    pos += step;
                    words--;
                }
            }
            I2c9Wr(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
            return STATUS_SUCCESS;
        }
        if (UkeAudioNowMs() >= deadline) {
            UkeAudioI2c9Cancel(Ctx);
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(10U);
    }
}

/* FS19xx uses 8-bit register address + 16-bit big-endian value */
static NTSTATUS Fs19xxRegWrite(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 Addr, _In_ UINT8 Reg, _In_ UINT16 Val)
{
    UINT8 tx[3];
    tx[0] = Reg;
    tx[1] = (UINT8)((Val >> 8U) & 0xFFU);
    tx[2] = (UINT8)(Val & 0xFFU);
    return UkeAudioI2c9XferSeg(Ctx, Addr, TRUE, FALSE, TRUE, tx, 3U);
}

static NTSTATUS Fs19xxRegRead(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 Addr, _In_ UINT8 Reg, _Out_ UINT16 *OutVal)
{
    UINT8 r = Reg;
    UINT8 rx[2] = { 0U, 0U };
    NTSTATUS st;

    *OutVal = 0U;
    st = UkeAudioI2c9XferSeg(Ctx, Addr, TRUE, TRUE, TRUE, &r, 1U);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = UkeAudioI2c9XferSeg(Ctx, Addr, FALSE, FALSE, FALSE, rx, 2U);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    *OutVal = (UINT16)((((UINT32)rx[0]) << 8U) | (UINT32)rx[1]);
    return STATUS_SUCCESS;
}

static NTSTATUS Fs19xxReadStable(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 Addr, _In_ UINT8 Reg, _Out_ UINT16 *OutVal)
{
    UINT16 prev = 0U, cur = 0U;
    UINT32 i;
    NTSTATUS st;

    for (i = 0U; i < 5U; ++i) {
        st = Fs19xxRegRead(Ctx, Addr, Reg, &cur);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (i > 0U && cur == prev) {
            break;
        }
        prev = cur;
    }
    *OutVal = cur;
    return STATUS_SUCCESS;
}

/* =========================================================================
 * FourSemi FS19xx Preset Loader & Amplifier Lifecycle
 * ========================================================================= */

static NTSTATUS UkeAudioLoadFs19xxPreset(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    HANDLE hFile = NULL;
    NTSTATUS st;
    UINT8 *buf = NULL;
    UINT32 rc;

    RtlInitUnicodeString(&path, UKE_AUDIO_FS19XX_FW_PATH_W);
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    RtlZeroMemory(&fsi, sizeof(fsi));
    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart < 28LL || fsi.EndOfFile.QuadPart > 65536LL) {
        ZwClose(hFile);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    buf = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)fsi.EndOfFile.QuadPart, UKE_AUDIO_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, (ULONG)fsi.EndOfFile.QuadPart, NULL, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st) || iosb.Information != (ULONG_PTR)fsi.EndOfFile.QuadPart) {
        ExFreePoolWithTag(buf, UKE_AUDIO_POOL_TAG);
        return STATUS_IO_DEVICE_ERROR;
    }

    rc = UkeFs19xxParsePreset(buf, (UINT32)fsi.EndOfFile.QuadPart, &Ctx->PresetTable);
    if (rc != 0U) {
        ExFreePoolWithTag(buf, UKE_AUDIO_POOL_TAG);
        return STATUS_DATA_ERROR;
    }

    Ctx->PresetRaw = buf;
    Ctx->PresetRawSize = (UINT32)fsi.EndOfFile.QuadPart;
    Ctx->PresetLoaded = TRUE;
    return STATUS_SUCCESS;
}

static const UKE_FS19XX_DEV_PRESET *Fs19xxFindPresetForAddr(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 Addr)
{
    UINT32 i;
    if (!Ctx->PresetLoaded) {
        return NULL;
    }
    for (i = 0U; i < Ctx->PresetTable.DevCount && i < UKE_FS19XX_AMP_COUNT; ++i) {
        if (Ctx->PresetTable.Devs[i].Valid != 0U && Ctx->PresetTable.Devs[i].Addr == (UINT16)Addr) {
            return &Ctx->PresetTable.Devs[i];
        }
    }
    return NULL;
}

static NTSTATUS Fs19xxApplyUnit(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 I2cAddr, _In_ UINT16 Ctrl, _In_ UINT16 Value)
{
    UINT32 reg  = (UINT32)(Ctrl & 0xFFU);
    UINT32 pos  = (UINT32)((Ctrl >> 8U) & 0xFU);
    UINT32 len  = (UINT32)((Ctrl >> 12U) & 0xFU);
    UINT16 cur  = 0U;
    UINT32 mask;
    NTSTATUS st;

    if (pos == 0xFU && len > 0U) {
        if (len == UKE_FS19XX_OP_DELAY) {
            if (Value <= 100U) {
                UkeAudioSleepMs((ULONG)Value);
            }
            return STATUS_SUCCESS;
        }
        if (len == UKE_FS19XX_OP_WAIT) {
            UINT32 wlen = (UINT32)((Value >> 12U) & 0xFU);
            UINT32 wpos = (UINT32)((Value >> 8U) & 0xFU);
            UINT32 want = (UINT32)(Value & 0xFFU);
            UINT32 tries;
            if (wlen >= 8U) {
                return STATUS_SUCCESS;
            }
            mask = (1U << (wlen + 1U)) - 1U;
            for (tries = 0U; tries < 35U; ++tries) {
                UkeAudioSleepMs(1U);
                st = Fs19xxReadStable(Ctx, I2cAddr, (UINT8)reg, &cur);
                if (!NT_SUCCESS(st)) {
                    return st;
                }
                if ((((UINT32)cur >> wpos) & mask) == want) {
                    return STATUS_SUCCESS;
                }
            }
            return STATUS_SUCCESS;
        }
        return STATUS_SUCCESS;
    }

    if (pos == 0U && len == 15U) {
        return Fs19xxRegWrite(Ctx, I2cAddr, (UINT8)reg, Value);
    }

    mask = (((1U << (len + 1U)) - 1U) << pos) & 0xFFFFU;
    st = Fs19xxReadStable(Ctx, I2cAddr, (UINT8)reg, &cur);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    cur = (UINT16)((((UINT32)cur) & ~mask) | ((((UINT32)Value) << pos) & mask));
    return Fs19xxRegWrite(Ctx, I2cAddr, (UINT8)reg, cur);
}

static NTSTATUS Fs19xxProbeAll(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i, attempt;
    Ctx->AmpFoundMask = 0U;
    for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
        UINT16 cid = 0U;
        NTSTATUS st = STATUS_NO_SUCH_DEVICE;
        Ctx->AmpChipIds[i] = 0U;
        for (attempt = 0U; attempt < 3U; ++attempt) {
            /* Pulse active-low reset LOW 10ms -> HIGH 6ms to reliably wake amp (incl. EGPIO 149) */
            UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], FALSE);
            UkeAudioSleepMs(10U);
            UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], TRUE);
            UkeAudioSleepMs(6U);

            st = Fs19xxRegRead(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_CHIPID, &cid);
            if (NT_SUCCESS(st)) {
                UINT32 hi = (UINT32)((cid >> 8U) & 0xFFU);
                if (hi == UKE_FS19XX_CHIPID_FS19XX || hi == UKE_FS19XX_CHIPID_FS1958) {
                    Ctx->AmpChipIds[i] = cid;
                    Ctx->AmpFoundMask |= (1U << i);
                    break;
                }
            }
        }
        /* Hold amp safely in reset while idle */
        UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], FALSE);
    }
    return (Ctx->AmpFoundMask != 0U) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

/* Called by the playback worker under HwMutex, with the graph closed.
 * No file I/O or GPIO reset in the streaming path. A late preset, clock
 * provider, or amplifier can recover on the next bounded open attempt. */
static NTSTATUS UkeAudioPrepareSpeakers(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    NTSTATUS st;
    if (Ctx->PresetLoaded && Ctx->I2c9Base != NULL && Ctx->AmpFoundMask != 0U) {
        return STATUS_SUCCESS;
    }
    if (Ctx->AmpRecoveryCount != MAXULONG) { ++Ctx->AmpRecoveryCount; }
    if (!Ctx->PresetLoaded) {
        st = UkeAudioLoadFs19xxPreset(Ctx);
        if (!NT_SUCCESS(st)) { return st; }
    }
    if (Ctx->I2c9Base == NULL) {
        st = UkeAudioInitI2c9(Ctx);
        if (!NT_SUCCESS(st)) { return st; }
    }
    return Ctx->AmpFoundMask != 0U ? STATUS_SUCCESS : Fs19xxProbeAll(Ctx);
}

static NTSTATUS Fs19xxStartOne(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Idx)
{
    UINT8 addr = g_AmpAddrs[Idx];
    const UKE_FS19XX_DEV_PRESET *dev = Fs19xxFindPresetForAddr(Ctx, addr);
    UINT16 val = 0U, i2sctrl = 0U;
    UINT32 i;
    NTSTATUS st;

    if (dev == NULL || Ctx->PresetRaw == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    /* Hardware reset pulse (active-low: LOW 10ms -> HIGH 1ms) */
    UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[Idx], FALSE);
    UkeAudioSleepMs(10U);
    UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[Idx], TRUE);
    UkeAudioSleepMs(2U);

    /* Software reset & wait for CHIPINI */
    st = STATUS_IO_TIMEOUT;
    for (i = 0U; i < 5U; ++i) {
        (void)Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PWRCTRL, UKE_FS19XX_PWRCTRL_RESET);
        (void)Fs19xxRegRead(Ctx, addr, UKE_FS19XX_REG_PWRCTRL, &val);
        UkeAudioSleepMs(15U);
        (void)Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PWRCTRL, UKE_FS19XX_PWRCTRL_PWDN);
        if (NT_SUCCESS(Fs19xxRegRead(Ctx, addr, UKE_FS19XX_REG_CHIPINI, &val)) &&
            (val == UKE_FS19XX_CHIPINI_DONE_A || val == UKE_FS19XX_CHIPINI_DONE_B)) {
            st = STATUS_SUCCESS;
            break;
        }
    }
    if (!NT_SUCCESS(st)) {
        return st;
    }

    /* Apply SPKCOEF and OEM common + music scene register tables */
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_SPKCOEF, (UINT16)(dev->Tcoef << 1U));
    if (!NT_SUCCESS(st)) {
        return st;
    }
    for (i = 0U; i < dev->CommonCount; ++i) {
        const UINT8 *p = Ctx->PresetRaw + dev->CommonOffset + (i * 4U);
        st = Fs19xxApplyUnit(Ctx, addr, RdLe16(p), RdLe16(p + 2U));
        if (!NT_SUCCESS(st)) {
            return st;
        }
    }
    for (i = 0U; i < dev->ScenesCount; ++i) {
        const UINT8 *p = Ctx->PresetRaw + dev->ScenesOffset + (i * 6U);
        UINT16 scene = RdLe16(p);
        if ((scene & UKE_FS19XX_SCENE_MUSIC) == 0U) {
            continue;
        }
        st = Fs19xxApplyUnit(Ctx, addr, RdLe16(p + 2U), RdLe16(p + 4U));
        if (!NT_SUCCESS(st)) {
            return st;
        }
    }

    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_DACCTRL, UKE_FS19XX_DACCTRL_MUTE);
    if (!NT_SUCCESS(st)) { return st; }
    UkeAudioSleepMs(10U);
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PWRCTRL, UKE_FS19XX_PWRCTRL_PWDN);
    if (!NT_SUCCESS(st)) { return st; }
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_SYSCTRL, 0U);
    if (!NT_SUCCESS(st)) { return st; }

    /* Configure 48 kHz + DOE + 6.144 MHz BCLK PLL (4 x 32-bit TDM slots) */
    st = Fs19xxReadStable(Ctx, addr, UKE_FS19XX_REG_I2SCTRL, &i2sctrl);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    i2sctrl = (UINT16)((i2sctrl & ~UKE_FS19XX_I2SCTRL_SR_MASK) |
                       UKE_FS19XX_I2SCTRL_SR_48K | UKE_FS19XX_I2SCTRL_DOE);
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_I2SCTRL, i2sctrl);
    if (!NT_SUCCESS(st)) { return st; }

    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_OTPACC, UKE_FS19XX_OTPACC_KEY);
    if (NT_SUCCESS(st)) { st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PLLCTRL1, UKE_FS19XX_PLL_C1); }
    if (NT_SUCCESS(st)) { st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PLLCTRL2, UKE_FS19XX_PLL_C2); }
    if (NT_SUCCESS(st)) { st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PLLCTRL3, UKE_FS19XX_PLL_C3); }
    {
        NTSTATUS relock = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_OTPACC, 0U);
        if (!NT_SUCCESS(st)) { return st; }
        if (!NT_SUCCESS(relock)) { return relock; }
    }

    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_SYSCTRL, UKE_FS19XX_SYSCTRL_ALL_ON);
    if (!NT_SUCCESS(st)) { return st; }
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_PWRCTRL, UKE_FS19XX_PWRCTRL_RUN);
    if (!NT_SUCCESS(st)) { return st; }
    {
        UINT16 volReg = UkeFs19xxScaleVolumeReg(
            (UINT32)InterlockedCompareExchange(&Ctx->SpeakerVolumePct, 0, 0),
            (UINT32)InterlockedCompareExchange(&Ctx->SpeakerMuted, 0, 0)
        );
        st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_VOLCTRL, volReg);
        if (!NT_SUCCESS(st)) { return st; }
    }
    /* Keep DAC muted until BCLK locks PLL */
    st = Fs19xxRegWrite(Ctx, addr, UKE_FS19XX_REG_DACCTRL, UKE_FS19XX_DACCTRL_MUTE);
    if (!NT_SUCCESS(st)) { return st; }
    return STATUS_SUCCESS;
}

static VOID Fs19xxPollAndUnmuteAll(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i, tries;

    Ctx->AmpPllLockedMask = 0U;
    for (tries = 0U; tries < 30U; ++tries) {
        for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
            if ((Ctx->AmpStartedMask & (1U << i)) == 0U || (Ctx->AmpPllLockedMask & (1U << i)) != 0U) {
                continue;
            }
            {
                UINT16 stReg = 0U;
                if (NT_SUCCESS(Fs19xxRegRead(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_STATUS, &stReg)) &&
                    (stReg & UKE_FS19XX_STATUS_PLLS) != 0U) {
                    Ctx->AmpPllLockedMask |= (1U << i);
                }
            }
        }
        if (Ctx->AmpPllLockedMask == Ctx->AmpStartedMask) {
            break;
        }
        UkeAudioSleepMs(10U);
    }

    if (Ctx->AmpPllLockedMask == 0U || InterlockedCompareExchange(&Ctx->SpeakerMuted, 0, 0) != 0) {
        return;
    }
    for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
        if ((Ctx->AmpPllLockedMask & (1U << i)) != 0U) {
            NTSTATUS st = Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_DACCTRL, UKE_FS19XX_DACCTRL_RUN);
            if (!NT_SUCCESS(st)) {
                Ctx->AmpLastStartStatus = (UINT32)st;
                Ctx->AmpPllLockedMask &= ~(1U << i);
                Ctx->AmpStartedMask &= ~(1U << i);
                UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], FALSE);
            }
        }
    }
    UkeAudioSleepMs(10U); /* Factory DAC settling interval before temperature sensing. */
    for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
        if ((Ctx->AmpPllLockedMask & (1U << i)) != 0U) {
            UINT16 tsctrl = 0U;
            if (NT_SUCCESS(Fs19xxReadStable(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_TSCTRL, &tsctrl)) &&
                (tsctrl & UKE_FS19XX_TSCTRL_TSEN) == 0U) {
                (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_TSCTRL,
                                     (UINT16)(tsctrl | UKE_FS19XX_TSCTRL_TSEN));
            }
        }
    }
}

static VOID Fs19xxApplyLiveVolume(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i;
    UINT32 pct = (UINT32)InterlockedCompareExchange(&Ctx->SpeakerVolumePct, 0, 0);
    UINT32 muted = (UINT32)InterlockedCompareExchange(&Ctx->SpeakerMuted, 0, 0);
    UINT16 volReg = UkeFs19xxScaleVolumeReg(pct, muted);

    if (!Ctx->AmpsPowered) {
        return;
    }
    for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
        if ((Ctx->AmpStartedMask & (1U << i)) == 0U) {
            continue;
        }
        (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_VOLCTRL, volReg);
        if ((Ctx->AmpPllLockedMask & (1U << i)) != 0U) {
            (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_DACCTRL,
                                 muted ? UKE_FS19XX_DACCTRL_MUTE : UKE_FS19XX_DACCTRL_RUN);
        }
    }
}

static VOID Fs19xxStopAll(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i;
    if (Ctx->AmpsPowered) {
        for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
            if ((Ctx->AmpStartedMask & (1U << i)) != 0U) {
                (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_DACCTRL, UKE_FS19XX_DACCTRL_MUTE);
            }
        }
        UkeAudioSleepMs(10U); /* Factory mute-to-powerdown interval. */
    }
    for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
        if ((Ctx->AmpStartedMask & (1U << i)) != 0U && Ctx->AmpsPowered) {
            (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_PWRCTRL, UKE_FS19XX_PWRCTRL_PWDN);
            (void)Fs19xxRegWrite(Ctx, g_AmpAddrs[i], UKE_FS19XX_REG_SYSCTRL, 0U);
        }
        UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], FALSE);
    }
    Ctx->AmpsPowered = FALSE;
    Ctx->AmpStartedMask = 0U;
    Ctx->AmpPllLockedMask = 0U;
}

/* =========================================================================
 * ADSP (\DosDevices\UkeAdsp) IOCTL Client & AudioReach Helpers
 * ========================================================================= */

static NTSTATUS UkeAudioAdspTargetChangeCb(
    _In_ PVOID NotificationStructure,
    _In_opt_ PVOID Context
)
{
    PTARGET_DEVICE_REMOVAL_NOTIFICATION notif = (PTARGET_DEVICE_REMOVAL_NOTIFICATION)NotificationStructure;
    PUKE_AUDIO_HW_CTX ctx = (PUKE_AUDIO_HW_CTX)Context;

    if (ctx == NULL || notif == NULL) {
        return STATUS_SUCCESS;
    }
    if (IsEqualGUID(&notif->Event, &UKE_GUID_TARGET_DEV_QUERY_REMOVE) ||
        IsEqualGUID(&notif->Event, &UKE_GUID_TARGET_DEV_REMOVE_COMPLETE)) {
        PFILE_OBJECT fileObj;
        /* Keep the notification cookie for synchronous unregister outside
         * this callback. Cleanup must be able to wait for the last callback. */
        ExAcquireFastMutex(&ctx->AdspTargetLock);
        InterlockedExchange(&ctx->AdspTargetRemoved, 1L);
        fileObj = ctx->AdspFileObj;
        ctx->AdspFileObj = NULL;
        ctx->AdspDevObj = NULL;
        ctx->AdspReady = FALSE;
        ExReleaseFastMutex(&ctx->AdspTargetLock);
        if (fileObj != NULL) {
            ObDereferenceObject(fileObj);
        }
        InterlockedExchange(&ctx->QuiescePending, 1L);
        KeSetEvent(&ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
        UKE_TRACE_LIFECYCLE(g_UkeAudioTrace, "AdspTargetRemove", STATUS_SUCCESS, 0U);
    }
    return STATUS_SUCCESS;
}

static VOID UkeAudioCloseAdspTarget(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    PVOID notifyEntry = NULL;
    PFILE_OBJECT fileObj = NULL;

    ExAcquireFastMutex(&Ctx->AdspTargetLock);
    notifyEntry = Ctx->AdspPnpNotify;
    Ctx->AdspPnpNotify = NULL;
    fileObj = Ctx->AdspFileObj;
    Ctx->AdspFileObj = NULL;
    Ctx->AdspDevObj = NULL;
    Ctx->AdspReady = FALSE;
    ExReleaseFastMutex(&Ctx->AdspTargetLock);

    if (notifyEntry != NULL) {
        (void)IoUnregisterPlugPlayNotificationEx(notifyEntry);
    }
    if (fileObj != NULL) {
        ObDereferenceObject(fileObj);
    }
}

static NTSTATUS UkeAudioAdspIoCompletion(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS UkeAudioCallAdspIoctl(
    _In_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ ULONG IoControlCode,
    _In_reads_bytes_opt_(InLen) PVOID InBuf,
    _In_ ULONG InLen,
    _Out_writes_bytes_opt_(OutLen) PVOID OutBuf,
    _In_ ULONG OutLen
)
{
    KEVENT ev;
    PIO_STACK_LOCATION stack;
    PVOID wire = InLen != 0U ? InBuf : OutBuf;
    PIRP irp;
    NTSTATUS st;
    PFILE_OBJECT fileObj = NULL;
    PDEVICE_OBJECT devObj = NULL;

    /* Every caller supplies nonpaged context buffers serialized by HwMutex.
     * METHOD_BUFFERED permits the response to overwrite the request. */
    if (METHOD_FROM_CTL_CODE(IoControlCode) != METHOD_BUFFERED || wire == NULL ||
        (OutLen != 0U && OutBuf == NULL) || (InLen != 0U && InLen < OutLen)) {
        return STATUS_INVALID_PARAMETER;
    }
    ExAcquireFastMutex(&Ctx->AdspTargetLock);
    if (Ctx->AdspFileObj != NULL && Ctx->AdspDevObj != NULL &&
        InterlockedCompareExchange(&Ctx->AdspTargetRemoved, 0L, 0L) == 0L) {
        fileObj = Ctx->AdspFileObj;
        devObj = Ctx->AdspDevObj;
        ObReferenceObject(fileObj);
    }
    ExReleaseFastMutex(&Ctx->AdspTargetLock);

    if (devObj == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    /* Keep ownership through completion, including the timeout/cancel race.
     * A completed IoBuildDeviceIoControlRequest IRP can already have been freed. */
    irp = IoAllocateIrp(devObj->StackSize, FALSE);
    if (irp == NULL) {
        ObDereferenceObject(fileObj);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    irp->RequestorMode = KernelMode;
    irp->AssociatedIrp.SystemBuffer = wire;
    irp->Flags = IRP_BUFFERED_IO;
    irp->Tail.Overlay.Thread = PsGetCurrentThread();
    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    stack->FileObject = fileObj;
    stack->Parameters.DeviceIoControl.IoControlCode = IoControlCode;
    stack->Parameters.DeviceIoControl.InputBufferLength = InLen;
    stack->Parameters.DeviceIoControl.OutputBufferLength = OutLen;
    IoSetCompletionRoutine(irp, UkeAudioAdspIoCompletion, &ev, TRUE, TRUE, TRUE);
    (void)IoCallDriver(devObj, irp);
    {
        LARGE_INTEGER waitTo;
        waitTo.QuadPart = -100000000LL;
        st = KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, &waitTo);
        if (st == STATUS_TIMEOUT) {
            (void)IoCancelIrp(irp);
            (void)KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
            st = STATUS_IO_TIMEOUT;
        } else {
            st = irp->IoStatus.Status;
            if (NT_SUCCESS(st) && irp->IoStatus.Information != OutLen) {
                st = STATUS_DEVICE_PROTOCOL_ERROR;
            }
            if (NT_SUCCESS(st) && OutLen != 0U && wire != OutBuf) {
                RtlCopyMemory(OutBuf, wire, OutLen);
            }
        }
    }
    IoFreeIrp(irp);
    ObDereferenceObject(fileObj);
    return st;
}

static NTSTATUS UkeAudioEnsureAdspConnected(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UKE_ADSP_STATUS *stBuf = &Ctx->IoctlStatusBuf;
    NTSTATUS st;
    BOOLEAN needOpen = FALSE;

    ExAcquireFastMutex(&Ctx->AdspTargetLock);
    needOpen = (Ctx->AdspDevObj == NULL);
    ExReleaseFastMutex(&Ctx->AdspTargetLock);

    if (needOpen) {
        UNICODE_STRING sym;
        PFILE_OBJECT fileObj = NULL;
        PDEVICE_OBJECT devObj = NULL;
        PVOID notifyEntry = NULL;

        /* A prior target may still have an active removal notification. */
        UkeAudioCloseAdspTarget(Ctx);
        InterlockedExchange(&Ctx->AdspTargetRemoved, 0L);
        RtlInitUnicodeString(&sym, UKE_ADSP_SYMLINK_NAME_W);
        st = IoGetDeviceObjectPointer(&sym, FILE_ALL_ACCESS, &fileObj, &devObj);
        if (!NT_SUCCESS(st)) {
            Ctx->AdspReady = FALSE;
            return st;
        }
        if (Ctx->DriverObject != NULL) {
            st = IoRegisterPlugPlayNotification(
                EventCategoryTargetDeviceChange,
                0U,
                fileObj,
                Ctx->DriverObject,
                UkeAudioAdspTargetChangeCb,
                Ctx,
                &notifyEntry
            );
            if (!NT_SUCCESS(st)) {
                ObDereferenceObject(fileObj);
                Ctx->AdspReady = FALSE;
                return st;
            }
        }
        ExAcquireFastMutex(&Ctx->AdspTargetLock);
        if (Ctx->AdspFileObj == NULL &&
            InterlockedCompareExchange(&Ctx->AdspTargetRemoved, 0L, 0L) == 0L) {
            Ctx->AdspFileObj = fileObj;
            Ctx->AdspDevObj = devObj;
            Ctx->AdspPnpNotify = notifyEntry;
            fileObj = NULL;
            notifyEntry = NULL;
        }
        ExReleaseFastMutex(&Ctx->AdspTargetLock);
        if (notifyEntry != NULL) {
            (void)IoUnregisterPlugPlayNotificationEx(notifyEntry);
        }
        if (fileObj != NULL) {
            ObDereferenceObject(fileObj);
        }
    }

    RtlZeroMemory(stBuf, sizeof(*stBuf));
    st = UkeAudioCallAdspIoctl(Ctx, IOCTL_UKE_ADSP_GET_STATUS, NULL, 0U, stBuf, sizeof(*stBuf));
    if (NT_SUCCESS(st) && stBuf->ApmSpfReady != 0U) {
        Ctx->AdspReady = TRUE;
    } else {
        Ctx->AdspReady = FALSE;
        st = STATUS_DEVICE_NOT_READY;
    }
    return st;
}

/* Send an encoded AudioReach GPR packet (24-byte GPR header + payload) via IOCTL_UKE_ADSP_GPR_XCHG */
static NTSTATUS UkeAudioSendArCmd(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_reads_bytes_(PktLen) const UINT8 *Pkt,
    _In_ UINT32 PktLen,
    _Out_ UKE_AR_ANSWER *OutAns
)
{
    UKE_ADSP_GPR_XCHG_REQ *req = &Ctx->IoctlGprReq;
    UKE_ADSP_GPR_XCHG_RSP *rsp = &Ctx->IoctlGprRsp;
    NTSTATUS st;
    UINT32 wireLen;
    UINT8 wireRsp[512];

    RtlZeroMemory(OutAns, sizeof(*OutAns));
    if (PktLen < 24U || PktLen > UKE_AR_MAX_PKT) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(req, sizeof(*req));
    RtlZeroMemory(rsp, sizeof(*rsp));
    req->DstDomain    = (UINT32)(Pkt[4] & 0xFFU);
    req->SrcPort      = RdLe32(Pkt + 8U);
    req->DstPort      = RdLe32(Pkt + 12U);
    req->Token        = RdLe32(Pkt + 16U);
    req->Opcode       = RdLe32(Pkt + 20U);
    req->TimeoutMs    = 2000U;
    req->TxPayloadLen = PktLen - 24U;
    if (req->TxPayloadLen > 0U) {
        RtlCopyMemory(req->TxPayload, Pkt + 24U, req->TxPayloadLen);
    }

    Ctx->LastArOpcode = req->Opcode;
    st = UkeAudioCallAdspIoctl(Ctx, IOCTL_UKE_ADSP_GPR_XCHG, req, sizeof(*req), rsp, sizeof(*rsp));
    if (NT_SUCCESS(st)) {
        if (rsp->RxPayloadLen > sizeof(wireRsp) - 24U ||
            rsp->DstPort != RdLe32(Pkt + 8U) || rsp->Token != RdLe32(Pkt + 16U)) {
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
        /* Rebuild 24-byte GPR header + payload for UkeArParseAnswer */
        wireLen = 24U + rsp->RxPayloadLen;
        {
            UINT32 hdr0 = 0U | (6U << 4U) | (wireLen << 8U);
            UINT32 hdr1 = 4U | (rsp->SrcDomain << 8U);
            RtlCopyMemory(wireRsp + 0U, &hdr0, 4U);
            RtlCopyMemory(wireRsp + 4U, &hdr1, 4U);
            RtlCopyMemory(wireRsp + 8U, &rsp->SrcPort, 4U);
            RtlCopyMemory(wireRsp + 12U, &rsp->DstPort, 4U);
            RtlCopyMemory(wireRsp + 16U, &rsp->Token, 4U);
            RtlCopyMemory(wireRsp + 20U, &rsp->Opcode, 4U);
            if (rsp->RxPayloadLen > 0U) {
                RtlCopyMemory(wireRsp + 24U, rsp->RxPayload, rsp->RxPayloadLen);
            }
            if (UkeArParseAnswer(wireRsp, wireLen, OutAns) <= 0 ||
                !UkeArReplyMatches(RdLe32(Pkt + 20U), OutAns)) {
                return STATUS_DEVICE_PROTOCOL_ERROR;
            }
            Ctx->LastArStatus = OutAns->Status;
        }
    }
    return st;
}

static NTSTATUS UkeAudioSendRawGpr(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_reads_bytes_(PktLen) const UINT8 *Pkt,
    _In_ UINT32 PktLen
)
{
    UKE_ADSP_GLINK_MSG *msg = &Ctx->IoctlGlinkTx;

    if (PktLen == 0U || PktLen > UKE_ADSP_MAX_IOCTL_PAYLOAD) {
        return STATUS_INVALID_PARAMETER;
    }
    msg->ChannelIndex = UKE_ADSP_CH_ADSP_APPS;
    msg->TimeoutMs    = 10U; /* One PCM chunk on the streaming path. */
    msg->Length       = PktLen;
    msg->Reserved     = 0U;
    RtlCopyMemory(msg->Data, Pkt, PktLen);
    return UkeAudioCallAdspIoctl(Ctx, IOCTL_UKE_ADSP_GLINK_SEND, msg, sizeof(*msg), NULL, 0U);
}

static NTSTATUS UkeAudioRecvRawGpr(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ UINT32 TimeoutMs,
    _Out_ UKE_AR_ANSWER *OutAns
)
{
    UKE_ADSP_GLINK_MSG *req = &Ctx->IoctlGlinkRxReq;
    UKE_ADSP_GLINK_MSG *rsp = &Ctx->IoctlGlinkRxRsp;
    NTSTATUS st;

    RtlZeroMemory(req, sizeof(*req));
    req->ChannelIndex = UKE_ADSP_CH_ADSP_APPS;
    req->TimeoutMs    = (TimeoutMs != 0U) ? TimeoutMs : 80U;
    st = UkeAudioCallAdspIoctl(Ctx, IOCTL_UKE_ADSP_GLINK_RECV, req, sizeof(*req), rsp, sizeof(*rsp));
    if (NT_SUCCESS(st) && (rsp->Length > sizeof(rsp->Data) ||
        UkeArParseAnswer(rsp->Data, rsp->Length, OutAns) < 0)) {
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return st;
}

/* =========================================================================
 * PRM Votes + LPASS LPI Pin Muxing (ONLY after PRM HW_MACRO + HW_DCODEC!)
 * ========================================================================= */

static NTSTATUS UkeAudioEnsurePrmAndLpi(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN NeedTdm, _In_ BOOLEAN NeedSwr)
{
    UINT8 pkt[UKE_AR_MAX_PKT];
    UKE_AR_ANSWER ans;
    UINT32 len;
    NTSTATUS st;

    st = UkeAudioEnsureAdspConnected(Ctx);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    if (!Ctx->PrmVoted) {
        len = UkeArPrmVote(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PRM, ++Ctx->NextGprToken, UKE_AR_HW_MACRO, 1U);
        st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
        if (!NT_SUCCESS(st) || ans.Status != 0U) {
            return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
        }
        len = UkeArPrmVote(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PRM, ++Ctx->NextGprToken, UKE_AR_HW_DCODEC, 1U);
        st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
        if (!NT_SUCCESS(st) || ans.Status != 0U) {
            return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
        }
        Ctx->PrmVoted = TRUE;
        Ctx->MicPrmClkSts = 0xFFFF0000U;
    }
    if (Ctx->MicPrmClkSts != 0U && (NeedSwr || Ctx->MicPrmClkSts == 0xFFFF0000U)) {
        UINT32 clkCount = 0U, ci;
        const UKE_AUDIO_PRM_CLOCK *clks = UkeAudioGetPrmCoreClocks(&clkCount);
        UINT32 stTx = 0xFFFFU;
        /* OS4 lpass_cdc_clk_rsc_request_clock / lpass_cdc_va_macro_tx_va_mclk_enable:
         * VA_CORE_CLK (0x307) and TX_CORE_CLK (0x30C) are mutually exclusive on the
         * shared VA/TX clock mux. Vote ONLY TX_CORE_CLK (0x30C @ 19.2 MHz). */
        for (ci = 0U; ci < clkCount; ++ci) {
            UINT32 cSt;
            RtlZeroMemory(&ans, sizeof(ans));
            len = UkeArPrmClock(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PRM, ++Ctx->NextGprToken,
                                clks[ci].ClockId, clks[ci].Hz);
            st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
            cSt = NT_SUCCESS(st) ? ans.Status : (0x8000U | (st & 0x7FFFU));
            if (cSt > 0xFFFFU) { cSt = 0xFFFFU; }
            if (clks[ci].ClockId == UKE_AR_CLK_TX_CORE_MCLK) {
                stTx = cSt;
            }
        }

        Ctx->MicPrmClkSts = (stTx & 0xFFFFU) << 16U;
    }

    /* A failed TX vote must prevent even the first SWR version read.
     * Playback needs the macro votes but does not use the TX clock. */
    if (NeedSwr && Ctx->MicPrmClkSts != 0U) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (Ctx->LpiTlmmBase == NULL) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)UKE_AUDIO_LPI_TLMM_PHYS;
        Ctx->LpiTlmmBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_AUDIO_LPI_TLMM_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    }

    if (Ctx->LpiTlmmBase == NULL) { return STATUS_INSUFFICIENT_RESOURCES; }

    /* Configure LPI GPIO 6..9 (VA TDM1: SCK, WS, SD0, SD1) -> func2, 8mA */
    if (NeedTdm && !Ctx->LpiTdmConfigured && Ctx->LpiTlmmBase != NULL) {
        UINT32 pin;
        for (pin = 6U; pin <= 9U; ++pin) {
            volatile ULONG *cfgReg = (volatile ULONG *)(Ctx->LpiTlmmBase + ((SIZE_T)pin * 0x1000U));
            UINT32 pull = (pin == 9U) ? 1U : 0U; /* GPIO 6..8 bias-disable, GPIO 9 bias-pull-down */
            UINT32 cfg = READ_REGISTER_ULONG(cfgReg);
            cfg &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6) | (1U << 9));
            cfg |= (pull << 0) | (2U << 2) | (3U << 6); /* func2, 8mA ((8/2)-1=3) */
            WRITE_REGISTER_ULONG(cfgReg, cfg);
            (void)READ_REGISTER_ULONG(cfgReg);
        }
        Ctx->LpiTdmConfigured = TRUE;
    }

    /* Configure LPI GPIO 0,1,2,14 (SWR TX) & probe SWR TX HW version (never read unclocked SWR_RX!) */
    if (NeedSwr && !Ctx->LpiSwrConfigured && Ctx->LpiTlmmBase != NULL) {
        static const UINT32 swrPins[4] = { 0U, 1U, 2U, 14U };
        UINT32 k;
        for (k = 0U; k < 4U; ++k) {
            volatile ULONG *cfgReg = (volatile ULONG *)(Ctx->LpiTlmmBase + ((SIZE_T)swrPins[k] * 0x1000U));
            UINT32 pull = (k == 0U) ? 0U : 2U; /* clk=no-pull, data=keeper/bus-hold */
            UINT32 cfg = READ_REGISTER_ULONG(cfgReg);
            cfg &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6) | (0x3U << 11));
            cfg |= (pull << 0) | (1U << 2) | (1U << 6) | (1U << 11); /* func1, 4mA, slew=1 */
            WRITE_REGISTER_ULONG(cfgReg, cfg);
            (void)READ_REGISTER_ULONG(cfgReg);
        }
        if (Ctx->SwrTxBase == NULL) {
            PHYSICAL_ADDRESS pa;
            pa.QuadPart = (LONGLONG)UKE_AUDIO_SWR_TX_PHYS;
            Ctx->SwrTxBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_AUDIO_SWR_TX_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
        }
        if (Ctx->SwrTxBase == NULL) { return STATUS_INSUFFICIENT_RESOURCES; }
        Ctx->SwrTxHwVer = READ_REGISTER_ULONG((volatile ULONG *)Ctx->SwrTxBase);
        Ctx->LpiSwrConfigured = TRUE;
    }

    return STATUS_SUCCESS;
}

/* =========================================================================
 * EL2-Safe QSMMUv500 Stage-1 LPAE Setup for Audio DMA (SID 0x1001 & 0x1061)
 * ========================================================================= */

static VOID UkeAudioSmmuPollTlbSync(_In_ volatile UINT8 *CbVa)
{
    UINT32 i;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(CbVa + UKE_SMMU_CB_TLBSYNC), 0U);
    for (i = 0U; i < UKE_SMMU_TLBSYNC_MAX_POLLS; ++i) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(CbVa + UKE_SMMU_CB_TLBSTATUS)) & UKE_SMMU_TLBSTATUS_SACTIVE) == 0U) {
            break;
        }
    }
    KeMemoryBarrier();
}

static NTSTATUS UkeAudioInitSmmuAndDma(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    PHYSICAL_ADDRESS lo, hi, bd, pa;
    UKE_WPSS_SMMU_RO_REPORT ro;
    UKE_SMMU_PT_POOL ptPool;
    UINT32 smr0 = UKE_SMMU_INVALID_IDX, smr1 = UKE_SMMU_INVALID_IDX, cbIdx;
    UINT32 i, exidEn, s2crVal, tcr2Val, rc;

    Ctx->SmmuSmrIdx0 = UKE_SMMU_INVALID_IDX;
    Ctx->SmmuSmrIdx1 = UKE_SMMU_INVALID_IDX;
    Ctx->SmmuCbIdx   = UKE_SMMU_INVALID_IDX;
    Ctx->SmmuAudioOk = 0U;

    lo.QuadPart = 0LL;
    hi.QuadPart = 0xFFFFFFFFLL;
    bd.QuadPart = 0LL;

    Ctx->SmmuPtVa = (UINT8 *)MmAllocateContiguousMemorySpecifyCache(UKE_AUDIO_SMMU_PT_BYTES, lo, hi, bd, MmCached);
    Ctx->PlayDmaVa = (UINT8 *)MmAllocateContiguousMemorySpecifyCache(UKE_AUDIO_DMA_MAP_BYTES, lo, hi, bd, MmCached);
    Ctx->CapDmaVa  = (UINT8 *)MmAllocateContiguousMemorySpecifyCache(UKE_AUDIO_DMA_MAP_BYTES, lo, hi, bd, MmCached);
    if (Ctx->SmmuPtVa == NULL || Ctx->PlayDmaVa == NULL || Ctx->CapDmaVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Ctx->SmmuPtVa, UKE_AUDIO_SMMU_PT_BYTES);
    RtlZeroMemory(Ctx->PlayDmaVa, UKE_AUDIO_DMA_MAP_BYTES);
    RtlZeroMemory(Ctx->CapDmaVa, UKE_AUDIO_DMA_MAP_BYTES);
    UkeArmDcCivacRange(Ctx->PlayDmaVa, UKE_AUDIO_DMA_MAP_BYTES);
    UkeArmDcCivacRange(Ctx->CapDmaVa, UKE_AUDIO_DMA_MAP_BYTES);

    Ctx->SmmuPtPa  = MmGetPhysicalAddress(Ctx->SmmuPtVa);
    Ctx->PlayDmaPa = MmGetPhysicalAddress(Ctx->PlayDmaVa);
    Ctx->CapDmaPa  = MmGetPhysicalAddress(Ctx->CapDmaVa);

    pa.QuadPart = (LONGLONG)UKE_AUDIO_APPS_SMMU_PHYS;
    Ctx->SmmuGrBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_WPSS_SMMU_RO_MAP_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->SmmuGrBase == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    {
        UKE_ARB_SMMU_REQ arbReq;
        UKE_ARB_SMMU_GRANT arbGrant;
        NTSTATUS arbSt;

        RtlZeroMemory(&ro, sizeof(ro));
        UkeSmmuReadRo((const volatile UINT8 *)Ctx->SmmuGrBase, UKE_WPSS_SMMU_RO_MAP_SPAN, &ro);
        Ctx->SmmuAudioSmr0 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuGrBase + UKE_SMMU_GR0_SMR_BASE));

        if (ro.SmmuValid == 0U || ro.PageSizeBytes != UKE_SMMU_PAGE_SIZE) {
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }

        /* Acquire exclusive Stage-1 LPAE CB + primary/extra audio SIDs via uke-soc-arb.sys */
        RtlZeroMemory(&arbReq, sizeof(arbReq));
        arbReq.Sid = (UINT16)(UKE_AUDIO_SMMU_SMR_VAL0 & 0x7FFFU);
        arbReq.SidMask = (UINT16)((UKE_AUDIO_SMMU_SMR_VAL0 >> 16U) & 0x7FFFU);
        arbReq.TransMode = UKE_SMMU_MODE_STAGE1_LPAE;
        arbReq.IovaBase = UKE_AUDIO_IOVA_PLAY;
        arbReq.IovaSize = UKE_AUDIO_DMA_MAP_BYTES * 2ULL;
        arbReq.CbarAttr = UKE_SMMU_CBAR_TYPE_S1;
        arbReq.MairAttr = UKE_SMMU_MAIR0_DEFAULT;
        arbReq.TlbDomain = 3U;
        arbReq.AllowShare = 0U;
        arbReq.PreferCbHint = 0xFFU;
        arbReq.AllowReuseExisting = 0U;

        arbSt = UkeArbSmmuAcquire(&Ctx->Arb, &arbReq, &arbGrant);
        if (!NT_SUCCESS(arbSt)) {
            return arbSt;
        }

        arbSt = UkeArbSmmuBindExtraSid(
            &Ctx->Arb,
            arbGrant.Handle,
            (UINT16)(UKE_AUDIO_SMMU_SMR_VAL1 & 0x7FFFU),
            (UINT16)((UKE_AUDIO_SMMU_SMR_VAL1 >> 16U) & 0x7FFFU),
            &smr1
        );
        if (!NT_SUCCESS(arbSt)) {
            (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
            return arbSt;
        }

        smr0  = arbGrant.SmrIdx;
        cbIdx = arbGrant.CbIdx;
        Ctx->SmmuHandle = arbGrant.Handle;

        if (Ctx->SmmuCbBase != NULL) {
            MmUnmapIoSpace((PVOID)Ctx->SmmuCbBase, UKE_SMMU_PAGE_SIZE);
            Ctx->SmmuCbBase = NULL;
        }
        pa.QuadPart = (LONGLONG)arbGrant.CbPhysBase;
        Ctx->SmmuCbBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_SMMU_PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (Ctx->SmmuCbBase == NULL) {
            (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
            Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        /* Build 3-level 4 KiB AArch64 LPAE page tables mapping Play + Cap DMA rings */
        rc = UkeSmmuPtInit(&ptPool, Ctx->SmmuPtVa, (UINT64)Ctx->SmmuPtPa.QuadPart, UKE_AUDIO_SMMU_PT_BYTES);
        if (rc == UKE_SMMU_OK) {
            rc = UkeSmmuPtMapRange(&ptPool, UKE_AUDIO_IOVA_PLAY, (UINT64)Ctx->PlayDmaPa.QuadPart,
                                   UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
        }
        if (rc == UKE_SMMU_OK) {
            rc = UkeSmmuPtMapRange(&ptPool, UKE_AUDIO_SMMU_SID_PREFIX | UKE_AUDIO_IOVA_PLAY, (UINT64)Ctx->PlayDmaPa.QuadPart,
                                   UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
        }
        if (rc == UKE_SMMU_OK) {
            (void)UkeSmmuPtMapRange(&ptPool, (UINT64)Ctx->PlayDmaPa.QuadPart, (UINT64)Ctx->PlayDmaPa.QuadPart,
                                    UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
            rc = UkeSmmuPtMapRange(&ptPool, UKE_AUDIO_IOVA_CAP, (UINT64)Ctx->CapDmaPa.QuadPart,
                                   UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
        }
        if (rc == UKE_SMMU_OK) {
            rc = UkeSmmuPtMapRange(&ptPool, UKE_AUDIO_SMMU_SID_PREFIX | UKE_AUDIO_IOVA_CAP, (UINT64)Ctx->CapDmaPa.QuadPart,
                                   UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
        }
        if (rc != UKE_SMMU_OK) {
            MmUnmapIoSpace((PVOID)Ctx->SmmuCbBase, UKE_SMMU_PAGE_SIZE);
            Ctx->SmmuCbBase = NULL;
            (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
            Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        (void)UkeSmmuPtMapRange(&ptPool, (UINT64)Ctx->CapDmaPa.QuadPart, (UINT64)Ctx->CapDmaPa.QuadPart,
                                UKE_AUDIO_DMA_MAP_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);

        UkeArmDcCivacRange(Ctx->SmmuPtVa, UKE_AUDIO_SMMU_PT_BYTES);
        KeMemoryBarrier();
        tcr2Val = (ro.Oas & 0x7U) | UKE_SMMU_TCR2_SEP_UPSTREAM;
        (void)i;
        (void)exidEn;
        (void)s2crVal;
    }

    /* Program Context Bank CB[cbIdx] */
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_SCTLR), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_FSR), UKE_SMMU_CB_FSR_FAULT_MASK);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR0_LO), (UINT32)(ptPool.L1Pa & 0xFFFFFFFFULL));
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR0_HI), (UINT32)(ptPool.L1Pa >> 32U));
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR1_LO), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR1_HI), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TCR2), tcr2Val);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TCR), UKE_SMMU_TCR_36BIT_4K);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_MAIR0), UKE_SMMU_MAIR0_DEFAULT);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_MAIR1), 0U);
    KeMemoryBarrier();

    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
    UkeAudioSmmuPollTlbSync(Ctx->SmmuCbBase);

    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_SCTLR), UKE_SMMU_SCTLR_ENABLE);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
    UkeAudioSmmuPollTlbSync(Ctx->SmmuCbBase);

    Ctx->SmmuSmrIdx0 = smr0;
    Ctx->SmmuSmrIdx1 = smr1;
    Ctx->SmmuCbIdx   = cbIdx;
    Ctx->PlayDspAddr = UKE_AUDIO_SMMU_SID_PREFIX | UKE_AUDIO_IOVA_PLAY;
    Ctx->CapDspAddr  = UKE_AUDIO_SMMU_SID_PREFIX | UKE_AUDIO_IOVA_CAP;
    Ctx->SmmuAudioOk = 1U;
    return STATUS_SUCCESS;
}

static VOID UkeAudioTeardownSmmu(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    /*
     * CRITICAL SAFETY GUARD: Never set S2CR=FAULT or free page tables/DMA buffers if an
     * active ADSP graph failed to close cleanly; faulting an active ADSP SPF DMA stream
     * wedges ADSP audio until full reboot.
     */
    if (Ctx->GraphCloseFailed) {
        if (Ctx->SmmuHandle != UKE_ARB_INVALID_SMMU) {
            (VOID)UkeArbSmmuRelease(
                &Ctx->Arb,
                Ctx->SmmuHandle,
                FALSE,
                (UINT64)UKE_AUDIO_SMMU_PT_BYTES + (2ULL * (UINT64)UKE_AUDIO_DMA_MAP_BYTES)
            );
            Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
        }
        if (Ctx->SmmuCbBase != NULL) {
            MmUnmapIoSpace((PVOID)Ctx->SmmuCbBase, UKE_SMMU_PAGE_SIZE);
            Ctx->SmmuCbBase = NULL;
        }
        if (Ctx->SmmuGrBase != NULL) {
            MmUnmapIoSpace((PVOID)Ctx->SmmuGrBase, UKE_WPSS_SMMU_RO_MAP_SPAN);
            Ctx->SmmuGrBase = NULL;
        }
        return;
    }

    if (Ctx->SmmuAudioOk != 0U) {
        if (Ctx->SmmuCbBase != NULL) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_SCTLR), 0U);
            KeMemoryBarrier();
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
            UkeAudioSmmuPollTlbSync(Ctx->SmmuCbBase);
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR0_LO), 0U);
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_TTBR0_HI), 0U);
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SmmuCbBase + UKE_SMMU_CB_FSR), UKE_SMMU_CB_FSR_FAULT_MASK);
        }
        if (Ctx->SmmuHandle != UKE_ARB_INVALID_SMMU) {
            (VOID)UkeArbSmmuRelease(&Ctx->Arb, Ctx->SmmuHandle, TRUE, 0ULL);
            Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
        }
        Ctx->SmmuAudioOk = 0U;
    }
    if (Ctx->SmmuCbBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->SmmuCbBase, UKE_SMMU_PAGE_SIZE);
        Ctx->SmmuCbBase = NULL;
    }
    if (Ctx->SmmuGrBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->SmmuGrBase, UKE_WPSS_SMMU_RO_MAP_SPAN);
        Ctx->SmmuGrBase = NULL;
    }
    if (Ctx->SmmuPtVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(Ctx->SmmuPtVa, UKE_AUDIO_SMMU_PT_BYTES, MmCached);
        Ctx->SmmuPtVa = NULL;
    }
}

/* =========================================================================
 * AudioReach Speaker Playback Graph Lifecycle
 * ========================================================================= */

static VOID UkeAudioFlushMicSnapshot(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Phase);

static NTSTATUS UkeAudioStartGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx, BOOLEAN Capture,
                                    _Inout_ UKE_AUDIO_GRAPH_STAGE *Stage)
{
    UINT32 port = Capture ? UKE_AUDIO_GPR_PORT_CAP : UKE_AUDIO_GPR_PORT_PLAY;
    UINT32 device = Capture ? UKE_AR_SG_MIC_DEVICE : UKE_AR_SG_SPK_DEVICE;
    UINT32 stream = Capture ? UKE_AR_SG_MIC_STREAM : UKE_AR_SG_SPK_STREAM;
    UINT8 pkt[UKE_AR_MAX_PKT];
    UINT32 i;
    for (i = 0U; i < UKE_AUDIO_GRAPH_STEPS; ++i) {
        UKE_AR_ANSWER ans;
        UINT32 op = i < 2U ? UKE_AR_OP_GRAPH_PREPARE : UKE_AR_OP_GRAPH_START;
        UINT32 len = UkeArGraphCmd(pkt, sizeof(pkt), port, ++Ctx->NextGprToken,
                                   op, (i & 1U) ? stream : device);
        NTSTATUS st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
        if (Capture) {
            Ctx->CapGraphStatus[i] = NT_SUCCESS(st) ? ans.Status : (UINT32)st;
        }
        if (!NT_SUCCESS(st) || ans.Status != 0U) {
            return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
        }
        if (i >= 2U) {
            *Stage = (i == 2U) ? UkeGraphDeviceStarted : UkeGraphStreamStarted;
        }
    }
    return STATUS_SUCCESS;
}

static VOID UkeAudioReleaseGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx, BOOLEAN Capture,
                                 UKE_AUDIO_GRAPH_STAGE Stage)
{
    UINT32 port = Capture ? UKE_AUDIO_GPR_PORT_CAP : UKE_AUDIO_GPR_PORT_PLAY;
    UINT32 *handle = Capture ? &Ctx->CapMemHandle : &Ctx->PlayMemHandle;
    UKE_AUDIO_GRAPH_CMD plan[UKE_AUDIO_GRAPH_STEPS];
    UINT32 n = UkeAudioGraphCleanupPlan(Stage,
        Capture ? UKE_AR_SG_MIC_DEVICE : UKE_AR_SG_SPK_DEVICE,
        Capture ? UKE_AR_SG_MIC_STREAM : UKE_AR_SG_SPK_STREAM, plan);
    UINT8 pkt[UKE_AR_MAX_PKT];
    UKE_AR_ANSWER ans;
    UINT32 i, len;
    NTSTATUS st;
    BOOLEAN failed = FALSE;

    for (i = 0U; i < n; ++i) {
        if (Capture && i == 2U && Stage == UkeGraphStreamStarted) {
            /* Snapshot after both STOPs, before CLOSE and unmap. */
            if (InterlockedExchange(&Ctx->MicSnapP2Done, 1) == 0) {
                KeSetEvent(&Ctx->MicSnapWakeEvent, IO_NO_INCREMENT, FALSE);
            }
            UkeAudioFlushMicSnapshot(Ctx, UKE_AUDIO_SNAP_PHASE_P3);
        }
        len = UkeArGraphCmd(pkt, sizeof(pkt), port, ++Ctx->NextGprToken,
                            plan[i].Opcode, plan[i].Subgraph);
        st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
        if (!NT_SUCCESS(st) || ans.Status != 0U) {
            failed = TRUE;
        }
    }
    if (*handle != 0U) {
        len = UkeArMemUnmap(pkt, sizeof(pkt), port, ++Ctx->NextGprToken, *handle);
        st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
        if (!NT_SUCCESS(st) || ans.Status != 0U) {
            failed = TRUE;
        } else {
            *handle = 0U;
        }
    }
    if (failed) {
        /* An unconfirmed release cannot authorize reuse of the same DMA ring. */
        Ctx->GraphCloseFailed = TRUE;
        if (Capture) { Ctx->CapReleaseFailed = TRUE; }
        else { Ctx->PlayReleaseFailed = TRUE; }
    }
}

static NTSTATUS UkeAudioOpenPlaybackGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT8 pkt[UKE_AR_MAX_PKT];
    UKE_AR_ANSWER ans = { 0 };
    UINT32 len;
    NTSTATUS st;
    UKE_AUDIO_GRAPH_STAGE stage = UkeGraphClosed;

    if (Ctx->PlayReleaseFailed) { return STATUS_DEVICE_NOT_READY; }
    if (Ctx->PlayGraphOpen) {
        return STATUS_SUCCESS;
    }

    st = UkeAudioEnsurePrmAndLpi(Ctx, TRUE, FALSE);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    if (Ctx->PlayDmaVa == NULL || Ctx->SmmuAudioOk == 0U || Ctx->PlayDspAddr == 0ULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    Ctx->AmpLastReadyMask = 0U;
    st = UkeAudioPrepareSpeakers(Ctx);
    Ctx->AmpLastStartStatus = (UINT32)st;
    if (!NT_SUCCESS(st)) { return st; }

    /* 1. Open & configure speaker TDM sink device subgraph (0x4012) */
    len = UkeArOpenSpeakerDevice(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    stage = UkeGraphDeviceOpen;
    len = UkeArConfigSpeakerDevice(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                                   UKE_AUDIO_SAMPLE_RATE, UKE_AUDIO_BITS_PER_SAMPLE, UKE_AUDIO_SPK_TDM_CHANNELS);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    /* 2. Open & configure playback stream subgraph (0x4011) */
    len = UkeArOpenPlaybackStream(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    stage = UkeGraphStreamOpen;
    len = UkeArConfigPlaybackStream(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                                    UKE_AUDIO_SAMPLE_RATE, UKE_AUDIO_BITS_PER_SAMPLE, UKE_AUDIO_SPK_TDM_CHANNELS);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    len = UkeArConfigPlaybackShmem(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                                   UKE_AUDIO_SAMPLE_RATE, UKE_AUDIO_BITS_PER_SAMPLE, UKE_AUDIO_SPK_TDM_CHANNELS);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    /* 3. Map SMMU-backed contiguous DMA ring into ADSP (SID=0x1 << 32 | IOVA) */
    len = UkeArMemMap(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                      Ctx->PlayDspAddr, UKE_AUDIO_DMA_RING_BYTES);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Handle == 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }
    Ctx->PlayMemHandle = ans.Handle;

    st = UkeAudioStartGraph(Ctx, FALSE, &stage);
    if (!NT_SUCCESS(st)) { goto rollback; }

    Ctx->PlayInFlight  = 0U;
    Ctx->PlayPending.Mask = 0U;
    Ctx->PlayHadClientData = FALSE;
    RtlZeroMemory(Ctx->PlayLastQuad, sizeof(Ctx->PlayLastQuad));
    UkeAudioDspReset(&Ctx->PlayDspState);

    /* 6. Power up all detected FS19xx smart amps (muted until BCLK locks PLL) */
    {
        UINT32 i;
        Ctx->AmpStartedMask = 0U;
        for (i = 0U; i < UKE_FS19XX_AMP_COUNT; ++i) {
            if ((Ctx->AmpFoundMask & (1U << i)) == 0U) { continue; }
            st = Fs19xxStartOne(Ctx, i);
            if (NT_SUCCESS(st)) {
                Ctx->AmpStartedMask |= 1U << i;
            } else {
                Ctx->AmpLastStartStatus = (UINT32)st;
                UkeAudioSetTlmmOutput(Ctx, g_AmpResetGpios[i], FALSE);
            }
        }
        if (Ctx->AmpStartedMask == 0U) {
            st = STATUS_IO_DEVICE_ERROR;
            goto speakerFailed;
        }
        Ctx->AmpsPowered = TRUE;
        /*
         * Kick UKE_AUDIO_PLAY_INFLIGHT_TARGET (4) silent cushion chunks (slots 0..3 = 40.0 ms)
         * WITHOUT advancing Render.ReadPosBytes: locks FS19xx PLLs AND gives audiodg.exe a full
         * 10-30 ms head start before the very first WaveRT ring read!
         */
        for (i = 0U; i < UKE_AUDIO_PLAY_INFLIGHT_TARGET; ++i) {
            UINT8 *slotVa = Ctx->PlayDmaVa + ((SIZE_T)i * UKE_AUDIO_DMA_CHUNK_BYTES);
            RtlZeroMemory(slotVa, UKE_AUDIO_DMA_CHUNK_BYTES);
            UkeArmDcCivacRange(slotVa, UKE_AUDIO_DMA_CHUNK_BYTES);
            len = UkeArWriteBuf(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                                Ctx->PlayDspAddr + ((UINT64)i * UKE_AUDIO_DMA_CHUNK_BYTES),
                                Ctx->PlayMemHandle, UKE_AUDIO_DMA_CHUNK_BYTES);
            if (NT_SUCCESS(UkeAudioSendRawGpr(Ctx, pkt, len))) {
                UkeAudioSubmitSlot(&Ctx->PlayPending, i, Ctx->NextGprToken);
                Ctx->PlayBuffersSent++;
                Ctx->PlayInFlight++;
            } else {
                ++Ctx->PlaySubmitFailures;
            }
        }
        if (Ctx->PlayInFlight == 0U) {
            st = STATUS_IO_DEVICE_ERROR;
            goto speakerFailed;
        }
        Fs19xxPollAndUnmuteAll(Ctx);
        if (Ctx->AmpPllLockedMask == 0U) {
            st = STATUS_IO_TIMEOUT;
            goto speakerFailed;
        }
        Ctx->AmpLastReadyMask = Ctx->AmpPllLockedMask;
    }

    Ctx->PlayGraphOpen = TRUE;
    Ctx->PlayGraphStarts++;
    UkeAudioHwFlushTelemetry(Ctx);
    return STATUS_SUCCESS;

speakerFailed:
    if (Ctx->AmpLastStartStatus == 0U) { Ctx->AmpLastStartStatus = (UINT32)st; }
    Fs19xxStopAll(Ctx);
    /* Re-probe after a complete failure, never reset a live speaker. */
    Ctx->AmpFoundMask = 0U;
rollback:
    UkeAudioReleaseGraph(Ctx, FALSE, stage);
    if (!Ctx->PlayReleaseFailed) {
        Ctx->PlayPending.Mask = 0U;
        Ctx->PlayInFlight = 0U;
    }
    return st;
}

static VOID UkeAudioClosePlaybackGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    Fs19xxStopAll(Ctx);
    if (!Ctx->PlayGraphOpen) {
        return;
    }
    UkeAudioReleaseGraph(Ctx, FALSE, UkeGraphStreamStarted);
    Ctx->PlayPending.Mask = 0U;
    Ctx->PlayGraphOpen = FALSE;
    Ctx->PlayInFlight  = 0U;
    Ctx->PlayGraphStops++;
    UkeAudioHwFlushTelemetry(Ctx);
}

/* =========================================================================
 * Pad 7 factory main-mic: AMIC3 -> ADC3 -> WCD939x slave DP1 mask 1 ->
 * SWRM_TX3_CH1 (0x36) -> master physical port 4 mask 1 -> SWR_MIC8 ->
 * TX DEC5 -> TX_CODEC_DMA_TX_3.
 *
 * .50 selects the port tuple once at init (registry MicMapSel): 0 preserves
 * the .42/.49 DMIC0 tuple 2/3/1 as the A/B control arm; 1 applies the vendor
 * ADC3 tuple 1/4/1.  The selector and its effective map live in Ctx->MicMap
 * (pure helper UkeAudioSelectMicMap), never in per-write constants.
 * ========================================================================= */

/* Frame-shape constants live in uke_audio_proto.h (shared with selector resolver & host tests). */
#define WCD939X_TX_CH4               0x3011U
#define WCD939X_TX_CH4_HPF3_INIT      0x40U
#define SWR_TX_EE1_INT_STATUS        0x5000U
#define SWR_TX_CMD_IGNORED           0x00080000U
#define SWR_TX_FIFO_REPLY_ID_MASK    0x00000F00U
#define SWR_TX_FIFO_REPLY_ID_SHIFT   8U

static UINT32 SwrTxRd(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SwrTxBase + Off));
}

static VOID SwrTxWr(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Off, _In_ UINT32 Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->SwrTxBase + Off), Val);
}

static VOID SwrTxNoteIgnoredCommand(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Command, _In_ BOOLEAN IsRead)
{
    if (Ctx->SwrTxFirstIgnoredCommand == 0U &&
        (SwrTxRd(Ctx, SWR_TX_EE1_INT_STATUS) & SWR_TX_CMD_IGNORED) != 0U) {
        /* Bit 31 marks a captured command, bit 30 marks a read, and bits 23:0 hold the command header. */
        Ctx->SwrTxFirstIgnoredCommand = 0x80000000U | (IsRead ? 0x40000000U : 0U) |
                                        (Command & 0x00FFFFFFU);
    }
}

static BOOLEAN SwrTxWaitWrAvail(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 i;
    for (i = 0U; i < 40U; ++i) {
        UINT32 st = SwrTxRd(Ctx, 0x5050U);
        if (((st >> 8U) & 0x1FU) < 8U) {
            return TRUE;
        }
        KeStallExecutionProcessor(250U);
    }
    return FALSE;
}

static BOOLEAN SwrTxRegWrite(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 DevNum, _In_ UINT16 Reg, _In_ UINT8 Val)
{
    UINT8 cid = 0x0FU;
    UINT32 packed;
    if (!SwrTxWaitWrAvail(Ctx)) {
        return FALSE;
    }
    /* The special command ID belongs to frame-bank switching, not the clock-divider broadcast. */
    if (DevNum != 0x0FU || (Reg != 0x0070U && Reg != 0x0060U)) {
        Ctx->SwrTxWriteId = (Ctx->SwrTxWriteId >= 14U) ? 1U : (UINT8)(Ctx->SwrTxWriteId + 1U);
        cid = Ctx->SwrTxWriteId;
    }
    packed = (UINT32)Reg | ((UINT32)cid << 16U) | ((UINT32)DevNum << 20U) | ((UINT32)Val << 24U);
    SwrTxWr(Ctx, 0x5020U, packed);
    KeStallExecutionProcessor(200U);
    SwrTxNoteIgnoredCommand(Ctx, packed, FALSE);
    return TRUE;
}

static BOOLEAN SwrTxRegRead(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 DevNum, _In_ UINT16 Reg, _Out_ UINT8 *OutVal)
{
    UINT32 packed;
    UINT32 i;

    *OutVal = 0U;
    if (!SwrTxWaitWrAvail(Ctx)) {
        Ctx->SwrTxReadFailureCount++;
        return FALSE;
    }
    Ctx->SwrTxReadId = (Ctx->SwrTxReadId >= 14U) ? 1U : (UINT8)(Ctx->SwrTxReadId + 1U);
    packed = (UINT32)Reg | ((UINT32)Ctx->SwrTxReadId << 16U) | ((UINT32)DevNum << 20U) | (1U << 24U);
    SwrTxWr(Ctx, 0x5024U, packed);
    KeStallExecutionProcessor(300U);
    for (i = 0U; i < 40U; ++i) {
        UINT32 st = SwrTxRd(Ctx, 0x5050U);
        if (((st >> 16U) & 0x1FU) > 0U) {
            UINT32 rd = SwrTxRd(Ctx, 0x5040U);
            SwrTxNoteIgnoredCommand(Ctx, packed, TRUE);
            if (((rd & SWR_TX_FIFO_REPLY_ID_MASK) >> SWR_TX_FIFO_REPLY_ID_SHIFT) == Ctx->SwrTxReadId) {
                *OutVal = (UINT8)rd;
                return TRUE;
            }
            Ctx->SwrTxReadIdMismatchCount++;
            continue;
        }
        KeStallExecutionProcessor(250U);
    }
    SwrTxNoteIgnoredCommand(Ctx, packed, TRUE);
    Ctx->SwrTxReadFailureCount++;
    return FALSE;
}

static VOID SwrTxRegUpdate(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 DevNum,
                           _In_ UINT16 Reg, _In_ UINT8 Mask, _In_ UINT8 Value)
{
    UINT8 oldValue;
    if (SwrTxRegRead(Ctx, DevNum, Reg, &oldValue)) {
        (void)SwrTxRegWrite(Ctx, DevNum, Reg, (UINT8)UkeAudioRmwValue(oldValue, Mask, Value));
    }
}

static int UkeMicBiasRead(void *context, UINT16 reg, UINT8 *value)
{
    PUKE_AUDIO_HW_CTX ctx = (PUKE_AUDIO_HW_CTX)context;
    return SwrTxRegRead(ctx, (UINT8)ctx->WcdTxDevNum, reg, value);
}

static int UkeMicBiasWrite(void *context, UINT16 reg, UINT8 value)
{
    PUKE_AUDIO_HW_CTX ctx = (PUKE_AUDIO_HW_CTX)context;
    return SwrTxRegWrite(ctx, (UINT8)ctx->WcdTxDevNum, reg, value);
}

/* =========================================================================
 * .53 read-only codec/SoundWire snapshot (registry MicSnapEn)
 *
 * The snapshot only reads.  P0/P1/P3 run at PASSIVE_LEVEL on the init/worker
 * threads; P2 runs on a dedicated PASSIVE_LEVEL thread.  All four are
 * serialized by the dedicated MicSnapMutex, never by HwMutex.
 * ========================================================================= */

#define UKE_AUDIO_SNAP_P2_DELAY_MS      1500U   /* 1-2 s after the first READ_DONE */

static UINT32 UkeAudioSnapReadReg(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ const UKE_AUDIO_SNAP_REG *Reg)
{
    switch (Reg->Source) {
    case UKE_AUDIO_SNAP_SRC_CODEC:
        if (Ctx->SwrTxBase != NULL && Ctx->WcdTxDevNum != 0U) {
            UINT8 v = 0U;
            if (SwrTxRegRead(Ctx, (UINT8)Ctx->WcdTxDevNum, Reg->Reg, &v)) {
                return UkeAudioSnapValue(1U, (UINT32)v);
            }
            /* SwrTxRegRead already counted this failure. */
            return UKE_AUDIO_SNAP_READ_FAILED;
        }
        break;
    case UKE_AUDIO_SNAP_SRC_MASTER:
        if (Ctx->SwrTxBase != NULL) {
            return UkeAudioSnapValue(1U, SwrTxRd(Ctx, Reg->Reg));
        }
        break;
    case UKE_AUDIO_SNAP_SRC_TXMACRO:
        if (Ctx->TxMacroBase != NULL) {
            return UkeAudioSnapValue(1U,
                READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + Reg->Reg)));
        }
        break;
    case UKE_AUDIO_SNAP_SRC_VAMACRO:
        if (Ctx->VaMacroBase != NULL) {
            return UkeAudioSnapValue(1U,
                READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + Reg->Reg)));
        }
        break;
    case UKE_AUDIO_SNAP_SRC_VAMUX:
        /* 0x06E28000 (va_mclk_mode_muxsel) is XPU/TZ-gated from APPS on SM7675; NEVER read it! */
        return UKE_AUDIO_SNAP_READ_FAILED;
    default:
        break;
    }
    Ctx->SwrTxReadFailureCount++;
    return UKE_AUDIO_SNAP_READ_FAILED;
}

static VOID UkeAudioFlushMicSnapshot(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT32 Phase)
{
    const UKE_AUDIO_SNAP_REG *regs;
    UKE_AUDIO_SNAP_PACK pack;
    UINT32 values[UKE_AUDIO_SNAP_MAX_REGS];
    UINT32 count = 0U, i;

    if (Ctx->MicSnapEn == 0U) {
        return;
    }
    regs = UkeAudioSnapPhaseRegs(Phase, &count);
    if (regs == NULL || count == 0U || count > UKE_AUDIO_SNAP_MAX_REGS) {
        return;
    }
    (void)KeWaitForSingleObject(&Ctx->MicSnapMutex, Executive, KernelMode, FALSE, NULL);
    if (Phase == UKE_AUDIO_SNAP_PHASE_P2 &&
        InterlockedCompareExchange(&Ctx->Capture.Running, 0, 0) == 0) {
        /* P3 may have run while this P2 was waiting for the mutex; never
         * overwrite a stopped-capture snapshot with P2 data. */
        (void)KeReleaseMutex(&Ctx->MicSnapMutex, FALSE);
        return;
    }
    if (Ctx->MicSnapEn != 0U) {
        for (i = 0U; i < count; ++i) {
            values[i] = UkeAudioSnapReadReg(Ctx, &regs[i]);
        }
        Ctx->SnapSeq++;
        Ctx->SnapMs = (UINT32)UkeAudioNowMs();
        Ctx->SnapCapBuffers = Ctx->CapBuffersRecvd;
        Ctx->SnapCapRunning = (UINT32)InterlockedCompareExchange(&Ctx->Capture.Running, 0, 0);
        (void)UkeAudioPackSnap(&pack, Phase, Ctx->SnapSeq, Ctx->SnapMs,
                               Ctx->SnapCapBuffers, Ctx->SnapCapRunning, values, count);
        for (i = 0U; i < pack.Count; ++i) {
            UkeAudioWriteParamDword(Ctx, regs[i].Name, pack.Values[i]);
        }
        if (Phase == UKE_AUDIO_SNAP_PHASE_P2) {
            UkeAudioWriteParamDword(Ctx, L"SnapP2CapBuffers", Ctx->SnapCapBuffers);
            UkeAudioWriteParamDword(Ctx, L"SnapP2CapRunning", Ctx->SnapCapRunning);
            UkeAudioWriteParamDword(Ctx, L"SnapP2Ms", Ctx->SnapMs);
            UkeAudioWriteParamDword(Ctx, L"SnapP2Seq", Ctx->SnapSeq);
        }
        UkeAudioWriteParamDword(Ctx, L"SnapSeq", Ctx->SnapSeq);
        UkeAudioWriteParamDword(Ctx, L"SnapMs", Ctx->SnapMs);
        UkeAudioWriteParamDword(Ctx, L"SnapCapBuffers", Ctx->SnapCapBuffers);
        UkeAudioWriteParamDword(Ctx, L"SnapCapRunning", Ctx->SnapCapRunning);
    }
    (void)KeReleaseMutex(&Ctx->MicSnapMutex, FALSE);
}

static VOID UkeAudioMicSnapThread(_In_ PVOID StartContext)
{
    PUKE_AUDIO_HW_CTX ctx = (PUKE_AUDIO_HW_CTX)StartContext;

    while (InterlockedCompareExchange(&ctx->MicSnapStopping, 0, 0) == 0) {
        LARGE_INTEGER wait;
        ULONGLONG now;

        if (ctx->MicSnapEn == 0U ||
            InterlockedCompareExchange(&ctx->MicSnapArmed, 0, 0) == 0 ||
            InterlockedCompareExchange(&ctx->MicSnapP2Done, 0, 0) != 0) {
            (void)KeWaitForSingleObject(&ctx->MicSnapWakeEvent, Executive, KernelMode, FALSE, NULL);
            continue;
        }
        now = UkeAudioNowMs();
        wait.QuadPart = UkeAudioRemainingTicks(now, ctx->MicSnapFirstDoneMs, UKE_AUDIO_SNAP_P2_DELAY_MS);
        if (wait.QuadPart != 0) {
            wait.QuadPart *= 10000LL;
            (void)KeWaitForSingleObject(&ctx->MicSnapWakeEvent, Executive, KernelMode, FALSE, &wait);
            continue;
        }
        if (InterlockedCompareExchange(&ctx->Capture.Running, 0, 0) == 0 || !ctx->CapGraphOpen) {
            InterlockedExchange(&ctx->MicSnapP2Done, 1);
            continue;
        }
        if (InterlockedCompareExchange(&ctx->MicSnapP2Done, 1, 0) == 0) {
            UkeAudioFlushMicSnapshot(ctx, UKE_AUDIO_SNAP_PHASE_P2);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID UkeAudioEnsureMicSnapThread(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    HANDLE hSnapThread = NULL;
    NTSTATUS st;

    if (Ctx->MicSnapEn == 0U || Ctx->MicSnapThread != NULL ||
        InterlockedCompareExchange(&Ctx->MicSnapStopping, 0, 0) != 0) {
        return;
    }
    st = PsCreateSystemThread(&hSnapThread, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                              UkeAudioMicSnapThread, Ctx);
    if (NT_SUCCESS(st)) {
        st = ObReferenceObjectByHandle(hSnapThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                       (PVOID *)&Ctx->MicSnapThread, NULL);
        if (!NT_SUCCESS(st)) {
            Ctx->LastError = (UINT32)st;
            InterlockedExchange(&Ctx->MicSnapStopping, 1);
            KeSetEvent(&Ctx->MicSnapWakeEvent, IO_NO_INCREMENT, FALSE);
            (void)ZwWaitForSingleObject(hSnapThread, FALSE, NULL);
        }
        ZwClose(hSnapThread);
    } else {
        Ctx->LastError = (UINT32)st;
    }
}

static VOID UkeAudioReadRawMicSelectors(_In_ PUKE_AUDIO_HW_CTX Ctx, _Out_ UKE_AUDIO_MIC_SELECTORS_RAW *Raw)
{
    Raw->MicMapSel     = UkeAudioReadParamDword(Ctx, L"MicMapSel", UKE_AUDIO_MIC_MAP_DEFAULT);
    Raw->MicBiasFix    = UkeAudioReadParamDword(Ctx, L"MicBiasFix", UKE_AUDIO_MIC_BIAS_FIX_DEFAULT);
    /*
     * When a selector is absent from the registry, default to the vendor tuple.
     * MicMapSel/MicBiasFix already default to the vendor map through their header
     * defaults; frame shape, master HCTRL and the TXFE static init still defaulted
     * to the legacy path, which leaves the WCD939x ADC silent on a Pad 7.
     * The header defaults are deliberately left alone: the select helpers use them
     * as the fail-closed fallback, so an explicit registry 0 still selects legacy.
     */
    Raw->MicFrameSel   = UkeAudioReadParamDword(Ctx, L"MicFrameSel", UKE_AUDIO_MIC_FRAME_VENDOR);
    Raw->MicHCtrlSel   = UkeAudioReadParamDword(Ctx, L"MicHCtrlSel", UKE_AUDIO_MIC_HCTRL_SKIP);
    Raw->MicSnapEn     = UkeAudioReadParamDword(Ctx, L"MicSnapEn", UKE_AUDIO_MIC_SNAP_DEFAULT);
    Raw->MicTxfeInit   = UkeAudioReadParamDword(Ctx, L"MicTxfeInit", UKE_AUDIO_MIC_TXFE_INIT_ON);
    Raw->MicInputSel   = UkeAudioReadParamDword(Ctx, L"MicInputSel", UKE_AUDIO_MIC_INPUT_DEFAULT);
    Raw->MicAdc3Gain   = UkeAudioReadParamDword(Ctx, L"MicAdc3Gain", UKE_AUDIO_MIC_ADC3_GAIN_DEFAULT);
    Raw->MicBias1Order = UkeAudioReadParamDword(Ctx, L"MicBias1Order", 0U);
    Raw->MicHpfBypass  = UkeAudioReadParamDword(Ctx, L"MicHpfBypass", UKE_AUDIO_MIC_HPF_BYPASS_DEFAULT);
}

static VOID UkeAudioExportCurrentMicSelectors(_In_ const UKE_AUDIO_HW_CTX *Ctx, _Out_ UKE_AUDIO_MIC_SELECTORS *Out)
{
    Out->MicMapSelRequested     = Ctx->MicMapSelRequested;
    Out->MicMapSel              = Ctx->MicMapSel;
    Out->MicMapRejected         = Ctx->MicMapRejected;
    Out->MicMap                 = Ctx->MicMap;
    Out->MicBiasFixRequested    = Ctx->MicBiasFixRequested;
    Out->MicBiasFix             = Ctx->MicBiasFix;
    Out->MicBiasFixRejected     = Ctx->MicBiasFixRejected;
    Out->MicFrameSelRequested   = Ctx->MicFrameSelRequested;
    Out->MicFrameSel            = Ctx->MicFrameSel;
    Out->MicFrameRejected       = Ctx->MicFrameRejected;
    Out->MicSwrFrameEffective   = Ctx->MicSwrFrameEffective;
    Out->MicHCtrlSelRequested   = Ctx->MicHCtrlSelRequested;
    Out->MicHCtrlSel            = Ctx->MicHCtrlSel;
    Out->MicHCtrlRejected       = Ctx->MicHCtrlRejected;
    Out->MicSnapEnRequested     = Ctx->MicSnapEnRequested;
    Out->MicSnapEn              = Ctx->MicSnapEn;
    Out->MicSnapRejected        = Ctx->MicSnapRejected;
    Out->MicTxfeInitRequested   = Ctx->MicTxfeInitRequested;
    Out->MicTxfeInit            = Ctx->MicTxfeInit;
    Out->MicTxfeInitRejected    = Ctx->MicTxfeInitRejected;
    Out->MicInputSelRequested   = Ctx->MicInputSelRequested;
    Out->MicInputSel            = Ctx->MicInputSel;
    Out->MicInputSelRejected    = Ctx->MicInputSelRejected;
    Out->MicAdc3GainRequested   = Ctx->MicAdc3GainRequested;
    Out->MicBias1OrderRequested = Ctx->MicBias1OrderRequested;
    Out->MicBias1Order          = Ctx->MicBias1Order;
    Out->MicBias1OrderRejected  = Ctx->MicBias1OrderRejected;
    Out->MicHpfBypassRequested  = Ctx->MicHpfBypassRequested;
    Out->MicHpfBypass           = Ctx->MicHpfBypass;
    Out->MicHpfBypassRejected   = Ctx->MicHpfBypassRejected;
}

static VOID UkeAudioApplyMicSelectors(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ const UKE_AUDIO_MIC_SELECTORS *Sel)
{
    Ctx->MicMapSelRequested     = Sel->MicMapSelRequested;
    Ctx->MicMapSel              = Sel->MicMapSel;
    Ctx->MicMapRejected         = Sel->MicMapRejected;
    Ctx->MicMap                 = Sel->MicMap;
    Ctx->MicBiasFixRequested    = Sel->MicBiasFixRequested;
    Ctx->MicBiasFix             = Sel->MicBiasFix;
    Ctx->MicBiasFixRejected     = Sel->MicBiasFixRejected;
    Ctx->MicFrameSelRequested   = Sel->MicFrameSelRequested;
    Ctx->MicFrameSel            = Sel->MicFrameSel;
    Ctx->MicFrameRejected       = Sel->MicFrameRejected;
    Ctx->MicSwrFrameEffective   = Sel->MicSwrFrameEffective;
    Ctx->MicHCtrlSelRequested   = Sel->MicHCtrlSelRequested;
    Ctx->MicHCtrlSel            = Sel->MicHCtrlSel;
    Ctx->MicHCtrlRejected       = Sel->MicHCtrlRejected;
    Ctx->MicTxfeInitRequested   = Sel->MicTxfeInitRequested;
    Ctx->MicTxfeInit            = Sel->MicTxfeInit;
    Ctx->MicTxfeInitRejected    = Sel->MicTxfeInitRejected;
    Ctx->MicInputSelRequested   = Sel->MicInputSelRequested;
    Ctx->MicInputSel            = Sel->MicInputSel;
    Ctx->MicInputSelRejected    = Sel->MicInputSelRejected;
    Ctx->MicAdc3GainRequested   = Sel->MicAdc3GainRequested;
    Ctx->MicBias1OrderRequested = Sel->MicBias1OrderRequested;
    Ctx->MicBias1Order          = Sel->MicBias1Order;
    Ctx->MicBias1OrderRejected  = Sel->MicBias1OrderRejected;
    Ctx->MicHpfBypassRequested  = Sel->MicHpfBypassRequested;
    Ctx->MicHpfBypass           = Sel->MicHpfBypass;
    Ctx->MicHpfBypassRejected   = Sel->MicHpfBypassRejected;

    /* Lock order HwMutex -> MicSnapMutex matches UkeAudioFlushMicSnapshot. */
    (void)KeWaitForSingleObject(&Ctx->MicSnapMutex, Executive, KernelMode, FALSE, NULL);
    Ctx->MicSnapEnRequested = Sel->MicSnapEnRequested;
    Ctx->MicSnapEn          = Sel->MicSnapEn;
    Ctx->MicSnapRejected    = Sel->MicSnapRejected;
    (void)KeReleaseMutex(&Ctx->MicSnapMutex, FALSE);
}

static VOID UkeAudioReloadMicSelectorsForCapture(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UKE_AUDIO_MIC_SELECTORS_RAW raw;
    UKE_AUDIO_MIC_SELECTORS cur, next;
    UINT32 needsReinit = 0U;

    if (Ctx->CapGraphOpen) {
        return;
    }
    UkeAudioReadRawMicSelectors(Ctx, &raw);
    UkeAudioExportCurrentMicSelectors(Ctx, &cur);
    if (!UkeAudioRefreshMicSelectors(Ctx->CapGraphOpen ? 1U : 0U, &cur, &raw, &next, &needsReinit)) {
        return;
    }
    UkeAudioApplyMicSelectors(Ctx, &next);
    Ctx->MicSelectorReloadCount++;
    if (Ctx->MicCodecReady && needsReinit != 0U) {
        Ctx->MicCodecReady = FALSE;
        Ctx->MicBias1OrderApplied = 0U;
        Ctx->MicCodecReinitCount++;
    }
    if (Ctx->MicSnapEn != 0U) {
        UkeAudioEnsureMicSnapThread(Ctx);
    }
}

static BOOLEAN SwrTxProgramMicBank(_In_ PUKE_AUDIO_HW_CTX Ctx, _In_ UINT8 DevNum, _In_ UINT32 Bank)
{
    const UINT16 slaveBase = (UINT16)UkeAudioMicSlaveBankBase(Ctx->MicMap.SlavePort, Bank);
    const UINT32 masterBase = UkeAudioMicMasterBankBase(Ctx->MicMap.MasterPort, Bank);

    /* WCD939x capture uses simple data ports with an 8-bit interval and offset. */
    if (!SwrTxRegWrite(Ctx, DevNum, slaveBase, (UINT8)Ctx->MicMap.ChannelMask) ||
        !SwrTxRegWrite(Ctx, DevNum, (UINT16)(slaveBase + 2U), (UINT8)Ctx->MicMap.Interval) ||
        !SwrTxRegWrite(Ctx, DevNum, (UINT16)(slaveBase + 4U), (UINT8)Ctx->MicMap.Offset) ||
        !SwrTxRegWrite(Ctx, DevNum, (UINT16)(slaveBase + 8U), 0U)) {
        return FALSE;
    }

    SwrTxWr(Ctx, masterBase, UkeAudioMicMasterPortValue(&Ctx->MicMap));
    SwrTxWr(Ctx, masterBase + 0x04U, Ctx->MicMap.Lane); /* Lane 0 for both maps */
    if (Ctx->MicHCtrlSel == UKE_AUDIO_MIC_HCTRL_LEGACY) {
        SwrTxWr(Ctx, masterBase + 0x10U, 0xF0U); /* Master horizontal window */
        SwrTxWr(Ctx, masterBase + 0x18U, 0U); /* Sample interval high byte */
    }
    return TRUE;
}

static UINT64 UkeAudioPowerGetTimeUs(void *Opaque)
{
    UNREFERENCED_PARAMETER(Opaque);
    return (UINT64)(KeQueryInterruptTime() / 10ULL);
}

static void UkeAudioPowerDelayUs(void *Opaque, UINT32 Microseconds)
{
    UNREFERENCED_PARAMETER(Opaque);
    if (Microseconds >= 1000U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER d;
        d.QuadPart = -((LONGLONG)Microseconds * 10LL);
        (void)KeDelayExecutionThread(KernelMode, FALSE, &d);
    } else {
        KeStallExecutionProcessor((ULONG)Microseconds);
    }
}

/* Vote WCD939x PMIC rails via uke-soc-arb.sys (bobb1 = 3.296V MICBIAS AUTO, ldob7 = 1.8V NPM) */
static VOID UkeAudioVoteWcdRails(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT32 railCount = 0U;
    const UKE_AUDIO_WCD_RAIL *kWcdRails = UkeAudioGetWcdRails(&railCount);
    UINT32 i;

    if (Ctx->MicVrmVoteMask == 3U || !Ctx->Arb.Connected) {
        return;
    }
    for (i = 0U; i < railCount; ++i) {
        UKE_ARB_VRM_VOTE vote;
        RtlZeroMemory(&vote, sizeof(vote));
        vote.RailName  = kWcdRails[i].Name;
        vote.VoltageMv = kWcdRails[i].Mv;
        vote.HasMode   = (UINT8)(kWcdRails[i].HasMode ? 1U : 0U);
        vote.Mode      = (UINT8)kWcdRails[i].Mode;
        vote.Enable    = 1U;
        if (NT_SUCCESS(UkeArbVoteVrm(&Ctx->Arb, &vote))) {
            Ctx->MicVrmVoteMask |= kWcdRails[i].Bit;
        }
    }
    UkeAudioSleepMs(10U);
}

static VOID UkeAudioInitMicCodec(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    PHYSICAL_ADDRESS pa;
    UINT32 i, slvSts = 0U;
    UINT8 devNum = 0U;

    if (Ctx->MicCodecReady || Ctx->SwrTxBase == NULL || Ctx->LpiTlmmBase == NULL) {
        return;
    }

    /* Do not touch LPASS VA/TX/SWR_TX blocks if PRM clock votes failed (prevents unclocked bus aborts) */
    if ((Ctx->MicPrmClkSts & 0xFFFFU) != 0U || ((Ctx->MicPrmClkSts >> 16U) & 0xFFFFU) != 0U) {
        return;
    }

    /* 0. Vote WCD939x PMIC rails (ldob7 1.8V + bobb1 3.296V) BEFORE releasing codec reset */
    UkeAudioVoteWcdRails(Ctx);

    /* 1. Map VA_MACRO (0x06D44000) + TX_MACRO (0x06AE0000) and enable FSGEN + VA SWR clock */
    if (Ctx->VaMacroBase == NULL) {
        pa.QuadPart = (LONGLONG)UKE_AUDIO_VA_MACRO_PHYS;
        Ctx->VaMacroBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_AUDIO_VA_MACRO_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->TxMacroBase == NULL) {
        pa.QuadPart = (LONGLONG)UKE_AUDIO_TX_MACRO_PHYS;
        Ctx->TxMacroBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_AUDIO_TX_MACRO_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->VaMacroBase != NULL) {
        ULONG v;
        UINT32 off;
        /* Stock qcom,fs-gen-sequence: 0x0000|=1, 0x0004=3->1, 0x0080|=2 (FS broadcast) */
        v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0000U));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0000U), v | 1U);
        v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0004U));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0004U), (v & ~3U) | 3U);
        KeStallExecutionProcessor(50U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0004U), (v & ~3U) | 1U);
        v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0080U));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0080U), v | 2U);

        /* Stock lpass_cdc_va_macro_tx_va_mclk_enable: VA_MACRO +0x0008 drives va_swr_master @ 0x06D30000! */
        v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0008U));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0008U), v | 2U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0008U), v | 3U);
        UkeAudioSleepMs(2U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0008U), (v & ~2U) | 1U);
        UkeAudioSleepMs(2U);

        /* OS4 lpass_cdc_va_macro_init (0x15b4..0x15ec): switch CDC_VA_TOP_CSR_SWR_MIC_CTL0..2
         * (+0x00D0/+0x00D4/+0x00D8) from reset default 0xEE -> 0xCC (DIV1) for SWR_MIC0..11 PDM clocks. */
        for (off = UKE_AUDIO_VA_SWR_MIC_CTL0_OFF; off <= UKE_AUDIO_VA_SWR_MIC_CTL2_OFF; off += 4U) {
            v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + off));
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + off), UkeAudioVaSwrMicCtlValue(v));
        }

        Ctx->VaMacroRegs[0] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0000U));
        Ctx->VaMacroRegs[1] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0004U));
        Ctx->VaMacroRegs[2] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0008U));
        Ctx->VaMacroRegs[3] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + 0x0080U));
        Ctx->VaSwrMicCtlRegs[0] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL0_OFF));
        Ctx->VaSwrMicCtlRegs[1] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL1_OFF));
        Ctx->VaSwrMicCtlRegs[2] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL2_OFF));
    }
    /* Do NOT read UKE_AUDIO_VA_MUX_PHYS (0x06E28000): XPU/TZ-gated from APPS on SM7675 (caused .61 SError). */
    Ctx->VaMuxReg = 0xDEADBEEFU;
    if (Ctx->TxMacroBase != NULL) {
        UKE_AUDIO_MMIO_RMW txWrites[3];
        const UINT32 txWriteCount = UkeAudioBuildTxMacroInitWrites(txWrites);
        /* OS4 lpass_cdc_tx_macro_mclk_enable (is-used-swr-gpio=0):
         * write ONLY +0x0000 |= 1, +0x0004 |= 1, and factory TX0_PATH_SEC7 +0x042C;
         * never write spurious +0x0008 or +0x0090. */
        for (i = 0U; i < txWriteCount; ++i) {
            ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + txWrites[i].Offset));
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + txWrites[i].Offset),
                                 UkeAudioRmwValue(v, txWrites[i].Mask, txWrites[i].Value));
        }

        Ctx->TxMacroRegs[0] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0000U));
        Ctx->TxMacroRegs[1] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0004U));
        Ctx->TxMacroRegs[2] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0008U));
        Ctx->TxMacroRegs[3] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0090U));
    }

    /* 2. Release WCD939x codec reset via LPI TLMM GPIO 12 (output LOW 10ms -> HIGH 15ms, 16 mA) */
    {
        volatile ULONG *cfg12 = (volatile ULONG *)(Ctx->LpiTlmmBase + (12U * 0x1000U) + 0x00U);
        volatile ULONG *io12  = (volatile ULONG *)(Ctx->LpiTlmmBase + (12U * 0x1000U) + 0x04U);
        UINT32 cfg = READ_REGISTER_ULONG(cfg12);
        cfg &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6));
        cfg |= (7U << 6) | (1U << 9); /* bias-disable, func=gpio, 16mA, OE=1 */
        WRITE_REGISTER_ULONG(io12, 0U);
        WRITE_REGISTER_ULONG(cfg12, cfg);
        UkeAudioSleepMs(10U);
        WRITE_REGISTER_ULONG(io12, (1U << 1));
        UkeAudioSleepMs(15U);
        Ctx->SwrDiagGpio12 = (READ_REGISTER_ULONG(cfg12) & 0xFFFFU) |
                             ((READ_REGISTER_ULONG(io12) & 0xFFFFU) << 16U);
    }

    /* 3. Reset & initialize SoundWire v2.1.0 VA/TX Master @ 0x06D30000 (exact stock swrm_master_init order, EE1 ONLY!) */
    SwrTxWr(Ctx, 0x0008U, 1U);                        /* SWRM_COMP_SW_RESET (clears stale bank/FIFO across reloads!) */
    UkeAudioSleepMs(2U);
    SwrTxWr(Ctx, 0x101CU, (0x2FU << 16U) | 0x08U);    /* SWRM_MCP_FRAME_CTRL_BANK_ADDR(0): ssp_div=47, rows/cols=0x08 */
    SwrTxWr(Ctx, 0x0500U, 1U);                        /* SWRM_ENUMERATOR_CFG_ADDR = auto-enum */
    {
        UINT32 cfg = SwrTxRd(Ctx, 0x1048U);
        cfg = (cfg & ~(0x1FU << 17U)) | (0x1FU << 17U);
        SwrTxWr(Ctx, 0x1048U, cfg);                   /* SWRM_MCP_CFG_ADDR no-pings = 31 */
    }
    SwrTxWr(Ctx, 0x0314U, 0x80000007U);               /* SWRM_CMD_FIFO_CFG_ADDR */
    SwrTxWr(Ctx, 0x0018U, 1U);                        /* SWRM_LINK_MANAGER_EE = EE1 */
    SwrTxWr(Ctx, 0x0004U, 2U);                        /* SWRM_COMP_CFG IRQ PULSE */
    SwrTxWr(Ctx, 0x5008U, 0xFFFFFFFFU);               /* SWRM_V2_0_INTERRUPT_CLEAR */
    SwrTxWr(Ctx, 0x5004U, 0x001DFDFDU);               /* SWRM_V2_0_INTERRUPT_CPU_EN */
    SwrTxWr(Ctx, 0x0004U, 3U);                        /* SWRM_COMP_CFG ENABLE | PULSE */
    SwrTxWr(Ctx, 0x5060U, 1U);                        /* SWRM_V2_0_CLK_CTRL = CLK_START (AFTER COMP ENABLE!) */

    for (i = 0U; i < 80U; ++i) {
        Ctx->SwrTxLinkSts = SwrTxRd(Ctx, 0x5064U);
        if ((Ctx->SwrTxLinkSts & 1U) != 0U) {
            break;
        }
        UkeAudioSleepMs(1U);
    }

    Ctx->SwrTxCompParams = SwrTxRd(Ctx, 0x0100U);
    Ctx->SwrTxCompSts    = SwrTxRd(Ctx, 0x0014U);
    Ctx->SwrTxIntSts     = SwrTxRd(Ctx, 0x5000U);
    Ctx->SwrTxMcpSts     = SwrTxRd(Ctx, 0x104CU);

    /* Poll for WCD939x TX slave attachment on SWR_TX bus */
    for (i = 0U; i < 40U; ++i) {
        UINT32 d;
        slvSts = SwrTxRd(Ctx, 0x1090U);
        Ctx->SwrTxSlvSts = slvSts;
        for (d = 1U; d <= 11U; ++d) {
            if (((slvSts >> (d * 2U)) & 3U) != 0U) {
                devNum = (UINT8)d;
                break;
            }
        }
        if (devNum != 0U) {
            break;
        }
        UkeAudioSleepMs(5U);
    }
    Ctx->WcdTxDevNum = (UINT32)devNum;

    if (devNum != 0U) {
        UINT8 id0 = 0U, id1 = 0U, id2 = 0U, id3 = 0U;
        BOOLEAN idReadsOk;
        UINT32 curBank = SwrTxRd(Ctx, 0x104CU) & 1U;
        UINT32 nextBank = curBank ^ 1U;
        const UINT16 dpBase = (UINT16)UkeAudioMicSlaveBankBase(Ctx->MicMap.SlavePort, nextBank);
        const UINT16 portCtrl = (UINT16)(0x0102U + 0x100U * Ctx->MicMap.SlavePort);
        const UINT32 frameReg = 0x101CU + 0x40U * nextBank;
        const UINT32 bankDone = 1U << 10U;
        const UINT32 commandError = 1U << 7U;
        BOOLEAN switchQueued = FALSE;
        BOOLEAN targetChannelRead;
        UINT8 targetChannel = 0U;

        Ctx->SwrBankSwitchIrq = 0U;
        Ctx->SwrCapAfterSwitch = 0xFFFFFFFFU;
        Ctx->SwrCapAfterMirror = 0xFFFFFFFFU;
        Ctx->SwrCapReapplied = 0U;

        UkeAudioSleepMs(20U);
        SwrTxWr(Ctx, 0x0308U, 1U); /* Flush stale command FIFO data after auto-enumeration. */
        KeStallExecutionProcessor(200U);
        Ctx->SwrTxReadId = 0U;
        Ctx->SwrTxWriteId = 0U;
        Ctx->SwrTxFirstIgnoredCommand = (SwrTxRd(Ctx, SWR_TX_EE1_INT_STATUS) & SWR_TX_CMD_IGNORED)
            ? 0xFFFFFFFFU : 0U;

        idReadsOk = SwrTxRegRead(Ctx, devNum, 0x3401U, &id0);
        if (!SwrTxRegRead(Ctx, devNum, 0x3402U, &id1)) idReadsOk = FALSE;
        if (!SwrTxRegRead(Ctx, devNum, 0x3403U, &id2)) idReadsOk = FALSE;
        if (!SwrTxRegRead(Ctx, devNum, 0x3404U, &id3)) idReadsOk = FALSE;
        Ctx->WcdChipId = ((UINT32)id3 << 24U) | ((UINT32)id2 << 16U) | ((UINT32)id1 << 8U) | (UINT32)id0;
        if (Ctx->MicBias1Order != 0U && (!idReadsOk || Ctx->WcdChipId != 0x010E0100U)) {
            /* This sequence was qualified against the codec ID on the AMIC1 test unit. */
            Ctx->MicBias1OrderResult.FailedReg = 0x3401U;
            UkeAudioHwFlushTelemetry(Ctx);
            return;
        }

        /* .53 P0: devNum/chip ID known, post-GPIO12-reset/OTP defaults, and
         * before the first codec write.  Read-only and skipped entirely when
         * MicSnapEn=0. */
        UkeAudioFlushMicSnapshot(Ctx, UKE_AUDIO_SNAP_PHASE_P0);

        /* WCD939x ADC3 on AMIC3, MICBIAS3 at the board's 2.75 V, TXD2 in ADC_LP. */
        SwrTxRegUpdate(Ctx, devNum, 0x3001U, 0xC0U, 0xC0U);
        UkeAudioSleepMs(10U);
        SwrTxRegUpdate(Ctx, devNum, 0x3001U, 0x40U, 0U);
        {
            /* .53 MicTxfeInit: vendor wcd939x_init_reg TXFE values, applied as
             * read-modify-write after the 0x3001 bias/precharge sequence and
             * before 0x3128/ADC enable.  Zero writes at the default (0). */
            UKE_AUDIO_MICB_WRITE txfeWrites[4];
            const UINT32 txfeWriteCount = UkeAudioBuildMicTxfeWrites(Ctx->MicTxfeInit, txfeWrites);
            for (i = 0U; i < txfeWriteCount; ++i) {
                SwrTxRegUpdate(Ctx, devNum, txfeWrites[i].Reg, txfeWrites[i].Mask, txfeWrites[i].Value);
            }
        }
        if (Ctx->MicBias1Order != 0U) {
            if (!UkeAudioEnableMicBias1(Ctx->MicBias1Order, Ctx, UkeMicBiasRead, UkeMicBiasWrite, &Ctx->MicBias1OrderResult)) {
                UkeAudioHwFlushTelemetry(Ctx);
                return;
            }
            Ctx->MicBias1OrderApplied = 1U;
        } else {
            UKE_AUDIO_MICB_WRITE inputWrites[4];
            const UINT32 inputWriteCount = UkeAudioBuildMicInputWrites(Ctx->MicInputSel, inputWrites);
            if (inputWriteCount != 0U) {
                for (i = 0U; i < inputWriteCount; ++i) {
                    SwrTxRegUpdate(Ctx, devNum, inputWrites[i].Reg, inputWrites[i].Mask,
                                   inputWrites[i].Value);
                }
            } else {
                SwrTxRegUpdate(Ctx, devNum, 0x3128U, 0x07U, 0x02U); /* CH3_AMIC3 */
            }
            SwrTxRegUpdate(Ctx, devNum, 0x3408U, 0x18U, 0x18U); /* Analog TX and divider clock */
            SwrTxRegUpdate(Ctx, devNum, 0x3417U, 0x01U, 0x01U); /* SCBIAS clock */
            SwrTxRegUpdate(Ctx, devNum, 0x3409U, 0xF0U, 0xF0U); /* TX digital clocks for micbias */
        }
        {
            UKE_AUDIO_MICB_WRITE biasWrites[2];
            const UINT32 biasWriteCount = UkeAudioBuildMicBiasWrites(Ctx->MicBiasFix, biasWrites);
            for (i = 0U; i < biasWriteCount; ++i) {
                SwrTxRegUpdate(Ctx, devNum, biasWrites[i].Reg, biasWrites[i].Mask, biasWrites[i].Value);
            }
        }
        if (Ctx->MicInputSel == UKE_AUDIO_MIC_INPUT_AMIC1) {
            /* MICBIAS1 already enabled by the input write table: clear MICBIAS3
             * so the two biases do not drive the same microphone. */
            SwrTxRegUpdate(Ctx, devNum, 0x3025U, 0xFFU, 0x00U);
        } else {
            SwrTxRegUpdate(Ctx, devNum, 0x3025U, 0xFFU, 0x63U);
        }
        SwrTxRegUpdate(Ctx, devNum, 0x3457U, 0x03U, 0x02U); /* 4.8 MHz request, notch enabled */
        SwrTxRegUpdate(Ctx, devNum, WCD939X_TX_CH4, WCD939X_TX_CH4_HPF3_INIT, WCD939X_TX_CH4_HPF3_INIT);
        {
            /* OS4 wcd939x_enable_req (0x45c4..0x4618): write 0x3411=0x05 BEFORE
             * raising 0x3409 bit 6 (TXD2_CLK_EN 0 -> 1). */
            UKE_AUDIO_MICB_WRITE txd2Writes[3];
            const UINT32 txd2Count = UkeAudioBuildTxd2EnableWrites(txd2Writes);
            for (i = 0U; i < txd2Count; ++i) {
                SwrTxRegUpdate(Ctx, devNum, txd2Writes[i].Reg, txd2Writes[i].Mask, txd2Writes[i].Value);
            }
        }
        {
            UKE_AUDIO_MICB_WRITE adc = UkeAudioAdc3EnableWrite(Ctx->MicAdc3GainRequested);
            SwrTxRegUpdate(Ctx, devNum, adc.Reg, adc.Mask, adc.Value);
        }
        (void)SwrTxRegWrite(Ctx, devNum, 0x3405U, 0x11U); /* 4.8 MHz, both banks */

        /* Pad 7 MASTER_ID_TX is integer-rate PDM. The fractional feature register is unused. */
        (void)SwrTxRegWrite(Ctx, devNum, portCtrl, 0U);
        (void)SwrTxRegWrite(Ctx, 0x0FU, (UINT16)(0x00E0U + 0x10U * nextBank), 1U);
        if (SwrTxProgramMicBank(Ctx, devNum, nextBank)) {
            UINT8 preChannel = 0U;
            (void)SwrTxRegRead(Ctx, devNum, dpBase, &preChannel);
            Ctx->VaMuxBefore = preChannel;

            SwrTxWr(Ctx, frameReg, (SwrTxRd(Ctx, frameReg) & ~UKE_AUDIO_MIC_SWR_FRAME_MASK) |
                    Ctx->MicSwrFrameEffective);
            SwrTxWr(Ctx, 0x5008U, bankDone | commandError);
            switchQueued = SwrTxRegWrite(Ctx, 0x0FU, (UINT16)(0x0060U + 0x10U * nextBank),
                                         (UINT8)((Ctx->MicFrameSel == UKE_AUDIO_MIC_FRAME_VENDOR)
                                             ? UKE_AUDIO_MIC_SWR_FRAME_VENDOR
                                             : UKE_AUDIO_MIC_SWR_FRAME));
        }
        UkeAudioSleepMs(10U);
        Ctx->SwrBankSwitchIrq = SwrTxRd(Ctx, 0x5000U);
        Ctx->SwrTxMcpSts = SwrTxRd(Ctx, 0x104CU);

        if (SwrTxRegRead(Ctx, devNum, dpBase, &targetChannel)) {
            Ctx->SwrCapAfterSwitch = targetChannel;
        }
        if (switchQueued && (Ctx->SwrTxMcpSts & 1U) == nextBank) {
            (void)SwrTxProgramMicBank(Ctx, devNum, curBank);
        }
        targetChannelRead = SwrTxRegRead(Ctx, devNum, dpBase, &targetChannel);
        if (targetChannelRead) {
            Ctx->SwrCapAfterMirror = targetChannel;
        }

        /* Some WCD939x bank transitions lose ChannelEn. Reapply only the selected PDM bit. */
        if (switchQueued && (Ctx->SwrBankSwitchIrq & (bankDone | commandError)) == bankDone &&
            (Ctx->SwrTxMcpSts & 1U) == nextBank && targetChannelRead && targetChannel == 0U &&
            (Ctx->VaMuxBefore & 0xFFU) == Ctx->MicMap.ChannelMask) {
            Ctx->SwrCapReapplied = 1U;
            if (SwrTxRegWrite(Ctx, devNum, dpBase, (UINT8)Ctx->MicMap.ChannelMask) &&
                SwrTxRegRead(Ctx, devNum, dpBase, &targetChannel) &&
                targetChannel == Ctx->MicMap.ChannelMask) {
                Ctx->SwrCapReapplied = 2U;
            }
        }

        {
            UINT8 rbGain = 0U, rbDp = 0U, rbSi = 0U, rbPc = 0U, rbOffset = 0U;
            UINT8 adcMode = 0U, swrRate = 0U, bias = 0U, mux = 0U;
            (void)SwrTxRegRead(Ctx, devNum, 0x3010U, &rbGain);
            (void)SwrTxRegRead(Ctx, devNum, dpBase, &rbDp);
            (void)SwrTxRegRead(Ctx, devNum, (UINT16)(dpBase + 2U), &rbSi);
            (void)SwrTxRegRead(Ctx, devNum, (UINT16)(dpBase + 4U), &rbOffset);
            (void)SwrTxRegRead(Ctx, devNum, portCtrl, &rbPc);
            if (SwrTxRegRead(Ctx, devNum, 0x3411U, &adcMode) && SwrTxRegRead(Ctx, devNum, 0x3405U, &swrRate)) {
                Ctx->WcdAdcClockReadback = (1U << 16U) | ((UINT32)adcMode << 8U) | (UINT32)swrRate;
            }
            if (SwrTxRegRead(Ctx, devNum, 0x3025U, &bias) && SwrTxRegRead(Ctx, devNum, 0x3128U, &mux)) {
                Ctx->WcdMicRoutingReadback = (1U << 16U) | ((UINT32)bias << 8U) | (UINT32)mux;
            }
            Ctx->VaMuxBefore |= ((UINT32)rbGain << 8U) | ((UINT32)rbPc << 16U);
            Ctx->VaMuxAfter = (UINT32)rbDp | ((UINT32)rbSi << 8U) | ((UINT32)rbOffset << 16U);
            Ctx->SwrCapMasterFrame = SwrTxRd(Ctx, frameReg);
            {
                UINT32 masterDp = UkeAudioMicMasterBankBase(Ctx->MicMap.MasterPort, nextBank);
                Ctx->SwrCapMasterPort = SwrTxRd(Ctx, masterDp);
                Ctx->SwrCapDpSnapshot[0] = Ctx->SwrCapMasterPort;
                Ctx->SwrCapDpSnapshot[1] = SwrTxRd(Ctx, masterDp + 0x04U);
                Ctx->SwrCapDpSnapshot[2] = SwrTxRd(Ctx, masterDp + 0x08U);
            }
        }

        /* .50 A/B register audit: the four ports that discriminate the two
         * maps are read in both banks, plus the MICBIAS3 TEST_CTL block.  The
         * .42/.49 readbacks above stay unchanged; these are additive. */
        {
            UINT32 b;
            UINT8 v = 0U;
            Ctx->SwrMapAuditErrors = 0U;
            for (b = 0U; b < 2U; ++b) {
                Ctx->SwrMapMasterP3[b] = SwrTxRd(Ctx, UkeAudioMicMasterBankBase(3U, b));
                Ctx->SwrMapMasterP4[b] = SwrTxRd(Ctx, UkeAudioMicMasterBankBase(4U, b));
                v = 0U;
                if (!SwrTxRegRead(Ctx, devNum, (UINT16)UkeAudioMicSlaveBankBase(1U, b), &v)) {
                    Ctx->SwrMapAuditErrors++;
                }
                Ctx->SwrMapSlaveP1[b] = v;
                v = 0U;
                if (!SwrTxRegRead(Ctx, devNum, (UINT16)UkeAudioMicSlaveBankBase(2U, b), &v)) {
                    Ctx->SwrMapAuditErrors++;
                }
                Ctx->SwrMapSlaveP2[b] = v;
            }
            v = 0U; (void)SwrTxRegRead(Ctx, devNum, UKE_AUDIO_MICB3_TEST_CTL_1, &v);
            Ctx->WcdBiasCtl1 = v;
            v = 0U; (void)SwrTxRegRead(Ctx, devNum, UKE_AUDIO_MICB3_TEST_CTL_2, &v);
            Ctx->WcdBiasCtl2 = v;
            v = 0U; (void)SwrTxRegRead(Ctx, devNum, UKE_AUDIO_MICB3_TEST_CTL_3, &v);
            Ctx->WcdBiasCtl3 = v;
            {
                UINT8 dbg3481 = 0U, sts34ab = 0U;
                BOOLEAN ok81 = SwrTxRegRead(Ctx, devNum, 0x3481U, &dbg3481);
                BOOLEAN okAb = SwrTxRegRead(Ctx, devNum, 0x34ABU, &sts34ab);
                Ctx->WcdReg3481 = ok81 ? (UINT32)dbg3481 : 0xFFFFFFFFU;
                Ctx->WcdReg34AB = okAb ? (UINT32)sts34ab : 0xFFFFFFFFU;
                Ctx->WcdTxModeDbgReadback = (ok81 && okAb)
                    ? ((1U << 16U) | ((UINT32)sts34ab << 8U) | (UINT32)dbg3481)
                    : 0U;
            }
        }
    }

    /* LPASS DEC5 reads SWR_MIC8; mute while the ADC and 75 Hz high-pass filter settle. */
    if (Ctx->TxMacroBase != NULL && devNum != 0U) {
        UINT32 tx5Cfg0;
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x012CU), 0x01U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0128U), 0x09U);
        tx5Cfg0 = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0684U));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0684U),
                             UkeAudioTx5PathCfg0ValueEx(tx5Cfg0, Ctx->MicHpfBypass));
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0680U), 0x34U); /* CLK_EN, mute, 48 kHz */
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0698U), 0x02U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0698U), 0x01U);
        UkeAudioSleepMs(6U);
        {
            UINT32 tx5Vol = UkeAudioMicTx5VolRegFromGainDb(
                (INT32)InterlockedCompareExchange((volatile LONG *)&Ctx->MicGainDb, 0, 0));
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x068CU), tx5Vol);
            Ctx->Tx5VolLive = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x068CU));
        }
        UkeAudioSleepMs(100U);
        /* Release the codec HPF hold after the SWR route and muted decimator are running. */
        SwrTxRegUpdate(Ctx, devNum, WCD939X_TX_CH4, WCD939X_TX_CH4_HPF3_INIT, 0U);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0680U), 0x24U);
        Ctx->Tx5PathCfg0Live = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0684U));
        Ctx->SwrTxEe0Sts = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0680U)) |
                           (READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0128U)) << 8U) |
                           (READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x012CU)) << 16U) |
                           (READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x068CU)) << 24U);
    }

    /* .53 P1: full audit at the end of codec init, after bank switch/audit
     * and the final DEC5/HPF release.  Skipped when MicSnapEn=0. */
    UkeAudioFlushMicSnapshot(Ctx, UKE_AUDIO_SNAP_PHASE_P1);

    Ctx->MicCodecReady = (devNum != 0U) ? TRUE : FALSE;
}

/* =========================================================================
 * AudioReach Microphone Capture Graph Lifecycle
 * ========================================================================= */

static NTSTATUS UkeAudioOpenCaptureGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    UINT8 pkt[UKE_AR_MAX_PKT];
    UKE_AR_ANSWER ans;
    UINT32 len;
    NTSTATUS st;
    UKE_AUDIO_GRAPH_STAGE stage = UkeGraphClosed;

    if (Ctx->CapReleaseFailed) { return STATUS_DEVICE_NOT_READY; }
    if (Ctx->CapGraphOpen) {
        return STATUS_SUCCESS;
    }

    if (Ctx->MicBias1OrderResult.FailedReg != 0U)
        return STATUS_IO_DEVICE_ERROR; /* No automatic replay after a failed hardware transaction. */

    /* .59: safely refresh registry A/B selectors on fresh capture open (CapGraphOpen == 0)
     * before programming SoundWire/codec, avoiding pnputil device-restart pending reboots. */
    UkeAudioReloadMicSelectorsForCapture(Ctx);

    st = UkeAudioEnsurePrmAndLpi(Ctx, FALSE, TRUE);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    UkeAudioInitMicCodec(Ctx);
    if (Ctx->MicBias1Order != 0U && !Ctx->MicBias1OrderApplied)
        return STATUS_DEVICE_NOT_READY;

    if (Ctx->CapDmaVa == NULL || Ctx->SmmuAudioOk == 0U || Ctx->CapDspAddr == 0ULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    len = UkeArOpenMicDevice(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    stage = UkeGraphDeviceOpen;
    len = UkeArConfigMicDevice(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken,
                               UKE_AUDIO_SAMPLE_RATE, UKE_AUDIO_BITS_PER_SAMPLE, 1U, Ctx->MicMap.DecimatorMask);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    len = UkeArOpenCaptureStream(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    stage = UkeGraphStreamOpen;
    len = UkeArConfigCaptureStream(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken,
                                   UKE_AUDIO_SAMPLE_RATE, UKE_AUDIO_BITS_PER_SAMPLE, 1U);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Status != 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }

    len = UkeArMemMap(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken,
                      Ctx->CapDspAddr, UKE_AUDIO_DMA_RING_BYTES);
    st = UkeAudioSendArCmd(Ctx, pkt, len, &ans);
    if (!NT_SUCCESS(st) || ans.Handle == 0U) {
        if (NT_SUCCESS(st)) { st = STATUS_IO_DEVICE_ERROR; }
        goto rollback;
    }
    Ctx->CapMemHandle = ans.Handle;

    st = UkeAudioStartGraph(Ctx, TRUE, &stage);
    if (!NT_SUCCESS(st)) { goto rollback; }

    Ctx->WcdAdcLiveReadback = 0U;
    Ctx->WcdMicBiasTrimReadback = 0U;
    Ctx->WcdTxModeDbgReadback = 0U;
    Ctx->WcdReg3481 = 0xFFFFFFFFU;
    Ctx->WcdReg34AB = 0xFFFFFFFFU;
    if (Ctx->WcdTxDevNum != 0U) {
        UINT8 enable, clocks, bias, filterTrim, driverTrim, dbg3481 = 0U, sts34ab = 0U;
        const UINT8 devNum = (UINT8)Ctx->WcdTxDevNum;
        if (SwrTxRegRead(Ctx, devNum, 0x3010U, &enable) &&
            SwrTxRegRead(Ctx, devNum, 0x3409U, &clocks) &&
            SwrTxRegRead(Ctx, devNum, 0x3025U, &bias)) {
            Ctx->WcdAdcLiveReadback = (1U << 24U) | ((UINT32)bias << 16U) |
                                      ((UINT32)clocks << 8U) | enable;
        }
        {
            BOOLEAN ok81 = SwrTxRegRead(Ctx, devNum, 0x3481U, &dbg3481);
            BOOLEAN okAb = SwrTxRegRead(Ctx, devNum, 0x34ABU, &sts34ab);
            Ctx->WcdReg3481 = ok81 ? (UINT32)dbg3481 : 0xFFFFFFFFU;
            Ctx->WcdReg34AB = okAb ? (UINT32)sts34ab : 0xFFFFFFFFU;
            if (ok81 && okAb) {
                Ctx->WcdTxModeDbgReadback = (1U << 16U) | ((UINT32)sts34ab << 8U) | (UINT32)dbg3481;
            }
        }
        {
            /* Default keeps the .42/.49 legacy pair (0x3072/0x3073) so the
             * control-arm telemetry stays byte-identical; MicBiasFix=1 reads
             * the vendor pair (0x3071/0x3072). */
            const UINT16 filterReg = (Ctx->MicBiasFix != 0U)
                ? UKE_AUDIO_MICB3_TEST_CTL_1 : UKE_AUDIO_MICB3_TEST_CTL_1_LEGACY;
            const UINT16 driverReg = (Ctx->MicBiasFix != 0U)
                ? UKE_AUDIO_MICB3_TEST_CTL_2 : UKE_AUDIO_MICB3_TEST_CTL_2_LEGACY;
            if (SwrTxRegRead(Ctx, devNum, filterReg, &filterTrim) &&
                SwrTxRegRead(Ctx, devNum, driverReg, &driverTrim)) {
                Ctx->WcdMicBiasTrimReadback = (1U << 16U) | ((UINT32)filterTrim << 8U) | driverTrim;
            }
        }
    }
    if (Ctx->VaMacroBase != NULL) {
        Ctx->VaSwrMicCtlRegs[0] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL0_OFF));
        Ctx->VaSwrMicCtlRegs[1] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL1_OFF));
        Ctx->VaSwrMicCtlRegs[2] = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->VaMacroBase + UKE_AUDIO_VA_SWR_MIC_CTL2_OFF));
    }
    /* Do NOT read UKE_AUDIO_VA_MUX_PHYS (0x06E28000): XPU/TZ-gated from APPS on SM7675 (caused .61 SError). */
    Ctx->VaMuxReg = 0xDEADBEEFU;
    if (Ctx->TxMacroBase != NULL) {
        Ctx->TxDec5LiveReadback = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0680U));
        Ctx->Tx5PathCfg0Live    = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->TxMacroBase + 0x0684U));
    }

    Ctx->CapGraphOpen = TRUE;
    Ctx->CapInFlight  = 0U;
    Ctx->CapPending.Mask = 0U;
    Ctx->CapDmaProbePending = FALSE;
    Ctx->CapDmaProbeChangedWords = 0U;
    Ctx->CapDmaProbeUnchangedWords = 0U;
    UkeAudioHwFlushTelemetry(Ctx);
    return STATUS_SUCCESS;

rollback:
    UkeAudioReleaseGraph(Ctx, TRUE, stage);
    return st;
}

static VOID UkeAudioCloseCaptureGraph(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    if (!Ctx->CapGraphOpen) {
        return;
    }
    UkeAudioReleaseGraph(Ctx, TRUE, UkeGraphStreamStarted);
    Ctx->CapPending.Mask = 0U;
    Ctx->CapGraphOpen = FALSE;
    Ctx->CapInFlight  = 0U;
    UkeAudioHwFlushTelemetry(Ctx);
}

/* =========================================================================
 * Streaming Worker Thread (Pumps WaveRT Cyclic Rings <-> AudioReach DSP)
 * ========================================================================= */

static BOOLEAN UkeAudioPumpPlaybackChunk(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _Inout_ UINT32 *ChunkIdx,
                                         _In_ BOOLEAN UseRender)
{
    KIRQL irql;
    UKE_AUDIO_DSP_STATE nextDspState = Ctx->PlayDspState;
    UINT8 *srcVa;
    ULONG bufBytes, oldPos = 0U, readPos, generation;
    INT16 *stereoTmp = Ctx->PlayScratchStereo;
    UINT32 frames = UKE_AUDIO_DMA_CHUNK_BYTES / UKE_AUDIO_TDM_FRAME_BYTES; /* 480 frames = exact 10.000 ms */
    UINT32 stereoBytes = frames * UKE_AUDIO_HOST_FRAME_BYTES; /* 1920 bytes */
    UINT32 slot = (*ChunkIdx) % UKE_AUDIO_DMA_RING_CHUNKS;
    UINT8 *dmaDst;
    UINT8 pkt[UKE_AR_MAX_PKT];
    UINT32 len;

    if (!Ctx->PlayGraphOpen || Ctx->PlayDmaVa == NULL || Ctx->PlayMemHandle == 0U ||
        (Ctx->PlayPending.Mask & (1U << slot)) != 0U) {
        return FALSE;
    }

    /* Keep the host offset and notification intact until the DSP accepts the chunk. */
    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    srcVa    = (UseRender && Ctx->Render.Running) ? Ctx->Render.BufferVa : NULL;
    bufBytes = Ctx->Render.BufferBytes;
    readPos  = Ctx->Render.ReadPosBytes;
    generation = Ctx->Render.BufferGeneration;
    if (bufBytes < UKE_AUDIO_HOST_FRAME_BYTES ||
        (Ctx->PlayHadClientData && generation != Ctx->PlayClientGeneration)) {
        srcVa = NULL; /* A new client buffer can arrive before the worker sees the pause. */
    }
    if (srcVa != NULL) {
        UINT32 copied = 0U;
        oldPos = readPos % bufBytes;
        readPos = oldPos;
        while (copied < stereoBytes) {
            UINT32 avail = bufBytes - readPos;
            UINT32 take = stereoBytes - copied;
            if (take > avail) {
                take = avail;
            }
            RtlCopyMemory(((UINT8 *)stereoTmp) + copied, srcVa + readPos, take);
            copied += take;
            readPos = (readPos + take) % bufBytes;
        }
    }
    KeReleaseSpinLock(&Ctx->StateLock, irql);

    dmaDst = Ctx->PlayDmaVa + ((SIZE_T)slot * UKE_AUDIO_DMA_CHUNK_BYTES);
    if (srcVa != NULL) {
        if (!Ctx->PlayHadClientData) {
            UkeAudioDspReset(&nextDspState);
        }
        nextDspState.VolumePct = (UINT32)InterlockedCompareExchange(&Ctx->SpeakerVolumePct, 0, 0);
        UkeAudioStereoToQuadDspS16(stereoTmp, (INT16 *)dmaDst, frames, &nextDspState);
    } else {
        UkeAudioRampToSilenceS16((INT16 *)dmaDst, frames, Ctx->PlayLastQuad);
    }
    UkeArmDcCivacRange(dmaDst, UKE_AUDIO_DMA_CHUNK_BYTES);
    len = UkeArWriteBuf(pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_PLAY, ++Ctx->NextGprToken,
                        Ctx->PlayDspAddr + ((UINT64)slot * UKE_AUDIO_DMA_CHUNK_BYTES),
                        Ctx->PlayMemHandle, UKE_AUDIO_DMA_CHUNK_BYTES);
    if (!NT_SUCCESS(UkeAudioSendRawGpr(Ctx, pkt, len))) {
        Ctx->PlaySubmitFailures++;
        return FALSE;
    }
    RtlCopyMemory(Ctx->PlayLastQuad, dmaDst + UKE_AUDIO_DMA_CHUNK_BYTES - sizeof(Ctx->PlayLastQuad),
                  sizeof(Ctx->PlayLastQuad));
    Ctx->PlayHadClientData = (srcVa != NULL);
    if (srcVa != NULL) {
        Ctx->PlayDspState = nextDspState;
        Ctx->PlayClientGeneration = generation;
    } else {
        Ctx->PlaySilentChunks++;
    }
    Ctx->PlayBuffersSent++;
    UkeAudioSubmitSlot(&Ctx->PlayPending, slot, Ctx->NextGprToken);
    Ctx->PlayInFlight++;
    (*ChunkIdx)++;

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    if (srcVa != NULL && Ctx->Render.Running && generation == Ctx->Render.BufferGeneration) {
        ULONG notifyCount = Ctx->Render.NotifyCount;
        ULONG notifyStep = (notifyCount >= 2U) ? (bufBytes / notifyCount) : bufBytes;
        PKEVENT notifyEv = Ctx->Render.NotifyEvent;
        Ctx->Render.ReadPosBytes = readPos;
        Ctx->Render.TotalBytesMoved += stereoBytes;
        Ctx->Render.LastChunkQpc = KeQueryPerformanceCounter(&Ctx->Render.QpcFreq);
        if (notifyEv != NULL && notifyStep > 0U &&
            ((oldPos / notifyStep) != (readPos / notifyStep) || readPos < oldPos || stereoBytes >= notifyStep)) {
            KeSetEvent(notifyEv, IO_SOUND_INCREMENT, FALSE);
        }
    }
    KeReleaseSpinLock(&Ctx->StateLock, irql);
    return TRUE;
}

static BOOLEAN UkeAudioSubmitCaptureChunk(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _Inout_ UINT32 *CapChunkIdx)
{
    UINT32 slot = (*CapChunkIdx) % UKE_AUDIO_DMA_RING_CHUNKS;
    UINT8 pkt[UKE_AR_MAX_PKT];
    UINT32 len;

    if (!Ctx->CapGraphOpen || Ctx->CapDmaVa == NULL || Ctx->CapMemHandle == 0U ||
        (Ctx->CapPending.Mask & (1U << slot)) != 0U) {
        return FALSE;
    }

    if (*CapChunkIdx == 0U) {
        /* Check whether the DSP overwrites the first capture DMA slot. */
        RtlFillMemory(Ctx->CapDmaVa, UKE_AUDIO_CAP_CHUNK_BYTES, 0xA5U);
        UkeArmDcCivacRange(Ctx->CapDmaVa, UKE_AUDIO_CAP_CHUNK_BYTES);
        Ctx->CapDmaProbePending = TRUE;
    }
    len = UkeArReadBuf(
        pkt, sizeof(pkt), UKE_AUDIO_GPR_PORT_CAP, ++Ctx->NextGprToken,
        Ctx->CapDspAddr + ((UINT64)slot * UKE_AUDIO_DMA_CHUNK_BYTES),
        Ctx->CapMemHandle, UKE_AUDIO_CAP_CHUNK_BYTES
    );
    if (!NT_SUCCESS(UkeAudioSendRawGpr(Ctx, pkt, len))) {
        Ctx->CapSubmitFailures++;
        return FALSE;
    }
    UkeAudioSubmitSlot(&Ctx->CapPending, slot, Ctx->NextGprToken);
    Ctx->CapInFlight++;
    (*CapChunkIdx)++;
    return TRUE;
}

static VOID UkeAudioHandleCapDone(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ const UKE_AR_ANSWER *Ans
)
{
    UINT32 slot;
    UINT64 dmaOffset;
    UINT8 *dmaSrc;
    UINT32 frames;
    KIRQL irql;
    UINT8 *dstVa;
    ULONG bufBytes, writePos, notifyStep, nCnt;
    PKEVENT notifyEv;
    BOOLEAN muted = (InterlockedCompareExchange(&Ctx->MicMuted, 0, 0) != 0);

    if (!Ctx->CapGraphOpen ||
        !UkeAudioCompleteSlot(&Ctx->CapPending, Ctx->CapDspAddr, UKE_AUDIO_DMA_CHUNK_BYTES,
                              Ctx->CapMemHandle, Ans)) {
        Ctx->CapLateResponseCount++;
        return;
    }
    Ctx->CapBuffersRecvd++;
    Ctx->CapDoneStatus = Ans->Status;
    Ctx->CapReportedBytes = Ans->DataBytes;
    Ctx->CapDspTimestampLo = Ans->TimestampLow;

    /* .53: arm the P2 snapshot on the first READ_DONE of a capture run while
     * capture is running and the graph is open.  The dedicated snapshot
     * thread performs the reads 1.5 s later. */
    if (Ctx->MicSnapEn != 0U && Ctx->CapGraphOpen &&
        InterlockedCompareExchange(&Ctx->Capture.Running, 0, 0) != 0 &&
        InterlockedCompareExchange(&Ctx->MicSnapArmed, 0, 0) == 0) {
        Ctx->MicSnapFirstDoneMs = UkeAudioNowMs();
        InterlockedExchange(&Ctx->MicSnapArmed, 1);
        KeSetEvent(&Ctx->MicSnapWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    if (Ctx->CapInFlight > 0U) {
        Ctx->CapInFlight--;
    }
    dmaOffset = Ans->Address - Ctx->CapDspAddr;
    if (Ctx->CapDmaVa == NULL || Ans->Status != 0U ||
        Ans->Address < Ctx->CapDspAddr || dmaOffset >= UKE_AUDIO_DMA_RING_BYTES ||
        dmaOffset % UKE_AUDIO_DMA_CHUNK_BYTES != 0U || Ans->DataBytes > UKE_AUDIO_CAP_CHUNK_BYTES ||
        Ans->DataBytes % sizeof(INT16) != 0U) {
        Ctx->CapBadResponseCount++;
        return;
    }
    frames = Ans->DataBytes / (UINT32)sizeof(INT16);
    if (frames == 0U) {
        return;
    }
    slot = (UINT32)(dmaOffset / UKE_AUDIO_DMA_CHUNK_BYTES);
    dmaSrc = Ctx->CapDmaVa + ((SIZE_T)slot * UKE_AUDIO_DMA_CHUNK_BYTES);
    UkeArmDcCivacRange(dmaSrc, UKE_AUDIO_CAP_CHUNK_BYTES);

    if (!Ctx->CapPcmStatsCaptured && frames > 0U) {
        UKE_AUDIO_PCM_STATS pcm;
        UkeAudioAnalyzePcmChunk((const INT16 *)dmaSrc, frames, &pcm);
        Ctx->CapPcmChunkSamples = pcm.Samples;
        Ctx->CapPcmZeroSamples = pcm.ZeroSamples;
        Ctx->CapPcmNonZeroSamples = pcm.NonZeroSamples;
        Ctx->CapPcmMinS16 = (UINT32)pcm.MinSample;
        Ctx->CapPcmMaxS16 = (UINT32)pcm.MaxSample;
        Ctx->CapPcmFirstPair = pcm.FirstPair;
        Ctx->CapPcmSecondPair = pcm.SecondPair;
        Ctx->CapPcmStatsCaptured = TRUE;
    }

    if (slot == 0U && Ctx->CapDmaProbePending) {
        const UINT16 *words = (const UINT16 *)dmaSrc;
        UINT32 i, unchanged = 0U;
        for (i = 0U; i < Ans->DataBytes / sizeof(*words); ++i) {
            if (words[i] == 0xA5A5U) {
                unchanged++;
            }
        }
        Ctx->CapDmaProbeUnchangedWords = unchanged;
        Ctx->CapDmaProbeChangedWords = Ans->DataBytes / sizeof(*words) - unchanged;
        Ctx->CapDmaProbePending = FALSE;
        if (unchanged > 0U) {
            /* Clear the diagnostic pattern before advancing the client buffer. */
            RtlZeroMemory(dmaSrc, UKE_AUDIO_CAP_CHUNK_BYTES);
            UkeArmDcCivacRange(dmaSrc, UKE_AUDIO_CAP_CHUNK_BYTES);
        }
    }

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    dstVa    = Ctx->Capture.BufferVa;
    bufBytes = Ctx->Capture.BufferBytes;
    writePos = Ctx->Capture.WritePosBytes;
    nCnt     = Ctx->Capture.NotifyCount;
    notifyEv = Ctx->Capture.NotifyEvent;
    if (Ctx->Capture.Running && dstVa != NULL && bufBytes >= UKE_AUDIO_HOST_FRAME_BYTES) {
        const INT16 *mono = (const INT16 *)dmaSrc;
        ULONG oldPos = writePos % bufBytes;
        UINT32 f, bytesMoved = frames * UKE_AUDIO_HOST_FRAME_BYTES;
        writePos = oldPos;
        for (f = 0U; f < frames; ++f) {
            INT16 raw = mono[f];
            UINT32 absRaw = (raw < 0) ? (UINT32)(-(INT32)raw) : (UINT32)raw;
            INT16 s = muted ? 0 : raw;
            INT16 pair[2] = { s, s };
            const UINT8 *srcP = (const UINT8 *)pair;
            UINT32 rem = UKE_AUDIO_HOST_FRAME_BYTES, off = 0U;
            if (absRaw > Ctx->CapDmaPeakAbs) {
                Ctx->CapDmaPeakAbs = absRaw;
            }
            if (!muted && absRaw > Ctx->CapPeakAbs) {
                Ctx->CapPeakAbs = absRaw;
            }
            while (rem > 0U) {
                UINT32 avail = bufBytes - writePos;
                UINT32 take = (rem < avail) ? rem : avail;
                RtlCopyMemory(dstVa + writePos, srcP + off, take);
                off += take;
                rem -= take;
                writePos = (writePos + take) % bufBytes;
            }
        }
        Ctx->Capture.WritePosBytes = writePos;
        Ctx->Capture.TotalBytesMoved += bytesMoved;
        Ctx->Capture.LastChunkQpc = KeQueryPerformanceCounter(&Ctx->Capture.QpcFreq);

        notifyStep = (nCnt >= 2U) ? (bufBytes / nCnt) : bufBytes;
        if (notifyEv != NULL && notifyStep > 0U &&
            ((oldPos / notifyStep) != (writePos / notifyStep) || writePos < oldPos || bytesMoved >= notifyStep)) {
            KeSetEvent(notifyEv, IO_SOUND_INCREMENT, FALSE);
        }
    }
    KeReleaseSpinLock(&Ctx->StateLock, irql);
}

static VOID UkeAudioProcessRxAnswer(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ const UKE_AR_ANSWER *Ans
)
{
    if (Ans->Opcode == UKE_AR_OP_WRITE_DONE) {
        if (!Ctx->PlayGraphOpen ||
            !UkeAudioCompleteSlot(&Ctx->PlayPending, Ctx->PlayDspAddr, UKE_AUDIO_DMA_CHUNK_BYTES,
                                  Ctx->PlayMemHandle, Ans)) {
            Ctx->PlayLateResponseCount++;
            return;
        }
        Ctx->PlayDoneCount++;
        if (Ctx->PlayInFlight > 0U) {
            Ctx->PlayInFlight--;
        }
    } else if (Ans->Opcode == UKE_AR_OP_READ_DONE) {
        UkeAudioHandleCapDone(Ctx, Ans);
    }
}

/* Called with HwMutex held. A D3 notification may arrive at elevated IRQL,
 * or time out waiting for a graph operation. The worker must consume it even
 * if D0 has already arrived by the time the lock becomes available. */
static VOID UkeAudioQuiesceIfPending(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    if (InterlockedExchange(&Ctx->QuiescePending, 0) != 0) {
        UkeAudioClosePlaybackGraph(Ctx);
        UkeAudioCloseCaptureGraph(Ctx);
        UkeAudioCloseAdspTarget(Ctx);
        /* GLINK renegotiates on D0. Revalidate clocks and pinmux before
         * reusing any mapped register windows in the next power epoch. */
        Ctx->PrmVoted = FALSE;
        Ctx->LpiTdmConfigured = FALSE;
        Ctx->LpiSwrConfigured = FALSE;
        Ctx->MicCodecReady = FALSE;
        Ctx->MicBias1OrderApplied = 0U;
    }
}

static VOID UkeAudioWorkerThread(_In_ PVOID StartContext)
{
    PUKE_AUDIO_HW_CTX ctx = (PUKE_AUDIO_HW_CTX)StartContext;
    UINT32 playChunk = 0U, capSubmitChunk = 0U;
    ULONGLONG playIdleSince = 0ULL;
    BOOLEAN playIdle = FALSE;
    BOOLEAN wasPlaying = FALSE, timerActive = FALSE;
    ULONGLONG playRetryAt = 0ULL, capRetryAt = 0ULL;
    UINT32 ampFailures = 0U;

    /* Registration order is not guaranteed. Do not hold HwMutex across
     * retry delays, or permanently lose the worker if the arbiter starts late. */
    for (UINT32 attempts = 0U; ; ) {
        LARGE_INTEGER delay;
        BOOLEAN suspended;
        (void)KeWaitForSingleObject(&ctx->HwMutex, Executive, KernelMode, FALSE, NULL);
        if (InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
            (void)KeReleaseMutex(&ctx->HwMutex, FALSE);
            PsTerminateSystemThread(STATUS_SUCCESS);
            return;
        }
        suspended = InterlockedCompareExchange(&ctx->PowerSuspended, 0, 0) != 0;
        if (!suspended) {
            NTSTATUS arbSt = UkeArbClientConnect(&ctx->Arb, &GUID_UKE_ARB_CLIENT_AUDIO, "uke-audio");
            if (NT_SUCCESS(arbSt)) { break; } /* still owns HwMutex */
            /* Keep startup ordering retries separate from real initialization
             * and stream failures, including a prior preset load failure. */
            ctx->ArbLastRetryStatus = (UINT32)arbSt;
            if (ctx->ArbRetryCount != MAXULONG) { ++ctx->ArbRetryCount; }
            if (ctx->ArbRetryCount == 1U) {
                UkeAudioWriteParamDword(ctx, L"ArbLastRetryStatus", ctx->ArbLastRetryStatus);
                UkeAudioWriteParamDword(ctx, L"ArbRetryCount", ctx->ArbRetryCount);
            }
            if (attempts < 300U) { ++attempts; }
        }
        (void)KeReleaseMutex(&ctx->HwMutex, FALSE);
        delay.QuadPart = attempts < 300U ? -500000LL : -10000000LL;
        (void)KeWaitForSingleObject(&ctx->WorkerWakeEvent, Executive, KernelMode, FALSE,
                                    suspended ? NULL : &delay);
    }
    {
        NTSTATUS sst = UkeAudioInitSmmuAndDma(ctx);
        if (!NT_SUCCESS(sst)) {
            ctx->LastError = (UINT32)sst;
        }
        ctx->HwInitStage = 3U;
        sst = UkeAudioInitI2c9(ctx);
        if (NT_SUCCESS(sst)) {
            ctx->HwInitStage = 4U;
            (void)Fs19xxProbeAll(ctx);
            ctx->HwInitStage = 5U;
        } else {
            ctx->LastError = (UINT32)sst;
        }
        (void)UkeAudioEnsureAdspConnected(ctx);
        ctx->HwInitStage = 7U;
        UkeAudioHwFlushTelemetry(ctx);
    }
    (void)KeReleaseMutex(&ctx->HwMutex, FALSE);

    /* Real-time kernel thread priority so UI/browser/SSH load never preempts audio DMA pumping */
    (void)KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);

    while (InterlockedCompareExchange(&ctx->Stopping, 0, 0) == 0) {
        BOOLEAN suspended, wantPlay, wantCap, playing, receiving, backoff = FALSE;
        ULONGLONG now;
        LONGLONG warmRemaining = 0;

        (void)KeWaitForSingleObject(&ctx->HwMutex, Executive, KernelMode, FALSE, NULL);
        UkeAudioQuiesceIfPending(ctx);
        now = KeQueryInterruptTime();
        suspended = InterlockedCompareExchange(&ctx->PowerSuspended, 0, 0) != 0;
        wantPlay = !suspended && InterlockedCompareExchange(&ctx->Render.Running, 0, 0) != 0;
        wantCap = !suspended && InterlockedCompareExchange(&ctx->Capture.Running, 0, 0) != 0;

        if (suspended) {
            (void)KeReleaseMutex(&ctx->HwMutex, FALSE);
            if (timerActive) {
                (void)ExSetTimerResolution(0U, FALSE);
                timerActive = FALSE;
            }
            playIdle = wasPlaying = FALSE;
            (void)KeWaitForSingleObject(&ctx->WorkerWakeEvent, Executive, KernelMode, FALSE, NULL);
            continue;
        }
        if (wantPlay) {
            playIdle = FALSE;
            if (!ctx->PlayGraphOpen && !ctx->PlayReleaseFailed && now >= playRetryAt) {
                NTSTATUS ost = UkeAudioOpenPlaybackGraph(ctx);
                if (!NT_SUCCESS(ost)) {
                    ctx->LastError = (UINT32)ost;
                    UkeAudioHwFlushTelemetry(ctx);
                    if (ctx->AmpLastStartStatus != 0U && ampFailures < 4U) { ++ampFailures; }
                    playRetryAt = KeQueryInterruptTime() +
                        (ampFailures >= 4U ? 50000000ULL : ampFailures ? 5000000ULL : 1000000ULL);
                } else {
                    ampFailures = 0U;
                    playChunk = UKE_AUDIO_PLAY_INFLIGHT_TARGET;
                }
            } else if (ctx->PlayGraphOpen && !wasPlaying) {
                ctx->PlayWarmResumes++;
                UkeAudioHwFlushTelemetry(ctx);
            }
        } else if (ctx->PlayGraphOpen) {
            if (!playIdle) {
                playIdleSince = now;
                playIdle = TRUE;
                UkeAudioHwFlushTelemetry(ctx);
            }
            warmRemaining = UkeAudioRemainingTicks(now, playIdleSince,
                                                    UKE_AUDIO_PLAY_IDLE_GRACE_MS * 10000ULL);
            if (warmRemaining == 0) {
                UkeAudioClosePlaybackGraph(ctx);
                playIdle = FALSE;
            }
        }
        if (!ctx->PlayGraphOpen) {
            playIdle = FALSE;
            if (!wantPlay) { ampFailures = 0U; playRetryAt = 0ULL; }
        }
        wasPlaying = wantPlay && ctx->PlayGraphOpen;

        if (wantCap && !ctx->CapGraphOpen && !ctx->CapReleaseFailed && now >= capRetryAt) {
            NTSTATUS ost = UkeAudioOpenCaptureGraph(ctx);
            if (NT_SUCCESS(ost) && ctx->CapGraphOpen) {
                capSubmitChunk = 0U;
            } else {
                ctx->LastError = (UINT32)ost;
                capRetryAt = KeQueryInterruptTime() + 1000000ULL;
            }
            UkeAudioHwFlushTelemetry(ctx);
        } else if (!wantCap && ctx->CapGraphOpen) {
            UkeAudioCloseCaptureGraph(ctx);
            UkeAudioHwFlushTelemetry(ctx);
        }

        if (ctx->PlayGraphOpen) {
            while (ctx->PlayInFlight < UKE_AUDIO_PLAY_INFLIGHT_TARGET) {
                if (!UkeAudioPumpPlaybackChunk(ctx, &playChunk, wantPlay)) {
                    break;
                }
            }
        }

        if (wantCap && ctx->CapGraphOpen) {
            while (ctx->CapInFlight < UKE_AUDIO_CAP_INFLIGHT_TARGET) {
                if (!UkeAudioSubmitCaptureChunk(ctx, &capSubmitChunk)) {
                    break;
                }
            }
        }

        if (InterlockedExchange(&ctx->VolumeDirty, 0) != 0) {
            Fs19xxApplyLiveVolume(ctx);
        }
        if (InterlockedExchange(&ctx->MicVolumeDirty, 0) != 0) {
            if (ctx->TxMacroBase != NULL && ctx->MicCodecReady) {
                UINT32 tx5Vol = UkeAudioMicTx5VolRegFromGainDb(
                    (INT32)InterlockedCompareExchange((volatile LONG *)&ctx->MicGainDb, 0, 0));
                WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->TxMacroBase + 0x068CU), tx5Vol);
                ctx->Tx5VolLive = READ_REGISTER_ULONG((volatile ULONG *)(ctx->TxMacroBase + 0x068CU));
            }
        }

        playing = ctx->PlayGraphOpen;
        receiving = (playing && (wantPlay || ctx->PlayInFlight != 0U)) ||
                    (wantCap && ctx->CapGraphOpen);
        if (receiving) {
            /*
             * Wait once per tick on unified GLINK RX (no waitMs=1U 5 ms poll trap!):
             * handles BOTH WRITE_DONE and READ_DONE without cross-channel stalls.
             */
            UKE_AR_ANSWER ans;
            RtlZeroMemory(&ans, sizeof(ans));
            UINT32 receiveMs = 80U;

            if (warmRemaining != 0) {
                ULONGLONG remainingMs = ((ULONGLONG)-warmRemaining + 9999ULL) / 10000ULL;
                if (remainingMs < receiveMs) {
                    receiveMs = (UINT32)remainingMs;
                }
            }
            NTSTATUS rx = UkeAudioRecvRawGpr(ctx, receiveMs, &ans);
            if (NT_SUCCESS(rx)) {
                UkeAudioProcessRxAnswer(ctx, &ans);
            } else {
                /* A removed ADSP fails immediately. Never spin a realtime thread. */
                backoff = TRUE;
                ctx->StreamReceiveTimeouts++;
                /* The DSP still owns submitted buffers until the corresponding DONE. */
            }

        }

        (void)KeReleaseMutex(&ctx->HwMutex, FALSE);

        /* PowerChangeState can close a graph synchronously. Only the worker
         * adjusts the timer, outside HwMutex and outside power IRP dispatch. */
        if (playing != timerActive) {
            (void)ExSetTimerResolution(playing ? 10000U : 0U, playing);
            timerActive = playing;
        }
        if (backoff || (!receiving && (wantPlay || wantCap || playIdle))) {
            LARGE_INTEGER wait;
            wait.QuadPart = backoff ? -100000LL : -1000000LL;
            if (!backoff && playIdle && (!wantCap || warmRemaining > wait.QuadPart)) {
                wait.QuadPart = warmRemaining;
            }
            (void)KeWaitForSingleObject(&ctx->WorkerWakeEvent, Executive, KernelMode, FALSE, &wait);
        } else if (!receiving) {
            (void)KeWaitForSingleObject(&ctx->WorkerWakeEvent, Executive, KernelMode, FALSE, NULL);
        }
    }

    (void)KeWaitForSingleObject(&ctx->HwMutex, Executive, KernelMode, FALSE, NULL);
    UkeAudioClosePlaybackGraph(ctx);
    UkeAudioCloseCaptureGraph(ctx);
    (void)KeReleaseMutex(&ctx->HwMutex, FALSE);

    if (timerActive) {
        (void)ExSetTimerResolution(0U, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* =========================================================================
 * Public Init / Cleanup / Stream / Volume API
 * ========================================================================= */

NTSTATUS UkeAudioHwInit(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_opt_ PUNICODE_STRING RegistryPath,
    _In_opt_ PDRIVER_OBJECT DriverObject
)
{
    PHYSICAL_ADDRESS pa;
    HANDLE hThread = NULL;
    NTSTATUS st;

    RtlZeroMemory(Ctx, sizeof(*Ctx));
    Ctx->DriverObject = DriverObject;
    KeInitializeSpinLock(&Ctx->StateLock);
    KeInitializeMutex(&Ctx->HwMutex, 0);
    ExInitializeFastMutex(&Ctx->AdspTargetLock);
    UkeDmaQuarantineInit(&Ctx->DmaQuarantine, UKE_DMA_QUARANTINE_DEFAULT_CAP);
    KeInitializeEvent(&Ctx->WorkerWakeEvent, SynchronizationEvent, FALSE);
    KeInitializeMutex(&Ctx->MicSnapMutex, 0);
    KeInitializeEvent(&Ctx->MicSnapWakeEvent, SynchronizationEvent, FALSE);

    Ctx->SpeakerVolumePct = 100;
    Ctx->SpeakerMuted     = 0;
    Ctx->MicVolumePct     = 85;
    Ctx->MicGainDb        = 0; /* 0 dB relative to OS4 factory TX_DEC5 +18 dB (0x12) */
    Ctx->MicMuted         = 0;
    Ctx->NextGprToken     = 100U;

    if (RegistryPath != NULL && RegistryPath->Buffer != NULL &&
        RegistryPath->Length > 0 && RegistryPath->Length < sizeof(Ctx->SvcPathBuf) - sizeof(WCHAR)) {
        RtlCopyMemory(Ctx->SvcPathBuf, RegistryPath->Buffer, RegistryPath->Length);
        Ctx->SvcPathBuf[RegistryPath->Length / sizeof(WCHAR)] = L'\0';
        Ctx->SvcPath.Buffer = Ctx->SvcPathBuf;
        Ctx->SvcPath.Length = RegistryPath->Length;
        Ctx->SvcPath.MaximumLength = (USHORT)sizeof(Ctx->SvcPathBuf);
    }

    /* .50/.59 A/B selectors: read from <Service>\Parameters at init and refreshed
     * fail-closed on fresh capture graph open (CapGraphOpen == 0). */
    {
        UKE_AUDIO_MIC_SELECTORS_RAW rawSel;
        UKE_AUDIO_MIC_SELECTORS resolvedSel;
        UkeAudioReadRawMicSelectors(Ctx, &rawSel);
        UkeAudioResolveMicSelectors(&rawSel, &resolvedSel);
        UkeAudioApplyMicSelectors(Ctx, &resolvedSel);
    }

    Ctx->HwInitStage = 1U;

    /* Map TLMM for FS19xx reset GPIOs (30, 149, 124, 123) */
    pa.QuadPart = (LONGLONG)UKE_AUDIO_TLMM_PHYS;
    Ctx->TlmmBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_AUDIO_TLMM_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->TlmmBase == NULL) {
        Ctx->LastError = (UINT32)STATUS_INSUFFICIENT_RESOURCES;
        UkeAudioHwFlushTelemetry(Ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Ctx->HwInitStage = 2U;

    /* Load fs19xx.fsm preset (non-fatal if not staged yet) */
    st = UkeAudioLoadFs19xxPreset(Ctx);
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (UINT32)st;
    }

    /* Publish the optional snapshot thread before the capture worker can
     * reload selectors and attempt to create it a second time. */
    UkeAudioEnsureMicSnapThread(Ctx);

    /* Start background audio thread (completes arbiter/SMMU/I2C9/amp bringup off PnP ROOT thread) */
    st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, UkeAudioWorkerThread, Ctx);
    if (NT_SUCCESS(st)) {
        st = ObReferenceObjectByHandle(hThread, SYNCHRONIZE, *PsThreadType, KernelMode,
                                       (PVOID *)&Ctx->WorkerThread, NULL);
        if (!NT_SUCCESS(st)) {
            Ctx->WorkerThread = NULL;
            InterlockedExchange(&Ctx->Stopping, 1);
            KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
            (void)ZwWaitForSingleObject(hThread, FALSE, NULL);
        }
        ZwClose(hThread);
    }
    if (!NT_SUCCESS(st)) {
        Ctx->LastError = (UINT32)st;
        UkeAudioHwCleanup(Ctx);
        return st;
    }

    UkeAudioHwFlushTelemetry(Ctx);
    return STATUS_SUCCESS;
}

VOID UkeAudioHwSetPowerState(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN PowerOn)
{
    if (Ctx == NULL) {
        return;
    }
    if (!PowerOn) {
        InterlockedExchange(&Ctx->PowerSuspended, 1L);
        InterlockedExchange(&Ctx->QuiescePending, 1L);
        KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER waitTo;
            waitTo.QuadPart = -50000000LL; /* 5 s bounded wait */
            if (KeWaitForSingleObject(&Ctx->HwMutex, Executive, KernelMode, FALSE, &waitTo) == STATUS_SUCCESS) {
                UkeAudioQuiesceIfPending(Ctx);
                (void)KeReleaseMutex(&Ctx->HwMutex, FALSE);
            }
        }
    } else {
        InterlockedExchange(&Ctx->PowerSuspended, 0L);
        KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    UKE_TRACE_POWER(g_UkeAudioTrace, PowerOn ? "PowerD0" : "PowerD3", PowerOn ? 1U : 4U, STATUS_SUCCESS);
}

VOID UkeAudioHwCleanup(_Inout_ PUKE_AUDIO_HW_CTX Ctx)
{
    if (Ctx == NULL) {
        return;
    }
    InterlockedExchange(&Ctx->Stopping, 1);
    KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
    if (Ctx->WorkerThread != NULL) {
        (void)KeWaitForSingleObject(Ctx->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->WorkerThread);
        Ctx->WorkerThread = NULL;
    }
    InterlockedExchange(&Ctx->MicSnapStopping, 1);
    KeSetEvent(&Ctx->MicSnapWakeEvent, IO_NO_INCREMENT, FALSE);
    if (Ctx->MicSnapThread != NULL) {
        (void)KeWaitForSingleObject(Ctx->MicSnapThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Ctx->MicSnapThread);
        Ctx->MicSnapThread = NULL;
    }
    UkeAudioCloseAdspTarget(Ctx);
    UkeAudioTeardownSmmu(Ctx);
    if (Ctx->GraphCloseFailed) {
        uke_u64 nowMs = (uke_u64)(KeQueryInterruptTime() / 10000ULL);
        if (Ctx->PlayDmaVa != NULL) {
            (void)UkeDmaQuarantineAdd(&Ctx->DmaQuarantine, (uke_u64)(ULONG_PTR)Ctx->PlayDmaVa,
                                      (uke_u64)Ctx->PlayDmaPa.QuadPart, UKE_AUDIO_DMA_MAP_BYTES,
                                      nowMs, UKE_DMA_Q_REASON_STOP_TIMEOUT, 1U);
        }
        if (Ctx->CapDmaVa != NULL) {
            (void)UkeDmaQuarantineAdd(&Ctx->DmaQuarantine, (uke_u64)(ULONG_PTR)Ctx->CapDmaVa,
                                      (uke_u64)Ctx->CapDmaPa.QuadPart, UKE_AUDIO_DMA_MAP_BYTES,
                                      nowMs, UKE_DMA_Q_REASON_STOP_TIMEOUT, 2U);
        }
        UKE_TRACE_DMA_QUARANTINE(
            g_UkeAudioTrace,
            UKE_DMA_Q_REASON_STOP_TIMEOUT,
            Ctx->DmaQuarantine.QuarantinedRegions,
            Ctx->DmaQuarantine.QuarantinedBytes,
            UkeDmaQuarantineOldestAgeMs(&Ctx->DmaQuarantine, nowMs),
            Ctx->DmaQuarantine.Degraded);
    }
    if (Ctx->PlayDmaVa != NULL && !Ctx->GraphCloseFailed) {
        MmFreeContiguousMemorySpecifyCache(Ctx->PlayDmaVa, UKE_AUDIO_DMA_MAP_BYTES, MmCached);
        Ctx->PlayDmaVa = NULL;
    }
    if (Ctx->CapDmaVa != NULL && !Ctx->GraphCloseFailed) {
        MmFreeContiguousMemorySpecifyCache(Ctx->CapDmaVa, UKE_AUDIO_DMA_MAP_BYTES, MmCached);
        Ctx->CapDmaVa = NULL;
    }
    if (Ctx->PresetRaw != NULL) {
        ExFreePoolWithTag(Ctx->PresetRaw, UKE_AUDIO_POOL_TAG);
        Ctx->PresetRaw = NULL;
    }
    if (Ctx->VaMacroBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->VaMacroBase, UKE_AUDIO_VA_MACRO_SPAN);
        Ctx->VaMacroBase = NULL;
    }
    if (Ctx->TxMacroBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->TxMacroBase, UKE_AUDIO_TX_MACRO_SPAN);
        Ctx->TxMacroBase = NULL;
    }
    if (Ctx->SwrTxBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->SwrTxBase, UKE_AUDIO_SWR_TX_SPAN);
        Ctx->SwrTxBase = NULL;
    }
    if (Ctx->LpiTlmmBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->LpiTlmmBase, UKE_AUDIO_LPI_TLMM_SPAN);
        Ctx->LpiTlmmBase = NULL;
    }
    if (Ctx->I2c9Base != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->I2c9Base, UKE_GENI_SE_SPAN);
        Ctx->I2c9Base = NULL;
    }
    if (Ctx->TlmmBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->TlmmBase, UKE_AUDIO_TLMM_SPAN);
        Ctx->TlmmBase = NULL;
    }
    UkeArbClientDisconnect(&Ctx->Arb, Ctx->GraphCloseFailed ? FALSE : TRUE);
}

VOID UkeAudioHwAttachStreamBuffer(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _In_opt_ UINT8 *BufferVa,
    _In_ ULONG BufferBytes,
    _In_ ULONG NotifyCount
)
{
    KIRQL irql;
    UKE_AUDIO_STREAM_RING *ring = IsCapture ? &Ctx->Capture : &Ctx->Render;

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    ring->BufferVa      = BufferVa;
    ring->BufferBytes   = BufferBytes;
    ring->BufferGeneration++;
    ring->NotifyCount   = NotifyCount;
    ring->ReadPosBytes  = 0U;
    ring->WritePosBytes = 0U;
    ring->TotalBytesMoved = 0ULL;
    ring->Active        = (BufferVa != NULL) ? 1 : 0;
    KeReleaseSpinLock(&Ctx->StateLock, irql);
}

VOID UkeAudioHwSetNotifyEvent(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _In_opt_ PKEVENT Event
)
{
    KIRQL irql;
    UKE_AUDIO_STREAM_RING *ring = IsCapture ? &Ctx->Capture : &Ctx->Render;

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    ring->NotifyEvent = Event;
    KeReleaseSpinLock(&Ctx->StateLock, irql);
}

NTSTATUS UkeAudioHwSetStreamRun(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN IsCapture, _In_ BOOLEAN Run,
                                _In_ BOOLEAN ResetPosition)
{
    KIRQL irql;
    UKE_AUDIO_STREAM_RING *ring = IsCapture ? &Ctx->Capture : &Ctx->Render;

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    if (ResetPosition) {
        ring->BufferGeneration++;
        ring->ReadPosBytes = 0U;
        ring->WritePosBytes = 0U;
        ring->TotalBytesMoved = 0ULL;
        ring->LastChunkQpc.QuadPart = 0LL;
        if (IsCapture) {
            Ctx->CapPcmStatsCaptured = FALSE;
            Ctx->CapPcmChunkSamples = 0U;
            Ctx->CapPcmZeroSamples = 0U;
            Ctx->CapPcmNonZeroSamples = 0U;
            Ctx->CapPcmMinS16 = 0U;
            Ctx->CapPcmMaxS16 = 0U;
            Ctx->CapPcmFirstPair = 0U;
            Ctx->CapPcmSecondPair = 0U;
        } else {
            Ctx->RenderStopResets++;
        }
    }
    if (Run && ring->Running == 0) {
        ring->StartQpc = KeQueryPerformanceCounter(&ring->QpcFreq);
        if (IsCapture) {
            /* .53: each capture run arms at most one P2 snapshot. */
            InterlockedExchange(&Ctx->MicSnapArmed, 0);
            InterlockedExchange(&Ctx->MicSnapP2Done, 0);
        }
    } else if (IsCapture && !Run) {
        /* Cancel a P2 snapshot that has not fired yet. */
        if (InterlockedExchange(&Ctx->MicSnapP2Done, 1) == 0) {
            KeSetEvent(&Ctx->MicSnapWakeEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    ring->Running = Run ? 1 : 0;
    KeReleaseSpinLock(&Ctx->StateLock, irql);

    KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

VOID UkeAudioHwGetPosition(
    _Inout_ PUKE_AUDIO_HW_CTX Ctx,
    _In_ BOOLEAN IsCapture,
    _Out_ PULONGLONG PlayOffset,
    _Out_ PULONGLONG WriteOffset
)
{
    KIRQL irql;
    UKE_AUDIO_STREAM_RING *ring = IsCapture ? &Ctx->Capture : &Ctx->Render;
    ULONGLONG pos = 0ULL;
    ULONG bufBytes = 0U;

    KeAcquireSpinLock(&Ctx->StateLock, &irql);
    bufBytes = ring->BufferBytes;
    if (bufBytes > 0U) {
        if (!IsCapture) {
            /*
             * Strict zero-tear WaveRT PlayOffset / WriteOffset invariant:
             *   - Before PlayGraphOpen + first DMA read, stay pinned at (0, 0) (zero QPC snapback!).
             *   - WriteOffset == ReadPosBytes (EXACT boundary of what DMA has already read).
             *   - PlayOffset smoothly interpolates [ReadPos - 1 chunk .. ReadPos - 4] over 10.000 ms.
             */
            ULONG chunkStereo = (UKE_AUDIO_DMA_CHUNK_BYTES / 2U); /* 1920 B = 10.000 ms */
            if (Ctx->PlayGraphOpen && ring->TotalBytesMoved >= (ULONGLONG)chunkStereo) {
                ULONG readPos = ring->ReadPosBytes % bufBytes;
                ULONG basePos = (readPos + bufBytes - (chunkStereo % bufBytes)) % bufBytes;
                ULONG subBytes = 0U;
                ULONG maxSub = chunkStereo - UKE_AUDIO_HOST_FRAME_BYTES;
                if (ring->Running != 0 && ring->LastChunkQpc.QuadPart > 0LL && ring->QpcFreq.QuadPart > 0LL) {
                    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
                    if (now.QuadPart > ring->LastChunkQpc.QuadPart) {
                        ULONGLONG elapsed = (ULONGLONG)(now.QuadPart - ring->LastChunkQpc.QuadPart);
                        ULONGLONG b = (elapsed * UKE_AUDIO_HOST_BYTES_PER_SEC) / (ULONGLONG)ring->QpcFreq.QuadPart;
                        b &= ~((ULONGLONG)(UKE_AUDIO_HOST_FRAME_BYTES - 1U));
                        subBytes = (b > (ULONGLONG)maxSub) ? maxSub : (ULONG)b;
                    }
                }
                *PlayOffset  = (ULONGLONG)((basePos + subBytes) % bufBytes);
                *WriteOffset = (ULONGLONG)readPos;
            } else {
                *PlayOffset  = 0ULL;
                *WriteOffset = 0ULL;
            }
            KeReleaseSpinLock(&Ctx->StateLock, irql);
            return;
        } else {
            /* Capture: pinned at (0, 0) until first READ_DONE; then PlayOffset/WriteOffset mark valid DMA write cursor */
            if (Ctx->CapGraphOpen && ring->TotalBytesMoved > 0ULL) {
                pos = (ULONGLONG)(ring->WritePosBytes % bufBytes);
            } else {
                pos = 0ULL;
            }
            KeReleaseSpinLock(&Ctx->StateLock, irql);
            *PlayOffset  = pos;
            *WriteOffset = pos;
            return;
        }
    }
    KeReleaseSpinLock(&Ctx->StateLock, irql);

    *PlayOffset  = 0ULL;
    *WriteOffset = 0ULL;
}

VOID UkeAudioHwSetSpeakerVolume(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG Percent)
{
    if (Percent < 0) Percent = 0;
    if (Percent > 100) Percent = 100;
    InterlockedExchange(&Ctx->SpeakerVolumePct, Percent);
    InterlockedExchange(&Ctx->VolumeDirty, 1);
    KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
}

LONG UkeAudioHwGetSpeakerVolume(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    return InterlockedCompareExchange((volatile LONG *)&Ctx->SpeakerVolumePct, 0, 0);
}

VOID UkeAudioHwSetSpeakerMute(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN Muted)
{
    InterlockedExchange(&Ctx->SpeakerMuted, Muted ? 1 : 0);
    InterlockedExchange(&Ctx->VolumeDirty, 1);
    KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
}

BOOLEAN UkeAudioHwGetSpeakerMute(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    return (InterlockedCompareExchange((volatile LONG *)&Ctx->SpeakerMuted, 0, 0) != 0);
}

VOID UkeAudioHwSetMicVolume(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG Percent)
{
    if (Percent < 0) Percent = 0;
    if (Percent > 100) Percent = 100;
    InterlockedExchange(&Ctx->MicVolumePct, Percent);
}

LONG UkeAudioHwGetMicVolume(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    return InterlockedCompareExchange((volatile LONG *)&Ctx->MicVolumePct, 0, 0);
}

VOID UkeAudioHwSetMicGainDb(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ LONG RelGainDb)
{
    if (RelGainDb < UKE_AUDIO_MIC_VOL_MIN_DB) RelGainDb = UKE_AUDIO_MIC_VOL_MIN_DB;
    if (RelGainDb > UKE_AUDIO_MIC_VOL_MAX_DB) RelGainDb = UKE_AUDIO_MIC_VOL_MAX_DB;
    InterlockedExchange(&Ctx->MicGainDb, RelGainDb);
    InterlockedExchange(&Ctx->MicVolumeDirty, 1);
    KeSetEvent(&Ctx->WorkerWakeEvent, IO_NO_INCREMENT, FALSE);
}

LONG UkeAudioHwGetMicGainDb(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    return InterlockedCompareExchange((volatile LONG *)&Ctx->MicGainDb, 0, 0);
}

VOID UkeAudioHwSetMicMute(_Inout_ PUKE_AUDIO_HW_CTX Ctx, _In_ BOOLEAN Muted)
{
    InterlockedExchange(&Ctx->MicMuted, Muted ? 1 : 0);
}

BOOLEAN UkeAudioHwGetMicMute(_In_ PUKE_AUDIO_HW_CTX Ctx)
{
    return (InterlockedCompareExchange((volatile LONG *)&Ctx->MicMuted, 0, 0) != 0);
}
