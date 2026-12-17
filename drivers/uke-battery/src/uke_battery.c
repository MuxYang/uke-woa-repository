// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <wmistr.h>
#include <wmilib.h>
#include <batclass.h>
#include <initguid.h>
#include <wdmguid.h>
#pragma warning(pop)

#include <uke/spmi_bus_if.h>
#include "uke_battery_hw.h"
#include "uke_batt_glink.h"
#include <uke/adsp_ioctl.h>
#include "../../uke-adsp/src/uke_adsp_idle.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeBattTrace, "UkeWoA.Battery", UKE_ETW_GUID_BATTERY);

static const GUID kConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xda, 0x47u}
};

#define UKE_BATT_CORE_BUDGET_MS     1200U
#define UKE_BATT_PROP_BUDGET_MS     120U
#define UKE_BATT_PAN_PENDING_MAX    128U
#define UKE_BATT_EXT_BUDGET_MS      1200U

typedef struct _UKE_BATT_SNAPSHOT {
    UKE_BATTERY_DIAG Diag;
    UKE_SOC_SOURCE SocSource;
    BOOLEAN GlinkBacked;
    ULONGLONG LastFreshCapacityMs;
    ULONG FullMwh;
    ULONG DesignMwh;
    ULONG Cycles;
    ULONG TempValid;
    LONG TempCentiC;
    LONG TimeToEmptySec;
} UKE_BATT_SNAPSHOT;

typedef struct _UKE_BATT_CTX {
    WDFDEVICE              Device;
    UNICODE_STRING         ServicePath;
    WDFWAITLOCK            DataLock;
    PVOID                  DisplayRegistration;
    PCALLBACK_OBJECT       PmicNotification;
    PVOID                  PmicNotificationRegistration;
    volatile LONG          DisplayOff;
    volatile LONG          PmicRxPending;
    volatile LONG          PmicNotifyObserved;
    WDFTIMER               PollTimer;
    WDFWORKITEM            PollWorkItem;
    KSPIN_LOCK             PollLock; /* enqueue and stop gate */
    BOOLEAN                PollingActive;
    BOOLEAN                PollWorkQueued;
    BOOLEAN                PollWorkPending;
    KEVENT                 StopEvent;
    KEVENT                 AdspRemoveEvent;

    /* Published under DataLock. Hardware and mutable sampling state belong to PollWorkItem. */
    UKE_BATT_SNAPSHOT      Snapshot;

    UKE_SPMI_BUS_INTERFACE SpmiIf;
    BOOLEAN                HasSpmiIf;

    PVOID                  ClassData;
    WMILIB_CONTEXT         WmiLibContext;
    BOOLEAN                WmiRegistered;

    ULONG                  BatteryTag;
    ULONG                  LearnedFullMwh;
    ULONG                  LearnedDesignMwh;
    ULONG                  LastNotifiedTag;
    ULONG                  LastNotifiedPower;
    ULONG                  LastNotifiedCapacity;
    BOOLEAN                NotifyActive;
    BOOLEAN                NotifyPending;
    BATTERY_NOTIFY         NotifyState;

    ULONGLONG              LastBclSampleMs;
    ULONGLONG              LastCoreStartMs;
    ULONGLONG              LastMaintenanceMs;
    ULONG                  DiagStep;
    ULONGLONG              PollCount;
    UKE_BATT_FILTER_STATE  FilterState;
    UKE_BATT_COULOMB_STATE CoulombState;
    ULONG                  ReportedSocCentiPct;
    BOOLEAN                HasPrevFineSoc;
    BOOLEAN                FineCapacityActive;
    UKE_BATTERY_DIAG       Diag;

    /* Stage 5 PMIC GLINK (PMIC_RTR_ADSP_APPS) client & fast-charge handshake state */
    PFILE_OBJECT           AdspFileObj;
    PDEVICE_OBJECT         AdspDevObj;
    PVOID                  AdspPnpNotify;
    BOOLEAN                CoreRefreshPending;
    BOOLEAN                MaintainingGlink;
    ULONG                  NotifyRxCount;
    ULONG                  LastGlinkRoundMs;
    ULONG                  GlinkSendFails;
    ULONG                  GlinkRecvTimeouts;
    ULONG                  GlinkDisconnectCount;
    UKE_PMIC_PROBE_BACKOFF GlinkBackoff;
    UKE_SOC_SOURCE         SocSource;
    ULONG                  SocAgeMs;
    UKE_PMIC_SOC_CACHE     SocCache;
    UKE_PMIC_BATT_DATA     CoreData;
    ULONGLONG              LastFgKickMs;
    ULONG                  FgKickCount;
    uke_u32                LastAppliedFbBlank;
    uke_i32                LastXmBattTempDeciC;
    UKE_ADSP_GLINK_MSG      WireMessage;
    ULONG                  PanPending[UKE_BATT_PAN_PENDING_MAX];
    ULONG                  PanPendingHead;
    ULONG                  PanPendingCount;
    ULONG                  NextExtProperty;
    BOOLEAN                PmicGlinkOk;
    BOOLEAN                PmicNotifyEnabled;
    BOOLEAN                PanNotifyEnabled;
    ULONG                  UcsiInitAttempts;
    BOOLEAN                UcsiReady;
    BOOLEAN                UcsiRefreshPending;
    ULONG                  UcsiFailStep;
    uke_u32                UcsiLastWrRc;
    ULONG                  DpAltModeNotifyCount;
    uke_u32                UcsiBufBytes;
    ULONG                  UcsiVersion;
    ULONG                  UcsiLastCci;
    ULONG                  UcsiConnStatus;
    ULONG                  UcsiRdo;
    ULONG                  UcsiCurrentCam;
    ULONG                  UcsiPartnerSvid0;
    ULONG                  UcsiPartnerMid0;
    ULONG                  UcsiPartnerSvid1;
    ULONG                  UcsiNotifyCount;
    ULONG                  UcsiErrors;
    PCALLBACK_OBJECT       DpAltModeCbObj;
    PCALLBACK_OBJECT       DpAltModeReqCbObj;
    PVOID                  DpAltModeReqReg;
    volatile LONG          LastDpAltModePacked;
    ULONG                  PanRxCount;
    ULONG                  PanAckCount;
    ULONG                  PanAnyRxCount;
    ULONG                  PanWriteRespCount;
    ULONG                  PanLastLen;
    ULONG                  PanLastOp;
    ULONG                  PanLastW3;
    ULONG                  PanLastW5;
    ULONG                  OtherOwnerRxCount;
    ULONG                  LastOtherOwner;
    uke_u32                LastAppliedThermalLevel;
    uke_u32                PrevUsbOnline;
    volatile LONG          PolicyChanged;
    uke_u32                ChargeSpeedMode;
    uke_u32                ChargeLimitPct;
    uke_u32                ChargeLimitPaused;
    uke_u32                LastAppliedNightChg;
    uke_u32                LastAppliedChgCtrlEn;
    uke_u32                LastPubUsbRealType;
    uke_u32                LastPubApdoMaxWatts;
    uke_u32                LastPubFastchgMode;
    uke_u32                LastPubPdVerified;
    uke_u32                LastPubSocPct;
    uke_u32                LastPubAdapterWatts;
    uke_u32                LastPubLimitPaused;
    UKE_PMIC_BATT_DATA     PmicData;
    /* Atomic v1 volatile dock snapshot + legacy compat change detection */
    uke_u64                PenDockSequence;
    uke_u32                LastPenValidMask;
    uke_u32                LastPenMacLo;
    uke_u32                LastPenMacHi;
    uke_u32                LastPenSoc;
    uke_u32                LastPenHall3;
    uke_u32                LastPenHall4;
    uke_u32                LastPenTxValidMask;
    uke_u32                LastPenTxState;
    uke_u8                 LastPenCharging;
} UKE_BATT_CTX, *PUKE_BATT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_BATT_CTX, UkeBattGetCtx);

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD UkeBattEvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE UkeBattEvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE UkeBattEvtReleaseHardware;
static EVT_WDF_DEVICE_D0_ENTRY UkeBattEvtD0Entry;
static EVT_WDF_DEVICE_D0_EXIT UkeBattEvtD0Exit;
static EVT_WDF_TIMER UkeBattEvtPollTimer;
static EVT_WDF_WORKITEM UkeBattEvtPollWorkItem;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL UkeBattEvtIoDeviceControl;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS UkeBattEvtWdmDeviceControl;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS UkeBattEvtWdmSystemControl;

static BCLASS_QUERY_TAG_CALLBACK UkeBattQueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK UkeBattQueryInformation;
static BCLASS_SET_INFORMATION_CALLBACK UkeBattSetInformation;
static BCLASS_QUERY_STATUS_CALLBACK UkeBattQueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK UkeBattSetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK UkeBattDisableStatusNotify;

static WMI_QUERY_REGINFO_CALLBACK UkeBattQueryWmiRegInfo;
static WMI_QUERY_DATABLOCK_CALLBACK UkeBattQueryWmiDataBlock;

static NTSTATUS UkeBattOpenServiceKey(
    _In_ const UKE_BATT_CTX *Ctx, _In_ ACCESS_MASK Access, _Out_ PHANDLE Key)
{
    UNICODE_STRING path = Ctx->ServicePath;
    OBJECT_ATTRIBUTES attrs;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || path.Length == 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    InitializeObjectAttributes(&attrs, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    return ZwOpenKey(Key, Access, &attrs);
}

typedef struct _UKE_BATT_PARAM_ENTRY {
    PCWSTR Name;
    ULONG  Value;
} UKE_BATT_PARAM_ENTRY;

static ULONG UkeBattSnapshotCapacity(_In_ const UKE_BATT_SNAPSHOT *Snapshot);

static VOID UkeBattPublishTelemetry(_In_ const UKE_BATT_CTX *Ctx, _In_ BOOLEAN Full)
{
    ULONG speedMode, limitPct;
    UKE_BATT_SNAPSHOT snapshot;
    ULONG capacity;
    UKE_SOC_SOURCE source;

    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    speedMode = Ctx->ChargeSpeedMode;
    limitPct = Ctx->ChargeLimitPct;
    snapshot = Ctx->Snapshot;
    WdfWaitLockRelease(Ctx->DataLock);
    capacity = UkeBattSnapshotCapacity(&snapshot);
    source = capacity == BATTERY_UNKNOWN_CAPACITY ? UKE_SOC_NONE : snapshot.SocSource;
    const UKE_BATT_PARAM_ENTRY socEntries[] = {
        { L"SocSource",          (ULONG)source },
        { L"SocAgeMs",           source == UKE_SOC_NONE ? UKE_SOC_AGE_UNKNOWN : Ctx->SocAgeMs },
        { L"GlinkCapacityAgeMs", UkePmicCapacityAgeMs(&Ctx->SocCache, KeQueryInterruptTime() / 10000ULL) },
        { L"GlinkGen",           (ULONG)Ctx->SocCache.GlinkGen },
        { L"CapFreshCount",      Ctx->SocCache.CapFreshCount },
        { L"CapMissCount",       Ctx->SocCache.CapMissCount },
        { L"CapacityMissStreak", Ctx->SocCache.CapacityMissStreak },
        { L"LastRawCap",         (ULONG)Ctx->SocCache.LastRawCap },
        { L"FgKickCount",        Ctx->FgKickCount },
        { L"LastAppliedFbBlank", Ctx->LastAppliedFbBlank },
        { L"PmicXmBattTempDeciC", (ULONG)Ctx->LastXmBattTempDeciC },
        { L"LastGlinkRoundMs",   Ctx->LastGlinkRoundMs },
        { L"GlinkSendFails",     Ctx->GlinkSendFails },
        { L"GlinkRecvTimeouts",  Ctx->GlinkRecvTimeouts },
        { L"GlinkDisconnectCount", Ctx->GlinkDisconnectCount },
        { L"GlinkProbeDelayMs",  Ctx->GlinkBackoff.DelayMs },
        { L"NotifyRxCount",      Ctx->NotifyRxCount },
        { L"PollCount",          Ctx->Diag.PollCount },
        { L"SocPercent",         snapshot.Diag.SocPercent },
        { L"SocCentiPct",        Ctx->ReportedSocCentiPct },
        { L"FineCapacityActive", Ctx->FineCapacityActive ? 1U : 0U },
        { L"PmicValidMask",      Ctx->PmicData.ValidMask },
        { L"PmicSocPct",         Ctx->PmicData.SocPercent },
        { L"PmicSocCentiPct",    Ctx->PmicData.SocCentiPct },
        { L"PmicSocDecimal",     Ctx->PmicData.SocDecimal },
        { L"FullCapacityMwh",    Ctx->LearnedFullMwh != 0U ? Ctx->LearnedFullMwh : UKE_BATT_FULL_CAP_MWH },
        { L"BatteryTag",         Ctx->BatteryTag },
        { L"CapacityMwh",        capacity },
        { L"PowerState",         snapshot.Diag.PowerState },
        { L"RateMw",             (ULONG)snapshot.Diag.RateMw }
    };
    const UKE_BATT_PARAM_ENTRY entries[] = {
        { L"DiagStep",      Ctx->DiagStep },
        { L"BclApid",       Ctx->Diag.BclApid },
        { L"BclOwner",      Ctx->Diag.BclOwner },
        { L"DigMajor",      Ctx->Diag.DigMajor },
        { L"DigMinor",      Ctx->Diag.DigMinor },
        { L"Subtype",       Ctx->Diag.Subtype },
        { L"Param1",        Ctx->Diag.Param1 },
        { L"Param2",        Ctx->Diag.Param2 },
        { L"RawVbat",       Ctx->Diag.RawVbat },
        { L"RawIbat",       (ULONG)Ctx->Diag.RawIbat },
        { L"VbatMv",        Ctx->Diag.VbatMv },
        { L"IbatMa",        (ULONG)Ctx->Diag.IbatMa },
        { L"OcvMv",         Ctx->Diag.OcvMv },
        { L"ReadErrors",    Ctx->Diag.ReadErrors },
        { L"BattcReady",    Ctx->Diag.BattcReady },
        { L"WmiRegistered", Ctx->Diag.WmiRegistered },
        { L"TypecSnkSts",      Ctx->Diag.TypecSnkSts },
        { L"TypecMiscSts",     Ctx->Diag.TypecMiscSts },
        { L"UsbinRtSts",       Ctx->Diag.UsbinRtSts },
        { L"ChgrSts1",         Ctx->Diag.ChgrSts1 },
        { L"UsbPresent",       Ctx->Diag.UsbPresent },
        { L"PmicGlinkOk",        Ctx->PmicGlinkOk ? 1U : 0U },
        { L"PmicNotifyEnabled",  Ctx->PmicNotifyEnabled ? 1U : 0U },
        { L"PanNotifyEnabled",   Ctx->PanNotifyEnabled ? 1U : 0U },
        { L"PanRxCount",         Ctx->PanRxCount },
        { L"PanAckCount",        Ctx->PanAckCount },
        { L"PanWriteRespCount",  Ctx->PanWriteRespCount },
        { L"PanAnyRxCount",      Ctx->PanAnyRxCount },
        { L"PanLastLen",         Ctx->PanLastLen },
        { L"PanLastOp",          Ctx->PanLastOp },
        { L"PanLastW3",          Ctx->PanLastW3 },
        { L"PanLastW5",          Ctx->PanLastW5 },
        { L"OtherOwnerRxCount",  Ctx->OtherOwnerRxCount },
        { L"LastOtherOwner",     Ctx->LastOtherOwner },
        { L"LastDpAltModePacked",(ULONG)InterlockedCompareExchange((volatile LONG *)&Ctx->LastDpAltModePacked, 0L, 0L) },
        { L"DpAltModeCbReady",   (Ctx->DpAltModeCbObj != NULL) ? 1U : 0U },
        { L"DpAltModeNotifyCount", Ctx->DpAltModeNotifyCount },
        { L"UcsiReady",          Ctx->UcsiReady ? 1U : 0U },
        { L"UcsiInitAttempts",   Ctx->UcsiInitAttempts },
        { L"UcsiFailStep",       Ctx->UcsiFailStep },
        { L"UcsiLastWrRc",       Ctx->UcsiLastWrRc },
        { L"UcsiBufBytes",       Ctx->UcsiBufBytes },
        { L"UcsiVersion",        Ctx->UcsiVersion },
        { L"UcsiLastCci",        Ctx->UcsiLastCci },
        { L"UcsiConnStatus",     Ctx->UcsiConnStatus },
        { L"UcsiRdo",            Ctx->UcsiRdo },
        { L"UcsiCurrentCam",     Ctx->UcsiCurrentCam },
        { L"UcsiPartnerSvid0",   Ctx->UcsiPartnerSvid0 },
        { L"UcsiPartnerMid0",    Ctx->UcsiPartnerMid0 },
        { L"UcsiPartnerSvid1",   Ctx->UcsiPartnerSvid1 },
        { L"UcsiNotifyCount",    Ctx->UcsiNotifyCount },
        { L"UcsiErrors",         Ctx->UcsiErrors },
        { L"PmicSocDecimalRate", Ctx->PmicData.SocDecimalRate },
        { L"PmicShutdownDelay",  Ctx->PmicData.ShutdownDelay },
        { L"PmicCcOrientation",  Ctx->PmicData.CcOrientation },
        { L"PmicAdapterSvid",    Ctx->PmicData.AdapterSvid },
        { L"PmicAdapterId",      Ctx->PmicData.AdapterId },
        { L"PmicCurrentState",   Ctx->PmicData.CurrentState },
        { L"PmicNightCharging",  Ctx->PmicData.NightCharging },
        { L"PmicInputSuspend",   Ctx->PmicData.InputSuspend },
        { L"PmicChargeControlEn",Ctx->PmicData.ChargeControlEn },
        { L"PmicXmRealType",     Ctx->PmicData.XmRealType },
        { L"PmicExtValidMask",   Ctx->PmicData.ExtValidMask },
        { L"ChargeSpeedMode",    speedMode },
        { L"ChargeLimitPct",     limitPct },
        { L"ChargeLimitPaused",  Ctx->ChargeLimitPaused },
        { L"PmicFg1Rsoc",        Ctx->PmicData.Fg1RsocCentiPct },
        { L"PmicSohPct",         Ctx->PmicData.SohPercent },
        { L"PmicOcvMv",          Ctx->PmicData.OcvMv },
        { L"PmicTempCentiC",     (ULONG)Ctx->PmicData.TempCentiC },
        { L"PmicCycles",         Ctx->PmicData.Cycles },
        { L"PmicDesignMah",      Ctx->PmicData.DesignMah },
        { L"PmicFullMah",        Ctx->PmicData.FullMah },
        { L"PmicChargeMah",      Ctx->PmicData.ChargeMah },
        { L"PmicChargeType",     Ctx->PmicData.ChargeType },
        { L"PmicTimeToEmpty",    (ULONG)Ctx->PmicData.TimeToEmptySec },
        { L"PmicTimeToFull",     (ULONG)Ctx->PmicData.TimeToFullSec },
        { L"PmicThermalLevel",   Ctx->PmicData.ThermalLevel },
        { L"PmicChgCtrlLimMa",   Ctx->PmicData.ChgCtrlLimMa },
        { L"PmicAdapterMv",      Ctx->PmicData.AdapterMv },
        { L"PmicAdapterMa",      Ctx->PmicData.AdapterMa },
        { L"PmicAdapterMaxMv",   Ctx->PmicData.AdapterMaxMv },
        { L"PmicAdapterMaxMa",   Ctx->PmicData.AdapterMaxMa },
        { L"PmicInputLimitMa",   Ctx->PmicData.InputLimitMa },
        { L"PmicUsbInputMw",     UkePmicGetAdapterInputMw(&Ctx->PmicData) },
        { L"PmicAdapterWatts",   Ctx->PmicData.AdapterWatts },
        { L"PmicUsbType",        Ctx->PmicData.UsbType },
        { L"PmicUsbRealType",    Ctx->PmicData.UsbRealType },
        { L"PmicFastchgMode",    Ctx->PmicData.FastchgMode },
        { L"PmicFastchgActive",  UkePmicIsFastChargeActive(&Ctx->PmicData) },
        { L"PmicApdoMaxWatts",   Ctx->PmicData.ApdoMaxWatts },
        { L"PmicPdVerified",     Ctx->PmicData.PdVerified },
        { L"PmicFg1Fastcharge",  Ctx->PmicData.Fg1Fastcharge },
        { L"PmicPdo2",           Ctx->PmicData.Pdo2 },
        { L"PmicChargePumpValidMask", Ctx->PmicData.ChargePumpValidMask },
        { L"PmicChargePumpMode", Ctx->PmicData.ChargePumpMode },
        { L"PmicChargePumpMainCurrentRaw", Ctx->PmicData.ChargePumpMainCurrentRaw },
        { L"PmicChargePumpSlaveCurrentRaw", Ctx->PmicData.ChargePumpSlaveCurrentRaw },
        { L"PmicChargePumpBusVoltageRaw", Ctx->PmicData.ChargePumpBusVoltageRaw }
    };
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING paramsSubkey, uVal;
    ULONG i;

    if (!NT_SUCCESS(UkeBattOpenServiceKey(Ctx, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &svcKey))) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        ULONGLONG freshMs = Ctx->SocCache.LastFreshCapacityMs;
        ULONG count = ARRAYSIZE(socEntries) + (Full ? ARRAYSIZE(entries) : 0U);

        RtlInitUnicodeString(&uVal, L"LastFreshCapacityMs");
        (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_QWORD, &freshMs, (ULONG)sizeof(freshMs));
        for (i = 0U; i < count; ++i) {
            const UKE_BATT_PARAM_ENTRY *entry = i < ARRAYSIZE(socEntries) ?
                &socEntries[i] : &entries[i - ARRAYSIZE(socEntries)];
            ULONG value = entry->Value;
            RtlInitUnicodeString(&uVal, entry->Name);
            (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_DWORD, &value, (ULONG)sizeof(value));
        }
        if (!Full) {
            ZwClose(paramsKey);
            ZwClose(svcKey);
            return;
        }
        /* Advertise atomic v1 volatile dock publisher and keep legacy compat keys. */
        {
            const UKE_PMIC_BATT_DATA *pen = &Ctx->PmicData;
            ULONG pubVer = UKE_PEN_DOCK_PUBLISHER_VERSION;
            struct {
                PCWSTR Name;
                ULONG  Present;
                ULONG  Value;
            } penDwords[] = {
                { L"PenMacLo",      (pen->PenValidMask & UKE_PEN_VALID_MAC_LO) ? 1U : 0U, pen->PenMacLo },
                { L"PenMacHi",      (pen->PenValidMask & UKE_PEN_VALID_MAC_HI) ? 1U : 0U, pen->PenMacHi },
                { L"PenSoc",        (pen->PenValidMask & UKE_PEN_VALID_SOC) ? 1U : 0U,    pen->PenSoc },
                { L"PenHall3",      (pen->PenValidMask & UKE_PEN_VALID_HALL3) ? 1U : 0U,  pen->PenHall3 },
                { L"PenHall4",      (pen->PenValidMask & UKE_PEN_VALID_HALL4) ? 1U : 0U,  pen->PenHall4 },
                { L"PenPropsValid", 1U,                                                   pen->PenValidMask },
                { L"PenCharging",   1U,                                                   (ULONG)pen->PenCharging },
                { L"PenTxState",    (pen->PenTxValidMask & UKE_PEN_VALID_TX_STATE) ? 1U : 0U, pen->PenTxState },
                { L"PenTxVoltage",  (pen->PenTxValidMask & UKE_PEN_VALID_TX_VOLTAGE) ? 1U : 0U, pen->PenTxVoltage },
                { L"PenTxCurrent",  (pen->PenTxValidMask & UKE_PEN_VALID_TX_CURRENT) ? 1U : 0U, (ULONG)pen->PenTxCurrent }
            };
            uke_u64 penMac = 0ULL;
            uke_wchar macText[18];
            int macLen = 0;
            ULONG k;

            RtlInitUnicodeString(&uVal, L"PenDockPublisherVersion");
            (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_DWORD, &pubVer, (ULONG)sizeof(pubVer));

            for (k = 0U; k < ARRAYSIZE(penDwords); ++k) {
                RtlInitUnicodeString(&uVal, penDwords[k].Name);
                if (penDwords[k].Present != 0U) {
                    ULONG val = penDwords[k].Value;
                    (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_DWORD, &val, (ULONG)sizeof(val));
                } else {
                    (void)ZwDeleteValueKey(paramsKey, &uVal);
                }
            }

            RtlInitUnicodeString(&uVal, L"PenMac");
            if (UkePmicGetPenMac(pen, &penMac) != 0) {
                macLen = UkePmicFormatPenMac(penMac, macText);
            }
            if (macLen > 0) {
                (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_SZ, macText,
                                    (ULONG)((macLen + 1) * (int)sizeof(uke_wchar)));
            } else {
                (void)ZwDeleteValueKey(paramsKey, &uVal);
            }
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeBattPublishPenDockSnapshot(
    _In_ const UKE_BATT_CTX *Ctx,
    _In_ const UKE_PEN_DOCK_SNAPSHOT *Snapshot,
    _In_opt_ const UKE_PMIC_BATT_DATA *PenData
)
{
    OBJECT_ATTRIBUTES oaParams, oaLive;
    HANDLE svcKey = NULL, paramsKey = NULL, liveKey = NULL;
    UNICODE_STRING paramsSubkey, liveSubkey, uVal;
    ULONG pubVer = UKE_PEN_DOCK_PUBLISHER_VERSION;

    if (Snapshot == NULL || !NT_SUCCESS(UkeBattOpenServiceKey(Ctx, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &svcKey))) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwCreateKey(&paramsKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&uVal, L"PenDockPublisherVersion");
        (void)ZwSetValueKey(paramsKey, &uVal, 0, REG_DWORD, &pubVer, (ULONG)sizeof(pubVer));

        RtlInitUnicodeString(&liveSubkey, L"PenDockLive");
        InitializeObjectAttributes(&oaLive, &liveSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
        if (NT_SUCCESS(ZwCreateKey(&liveKey, KEY_SET_VALUE, &oaLive, 0, NULL, REG_OPTION_VOLATILE, NULL))) {
            ULONG chg = (PenData != NULL) ? (ULONG)PenData->PenCharging : 0UL;
            ULONG txSt = (PenData != NULL && (PenData->PenTxValidMask & UKE_PEN_VALID_TX_STATE) != 0U) ? PenData->PenTxState : 0UL;
            ULONG txV = (PenData != NULL && (PenData->PenTxValidMask & UKE_PEN_VALID_TX_VOLTAGE) != 0U) ? PenData->PenTxVoltage : 0UL;
            ULONG txI = (PenData != NULL && (PenData->PenTxValidMask & UKE_PEN_VALID_TX_CURRENT) != 0U) ? (ULONG)PenData->PenTxCurrent : 0UL;

            RtlInitUnicodeString(&uVal, L"PenDockSnapshot");
            (void)ZwSetValueKey(liveKey, &uVal, 0, REG_BINARY, (PVOID)Snapshot, (ULONG)sizeof(*Snapshot));
            RtlInitUnicodeString(&uVal, L"PenCharging");
            (void)ZwSetValueKey(liveKey, &uVal, 0, REG_DWORD, &chg, (ULONG)sizeof(chg));
            RtlInitUnicodeString(&uVal, L"PenTxState");
            (void)ZwSetValueKey(liveKey, &uVal, 0, REG_DWORD, &txSt, (ULONG)sizeof(txSt));
            RtlInitUnicodeString(&uVal, L"PenTxVoltage");
            (void)ZwSetValueKey(liveKey, &uVal, 0, REG_DWORD, &txV, (ULONG)sizeof(txV));
            RtlInitUnicodeString(&uVal, L"PenTxCurrent");
            (void)ZwSetValueKey(liveKey, &uVal, 0, REG_DWORD, &txI, (ULONG)sizeof(txI));
            RtlInitUnicodeString(&uVal, L"PenPlaceErr");
            if (PenData != NULL && PenData->PenPlaceErrValid != 0U) {
                ULONG rawPlaceErr = (ULONG)PenData->PenPlaceErr;
                (void)ZwSetValueKey(liveKey, &uVal, 0, REG_DWORD, &rawPlaceErr, (ULONG)sizeof(rawPlaceErr));
            } else {
                (void)ZwDeleteValueKey(liveKey, &uVal);
            }
            ZwClose(liveKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeBattLoadPolicy(_Inout_ UKE_BATT_CTX *Ctx)
{
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING paramsSubkey, uVal;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG retLen = 0U;

    Ctx->ChargeSpeedMode = UKE_CHG_SPEED_OEM;
    Ctx->ChargeLimitPct = 0U;
    if (!NT_SUCCESS(UkeBattOpenServiceKey(Ctx, KEY_READ, &svcKey))) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwOpenKey(&paramsKey, KEY_READ, &oaParams))) {
        KEY_VALUE_PARTIAL_INFORMATION *kv = (KEY_VALUE_PARTIAL_INFORMATION *)buf;
        RtlInitUnicodeString(&uVal, L"ChargeSpeedMode");
        if (NT_SUCCESS(ZwQueryValueKey(paramsKey, &uVal, KeyValuePartialInformation, kv, sizeof(buf), &retLen)) &&
            kv->Type == REG_DWORD && kv->DataLength == sizeof(ULONG)) {
            ULONG v = *(ULONG *)kv->Data;
            if (v <= UKE_CHG_SPEED_TURBO) {
                Ctx->ChargeSpeedMode = v;
            }
        }
        RtlInitUnicodeString(&uVal, L"ChargeLimitPct");
        if (NT_SUCCESS(ZwQueryValueKey(paramsKey, &uVal, KeyValuePartialInformation, kv, sizeof(buf), &retLen)) &&
            kv->Type == REG_DWORD && kv->DataLength == sizeof(ULONG)) {
            ULONG v = *(ULONG *)kv->Data;
            if (v == 0U || (v >= 60U && v <= 95U)) {
                Ctx->ChargeLimitPct = v;
            }
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static NTSTATUS UkeBattReadPeriphRegBytes(
    _In_ const UKE_BATT_CTX *Ctx,
    _In_ uke_u8 PeriphId,
    _In_ uke_u8 RegOff,
    _Out_writes_bytes_(Len) uke_u8 *OutBuf,
    _In_ ULONG Len
)
{
    if (!Ctx->HasSpmiIf || Ctx->SpmiIf.ReadBytes == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    return Ctx->SpmiIf.ReadBytes(
        Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_BCL_SID,
        PeriphId,
        RegOff,
        OutBuf,
        Len
    );
}

static NTSTATUS UkeBattReadRegBytes(
    _In_ const UKE_BATT_CTX *Ctx,
    _In_ uke_u8 RegOff,
    _Out_writes_bytes_(Len) uke_u8 *OutBuf,
    _In_ ULONG Len
)
{
    return UkeBattReadPeriphRegBytes(Ctx, UKE_BCL_PERIPH, RegOff, OutBuf, Len);
}

static ULONGLONG UkeBattNowMs(VOID)
{
    return KeQueryInterruptTime() / 10000ULL;
}

static ULONG UkeBattMsRemaining(_In_ ULONGLONG DeadlineMs)
{
    ULONGLONG now = UkeBattNowMs();
    return now < DeadlineMs ? (ULONG)(DeadlineMs - now) : 0U;
}

static VOID UkeBattQueuePoll(_Inout_ UKE_BATT_CTX *Ctx)
{
    KIRQL irql;

    KeAcquireSpinLock(&Ctx->PollLock, &irql);
    if (Ctx->PollingActive) {
        if (Ctx->PollWorkQueued) {
            Ctx->PollWorkPending = TRUE;
        } else {
            Ctx->PollWorkQueued = TRUE;
            WdfWorkItemEnqueue(Ctx->PollWorkItem);
        }
    }
    KeReleaseSpinLock(&Ctx->PollLock, irql);
}

static NTSTATUS UkeBattDisplayChanged(LPCGUID Guid, PVOID Value, ULONG Length, PVOID Context)
{
    PUKE_BATT_CTX ctx = Context;

    UNREFERENCED_PARAMETER(Guid);
    if (Value == NULL || Length < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    InterlockedExchange(&ctx->DisplayOff, *(const ULONG *)Value == 0U);
    UkeBattQueuePoll(ctx);
    return STATUS_SUCCESS;
}

static VOID UkeBattPmicNotification(PVOID Context, PVOID Argument1, PVOID Argument2)
{
    PUKE_BATT_CTX ctx = Context;
    UNREFERENCED_PARAMETER(Argument2);

    if ((ULONG_PTR)Argument1 == UKE_PMIC_GLINK_OWNER_BATTMGR) {
        InterlockedExchange(&ctx->PmicNotifyObserved, 1);
    }
    InterlockedExchange(&ctx->PmicRxPending, 1);
    UkeBattQueuePoll(ctx);
}

static VOID UkeBattResetGlink(_Inout_ UKE_BATT_CTX *Ctx)
{
    UkePmicAdvanceGlinkGen(&Ctx->SocCache);
    RtlZeroMemory(&Ctx->CoreData, sizeof(Ctx->CoreData));
    RtlZeroMemory(&Ctx->PmicData, sizeof(Ctx->PmicData));
    Ctx->HasPrevFineSoc = FALSE;
    Ctx->FineCapacityActive = FALSE;
    Ctx->LastFgKickMs = 0ULL;
    Ctx->LastAppliedFbBlank = 0xFFFFFFFFU;
    if (Ctx->SocSource != UKE_SOC_SPMI_FALLBACK) {
        Ctx->SocSource = UKE_SOC_NONE;
        Ctx->SocAgeMs = UKE_SOC_AGE_UNKNOWN;
    }
    Ctx->PmicGlinkOk = FALSE;
    Ctx->CoreRefreshPending = FALSE;
    Ctx->PmicNotifyEnabled = FALSE;
    InterlockedExchange(&Ctx->PmicNotifyObserved, 0);
    Ctx->PanNotifyEnabled = FALSE;
    Ctx->PanPendingCount = 0U;
    Ctx->PanPendingHead = 0U;
    Ctx->UcsiInitAttempts = 0U;
    Ctx->UcsiReady = FALSE;
    Ctx->UcsiRefreshPending = FALSE;
    Ctx->UcsiFailStep = 0U;
    Ctx->UcsiLastWrRc = 0U;
    Ctx->UcsiBufBytes = 0U;
    Ctx->UcsiVersion = 0U;
    Ctx->UcsiLastCci = 0U;
    Ctx->UcsiConnStatus = 0U;
    Ctx->UcsiRdo = 0U;
    Ctx->UcsiCurrentCam = 0xFFU;
    Ctx->UcsiPartnerSvid0 = 0U;
    Ctx->UcsiPartnerMid0 = 0U;
    Ctx->UcsiPartnerSvid1 = 0U;
    Ctx->LastAppliedThermalLevel = 0xFFFFFFFFU;
    Ctx->PrevUsbOnline = 0U;
    Ctx->LastAppliedNightChg = 0U;
    Ctx->LastAppliedChgCtrlEn = 1U;
    Ctx->NextExtProperty = 0U;
    InterlockedExchange(&Ctx->LastDpAltModePacked, 0L);
}

static VOID UkeBattInvalidateGlinkSnapshotLocked(_Inout_ UKE_BATT_CTX *Ctx)
{
    if (Ctx->Snapshot.SocSource == UKE_SOC_GLINK_FRESH || Ctx->Snapshot.SocSource == UKE_SOC_GLINK_CACHED) {
        if (Ctx->Snapshot.Diag.CapacityMwh != BATTERY_UNKNOWN_CAPACITY) {
            /* Preserve last known valid capacity across D0Exit / ADSP reconnect so
             * Windows Standby Battery Budget never sees a false 0xFFFFFFFF jump. */
            Ctx->Snapshot.SocSource = UKE_SOC_SPMI_FALLBACK;
        } else {
            Ctx->Snapshot.SocSource = UKE_SOC_NONE;
            Ctx->Snapshot.Diag.CapacityMwh = BATTERY_UNKNOWN_CAPACITY;
        }
    }
    Ctx->Snapshot.TempValid = 0U;
    Ctx->Snapshot.Cycles = UKE_BATT_CYCLE_COUNT;
    Ctx->Snapshot.TimeToEmptySec = 0;
}

static NTSTATUS UkeBattAdspTargetChangeCb(
    _In_ PVOID NotificationStructure,
    _In_opt_ PVOID Context
)
{
    PTARGET_DEVICE_REMOVAL_NOTIFICATION notif = (PTARGET_DEVICE_REMOVAL_NOTIFICATION)NotificationStructure;
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;

    if (ctx != NULL && notif != NULL &&
        (IsEqualGUID(&notif->Event, &GUID_TARGET_DEVICE_QUERY_REMOVE) ||
         IsEqualGUID(&notif->Event, &GUID_TARGET_DEVICE_REMOVE_COMPLETE))) {
        PFILE_OBJECT fileObj;

        WdfWaitLockAcquire(ctx->DataLock, NULL);
        KeSetEvent(&ctx->AdspRemoveEvent, IO_NO_INCREMENT, FALSE);
        fileObj = ctx->AdspFileObj;
        ctx->AdspFileObj = NULL;
        UkeBattInvalidateGlinkSnapshotLocked(ctx);
        WdfWaitLockRelease(ctx->DataLock);
        /* Release the open for query-remove. The worker still owns a device reference. */
        if (fileObj != NULL) {
            ObDereferenceObject(fileObj);
        }
        UkeBattQueuePoll(ctx);
        UKE_TRACE_LIFECYCLE(g_UkeBattTrace, "AdspTargetRemove", STATUS_SUCCESS, 0U);
    }
    return STATUS_SUCCESS;
}

static VOID UkeBattCloseAdspTarget(_Inout_ UKE_BATT_CTX *Ctx)
{
    PFILE_OBJECT fileObj;

    if (Ctx->AdspDevObj == NULL) {
        return;
    }
    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    fileObj = Ctx->AdspFileObj;
    Ctx->AdspFileObj = NULL;
    UkeBattInvalidateGlinkSnapshotLocked(Ctx);
    WdfWaitLockRelease(Ctx->DataLock);

    if (Ctx->AdspPnpNotify != NULL) {
        (void)IoUnregisterPlugPlayNotificationEx(Ctx->AdspPnpNotify);
        Ctx->AdspPnpNotify = NULL;
    }
    if (fileObj != NULL) {
        ObDereferenceObject(fileObj);
    }
    ObDereferenceObject(Ctx->AdspDevObj);
    Ctx->AdspDevObj = NULL;
    UkeBattResetGlink(Ctx);
    RtlZeroMemory(&Ctx->GlinkBackoff, sizeof(Ctx->GlinkBackoff));
}

static BOOLEAN UkeBattEnsureAdspOpen(_Inout_ UKE_BATT_CTX *Ctx)
{
    UNICODE_STRING sym;
    PFILE_OBJECT fileObj;
    PDEVICE_OBJECT devObj;
    NTSTATUS st;

    if (KeReadStateEvent(&Ctx->StopEvent) != 0) {
        return FALSE;
    }
    if (Ctx->AdspDevObj != NULL) {
        return TRUE;
    }
    RtlInitUnicodeString(&sym, UKE_ADSP_SYMLINK_NAME_W);
    st = IoGetDeviceObjectPointer(&sym, FILE_ALL_ACCESS, &fileObj, &devObj);
    if (!NT_SUCCESS(st)) {
        return FALSE;
    }

    ObReferenceObject(devObj);
    ObReferenceObject(fileObj); /* Keep registration's argument live through its return. */
    Ctx->AdspDevObj = devObj;
    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    KeClearEvent(&Ctx->AdspRemoveEvent);
    Ctx->AdspFileObj = fileObj;
    WdfWaitLockRelease(Ctx->DataLock);
    st = IoRegisterPlugPlayNotification(
        EventCategoryTargetDeviceChange, 0U, fileObj,
        WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(Ctx->Device)),
        UkeBattAdspTargetChangeCb, Ctx, &Ctx->AdspPnpNotify);
    ObDereferenceObject(fileObj);
    if (!NT_SUCCESS(st)) {
        UkeBattCloseAdspTarget(Ctx);
        return FALSE;
    }
    UkeBattResetGlink(Ctx);
    return KeReadStateEvent(&Ctx->AdspRemoveEvent) == 0;
}

static BOOLEAN UkeBattHasAdspTarget(_In_ UKE_BATT_CTX *Ctx)
{
    return Ctx->AdspDevObj != NULL && KeReadStateEvent(&Ctx->StopEvent) == 0 &&
        KeReadStateEvent(&Ctx->AdspRemoveEvent) == 0;
}

static BOOLEAN UkeBattCanUseAdsp(_In_ UKE_BATT_CTX *Ctx)
{
    return Ctx->GlinkBackoff.ProbeAfterMs == 0U && UkeBattHasAdspTarget(Ctx);
}

static VOID UkeBattAdspBackoff(_Inout_ UKE_BATT_CTX *Ctx)
{
    if (Ctx->GlinkBackoff.ProbeAfterMs == 0U) {
        ++Ctx->GlinkDisconnectCount;
        UkeBattResetGlink(Ctx);
        WdfWaitLockAcquire(Ctx->DataLock, NULL);
        UkeBattInvalidateGlinkSnapshotLocked(Ctx);
        WdfWaitLockRelease(Ctx->DataLock);
    }
    UkePmicDelayNextProbe(&Ctx->GlinkBackoff, UkeBattNowMs());
}

static NTSTATUS UkeBattAdspIoCompletion(_In_ PDEVICE_OBJECT Device, _In_ PIRP Irp, _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS UkeBattCallAdspIoctlBounded(
    _Inout_ UKE_BATT_CTX *Ctx,
    _In_ ULONG IoControlCode,
    _In_ ULONG InLen,
    _In_ ULONG OutLen,
    _In_ ULONG TimeoutMs
)
{
    KEVENT completed;
    PVOID events[3] = { &completed, &Ctx->StopEvent, &Ctx->AdspRemoveEvent };
    LARGE_INTEGER waitTo;
    PIRP irp;
    ULONGLONG deadline = UkeBattNowMs() + TimeoutMs;
    PIO_STACK_LOCATION stack;
    NTSTATUS st;

    if (!UkeBattHasAdspTarget(Ctx) ||
        (IoControlCode != IOCTL_UKE_ADSP_GET_STATUS && !UkeBattCanUseAdsp(Ctx))) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (TimeoutMs == 0U) {
        return STATUS_IO_TIMEOUT;
    }

    /* All three ADSP IOCTLs use METHOD_BUFFERED. Keep an owned IRP until completion,
       including when completion races IoCancelIrp on stop, target removal or timeout. */
    irp = IoAllocateIrp(Ctx->AdspDevObj->StackSize, FALSE);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KeInitializeEvent(&completed, NotificationEvent, FALSE);
    irp->RequestorMode = KernelMode;
    irp->AssociatedIrp.SystemBuffer = &Ctx->WireMessage;
    irp->Flags = IRP_BUFFERED_IO;
    irp->Tail.Overlay.Thread = PsGetCurrentThread();
    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_DEVICE_CONTROL;
    stack->Parameters.DeviceIoControl.IoControlCode = IoControlCode;
    stack->Parameters.DeviceIoControl.InputBufferLength = InLen;
    stack->Parameters.DeviceIoControl.OutputBufferLength = OutLen;
    IoSetCompletionRoutine(irp, UkeBattAdspIoCompletion, &completed, TRUE, TRUE, TRUE);

    (void)IoCallDriver(Ctx->AdspDevObj, irp);
    waitTo.QuadPart = -((LONGLONG)UkeBattMsRemaining(deadline) * 10000LL);
    st = KeWaitForMultipleObjects(ARRAYSIZE(events), events, WaitAny, Executive, KernelMode, FALSE, &waitTo, NULL);
    if (st == STATUS_WAIT_0) {
        st = irp->IoStatus.Status;
        if (!UkeBattHasAdspTarget(Ctx)) {
            st = STATUS_CANCELLED;
        }
        if (NT_SUCCESS(st) && irp->IoStatus.Information != OutLen) {
            st = STATUS_DEVICE_PROTOCOL_ERROR;
        }
    } else {
        (void)IoCancelIrp(irp);
        (void)KeWaitForSingleObject(&completed, Executive, KernelMode, FALSE, NULL);
        st = st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_CANCELLED;
    }
    IoFreeIrp(irp);
    if (IoControlCode == IOCTL_UKE_ADSP_GLINK_SEND && !NT_SUCCESS(st)) {
        ++Ctx->GlinkSendFails;
    } else if (IoControlCode == IOCTL_UKE_ADSP_GLINK_RECV && st == STATUS_IO_TIMEOUT) {
        ++Ctx->GlinkRecvTimeouts;
    }
    if (IoControlCode != IOCTL_UKE_ADSP_GET_STATUS &&
        (st == STATUS_DEVICE_NOT_CONNECTED || st == STATUS_IO_DEVICE_ERROR)) {
        UkeBattAdspBackoff(Ctx);
    }
    return st;
}

static VOID UkeBattProbeAdsp(_Inout_ UKE_BATT_CTX *Ctx, _In_ ULONG TimeoutMs)
{
    NTSTATUS st = UkeBattCallAdspIoctlBounded(Ctx, IOCTL_UKE_ADSP_GET_STATUS, 0U,
                                              sizeof(UKE_ADSP_STATUS), TimeoutMs);

    if (NT_SUCCESS(st)) {
        const UKE_ADSP_STATUS *status = (const UKE_ADSP_STATUS *)&Ctx->WireMessage;
        /* Older ADSP builds can retain the PMIC channel bit after SMP2P FATAL. */
        if (status->LastError != 0x4001U && (status->ChannelUpMask & (1U << UKE_ADSP_CH_PMIC_RTR)) != 0U) {
            RtlZeroMemory(&Ctx->GlinkBackoff, sizeof(Ctx->GlinkBackoff));
            return;
        }
    }
    if (NT_SUCCESS(st) || st == STATUS_DEVICE_NOT_CONNECTED || st == STATUS_IO_DEVICE_ERROR ||
        Ctx->GlinkBackoff.ProbeAfterMs != 0U) {
        UkeBattAdspBackoff(Ctx);
    }
}

static VOID UkeBattDpAltModeReqCb(
    _In_opt_ PVOID CallbackContext,
    _In_opt_ PVOID Argument1,
    _In_opt_ PVOID Argument2
)
{
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)CallbackContext;
    UNREFERENCED_PARAMETER(Argument2);
    if (ctx == NULL) {
        return;
    }
    if ((ULONG)(ULONG_PTR)Argument1 == UKE_DP_ALTMODE_REQ_RESYNC) {
        LONG packed = InterlockedCompareExchange(&ctx->LastDpAltModePacked, 0L, 0L);
        if (packed != 0L && ctx->DpAltModeCbObj != NULL &&
            KeReadStateEvent(&ctx->StopEvent) == 0 && KeReadStateEvent(&ctx->AdspRemoveEvent) == 0) {
            (void)InterlockedIncrement((volatile LONG *)&ctx->DpAltModeNotifyCount);
            ExNotifyCallback(ctx->DpAltModeCbObj, (PVOID)(ULONG_PTR)(ULONG)packed, NULL);
        }
    }
}

static uke_u32 UkeBattReadLe32(_In_reads_bytes_(4) const uke_u8 *p)
{
    return ((uke_u32)p[0]) | (((uke_u32)p[1]) << 8U) |
           (((uke_u32)p[2]) << 16U) | (((uke_u32)p[3]) << 24U);
}

static VOID UkeBattDispatchGlinkRx(_Inout_ UKE_BATT_CTX *Ctx, _In_ UKE_PMIC_RX_ROUTE Route)
{
    const uke_u8 *data = Ctx->WireMessage.Data;
    ULONG len = Ctx->WireMessage.Length;

    if (len >= 12U && UkeBattReadLe32(data) != UKE_PMIC_GLINK_OWNER_BATTMGR) {
        Ctx->OtherOwnerRxCount++;
        Ctx->LastOtherOwner = UkeBattReadLe32(data);
    }
    switch (Route) {
    case UKE_PMIC_RX_BC_NOTIFY:
        Ctx->NotifyRxCount++;
        Ctx->CoreRefreshPending = TRUE;
        break;
    case UKE_PMIC_RX_UCSI:
    {
        uke_u32 cci;
        if (UkePmicIsUcsiNotify(data, len, &cci)) {
            Ctx->UcsiNotifyCount++;
            Ctx->UcsiLastCci = cci;
            if (UKE_UCSI_CCI_CONN_CHG(cci) != 0U) {
                Ctx->UcsiRefreshPending = TRUE;
            }
        }
        break;
    }
    case UKE_PMIC_RX_PAN:
    {
        UKE_PMIC_PAN_EVENT event;
        Ctx->PanAnyRxCount++;
        Ctx->PanLastLen = len;
        Ctx->PanLastOp = UkeBattReadLe32(data + 8U);
        Ctx->PanLastW3 = len >= 16U ? UkeBattReadLe32(data + 12U) : 0U;
        Ctx->PanLastW5 = len >= 24U ? UkeBattReadLe32(data + 20U) : 0U;
        if (UkeBattReadLe32(data + 4U) == UKE_PMIC_GLINK_TYPE_REQ &&
            (Ctx->PanLastOp & 0xFFFFU) == UKE_PMIC_PAN_OP_WRITE) {
            Ctx->PanWriteRespCount++;
        } else if (UkePmicParsePanNotify(data, len, &event)) {
            Ctx->PanRxCount++;
            ULONG tail = (Ctx->PanPendingHead + Ctx->PanPendingCount) % ARRAYSIZE(Ctx->PanPending);
            Ctx->PanPending[tail] = UkePmicPackDpAltModeEvent(&event);
            ++Ctx->PanPendingCount;
        }
        break;
    }
    default:
        break;
    }
}

static NTSTATUS UkeBattGlinkSend(
    _Inout_ UKE_BATT_CTX *Ctx, _In_reads_bytes_(Len) const uke_u8 *Payload,
    _In_ ULONG Len, _In_ ULONG TimeoutMs)
{
    UKE_ADSP_GLINK_MSG *msg = &Ctx->WireMessage;
    msg->ChannelIndex = UKE_ADSP_CH_PMIC_RTR;
    msg->TimeoutMs = TimeoutMs;
    msg->Length = Len;
    RtlCopyMemory(msg->Data, Payload, Len);
    return UkeBattCallAdspIoctlBounded(Ctx, IOCTL_UKE_ADSP_GLINK_SEND, sizeof(*msg), 0U, TimeoutMs);
}

static NTSTATUS UkeBattGlinkReceive(_Inout_ UKE_BATT_CTX *Ctx, _In_ ULONG TimeoutMs)
{
    UKE_ADSP_GLINK_MSG *msg = &Ctx->WireMessage;
    NTSTATUS st;

    msg->ChannelIndex = UKE_ADSP_CH_PMIC_RTR;
    msg->TimeoutMs = TimeoutMs;
    msg->Length = 0U;
    st = UkeBattCallAdspIoctlBounded(Ctx, IOCTL_UKE_ADSP_GLINK_RECV, sizeof(*msg), sizeof(*msg), TimeoutMs);
    if (NT_SUCCESS(st) && msg->Length > sizeof(msg->Data)) {
        st = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return st;
}

static BOOLEAN UkeBattSendPmicGlinkRaw(
    _Inout_ UKE_BATT_CTX *Ctx, _In_reads_bytes_(Len) const uke_u8 *Payload, _In_ ULONG Len)
{
    return NT_SUCCESS(UkeBattGlinkSend(Ctx, Payload, Len, UKE_BATT_PROP_BUDGET_MS));
}

static VOID UkeBattPublishPanEvents(_Inout_ UKE_BATT_CTX *Ctx)
{
    uke_u8 ack[UKE_PMIC_PAN_REQ_BYTES];
    ULONG i;

    (void)UkePmicBuildPanReq(UKE_PMIC_PAN_CMD_ACK, ack);
    /* Bound one ACK batch so the next core poll is not held behind the FIFO. */
    for (i = 0U; i < 4U && Ctx->PanPendingCount != 0U && UkeBattCanUseAdsp(Ctx); ++i) {
        ULONG packed = Ctx->PanPending[Ctx->PanPendingHead];
        Ctx->PanPendingHead = (Ctx->PanPendingHead + 1U) % ARRAYSIZE(Ctx->PanPending);
        --Ctx->PanPendingCount;
        if (UkeBattSendPmicGlinkRaw(Ctx, ack, sizeof(ack))) {
            Ctx->PanAckCount++;
        }
        if (packed != 0U && UkeBattCanUseAdsp(Ctx)) {
            InterlockedExchange(&Ctx->LastDpAltModePacked, (LONG)packed);
            if (Ctx->DpAltModeCbObj != NULL) {
                (void)InterlockedIncrement((volatile LONG *)&Ctx->DpAltModeNotifyCount);
                ExNotifyCallback(Ctx->DpAltModeCbObj, (PVOID)(ULONG_PTR)packed, NULL);
            }
        }
    }
}

static VOID UkeBattDrainGlinkRx(
    _Inout_ UKE_BATT_CTX *Ctx, _In_ ULONG MaxMsgs, _In_ ULONG FirstTimeoutMs, _In_ ULONG NextTimeoutMs)
{
    ULONG i;
    for (i = 0U; i < MaxMsgs && Ctx->PanPendingCount < ARRAYSIZE(Ctx->PanPending); ++i) {
        if (!NT_SUCCESS(UkeBattGlinkReceive(Ctx, i == 0U ? FirstTimeoutMs : NextTimeoutMs))) {
            break;
        }
        UkeBattDispatchGlinkRx(Ctx, UkePmicRouteRx(Ctx->WireMessage.Data, Ctx->WireMessage.Length, 0U, 0U, 0U));
    }
}

static NTSTATUS UkeBattGlinkExchange(
    _Inout_ UKE_BATT_CTX *Ctx, _In_reads_bytes_(Len) const uke_u8 *Request, _In_ ULONG Len,
    _In_ ULONG Owner, _In_ ULONG Opcode, _In_ ULONG Property, _In_ ULONGLONG DeadlineMs)
{
    ULONG slots = 0U, frames;
    NTSTATUS st = UkeBattGlinkSend(Ctx, Request, Len, UkeBattMsRemaining(DeadlineMs));

    if (!NT_SUCCESS(st)) {
        return st;
    }

    for (frames = 0U; frames < UKE_BATT_PAN_PENDING_MAX &&
         slots < UKE_PMIC_RX_PROP_MISMATCH_BUDGET && Ctx->PanPendingCount < ARRAYSIZE(Ctx->PanPending); ++frames) {
        UKE_PMIC_RX_ROUTE route;
        st = UkeBattGlinkReceive(Ctx, UkeBattMsRemaining(DeadlineMs));
        if (!NT_SUCCESS(st)) {
            return st;
        }
        route = UkePmicRouteRx(Ctx->WireMessage.Data, Ctx->WireMessage.Length, Owner, Opcode, Property);
        if (route == UKE_PMIC_RX_REPLY) {
            return STATUS_SUCCESS;
        }
        UkeBattDispatchGlinkRx(Ctx, route);
        slots += UkePmicRxConsumesSlot(route);
    }
    return STATUS_DEVICE_PROTOCOL_ERROR;
}

static NTSTATUS UkeBattQueryPmicGlinkProp(
    _Inout_ UKE_BATT_CTX *Ctx, _In_ ULONG Opcode, _In_ ULONG PropId,
    _Out_ uke_i32 *OutVal, _In_ ULONGLONG RoundDeadlineMs)
{
    uke_u8 req[UKE_PMIC_REQ_BYTES];
    ULONGLONG deadline = UkeBattNowMs() + UKE_BATT_PROP_BUDGET_MS;
    NTSTATUS st;

    if (deadline > RoundDeadlineMs) {
        deadline = RoundDeadlineMs;
    }
    (void)UkePmicBuildGetPropReq(Opcode, PropId, req);
    st = UkeBattGlinkExchange(Ctx, req, sizeof(req), UKE_PMIC_GLINK_OWNER_BATTMGR, Opcode, PropId, deadline);
    if (NT_SUCCESS(st) && !UkePmicParsePropRsp(Ctx->WireMessage.Data, Ctx->WireMessage.Length, Opcode, PropId, OutVal)) {
        st = STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return st;
}

static uke_u32 UkeBattGetEffectiveFullMwh(_In_ const UKE_BATT_CTX *Ctx)
{
    return Ctx->LearnedFullMwh != 0U ? Ctx->LearnedFullMwh : UKE_BATT_FULL_CAP_MWH;
}

static uke_u32 UkeBattGetEffectiveDesignMwh(_In_ const UKE_BATT_CTX *Ctx)
{
    return Ctx->LearnedDesignMwh != 0U ? Ctx->LearnedDesignMwh : UKE_BATT_DESIGN_CAP_MWH;
}

static VOID UkeBattUpdateCapacityInfoLocked(_Inout_ UKE_BATT_CTX *Ctx)
{
    uke_u32 previousFull = UkeBattGetEffectiveFullMwh(Ctx);
    uke_u32 previousDesign = UkeBattGetEffectiveDesignMwh(Ctx);
    const UKE_PMIC_BATT_DATA *sample = &Ctx->PmicData;
    ULONG tag;

    if ((sample->ValidMask & UKE_PMIC_VALID_FULL) != 0U) {
        Ctx->LearnedFullMwh = UkeBattLearnedCapacityMwh(Ctx->LearnedFullMwh, sample->FullMah);
    }
    if ((sample->ValidMask & UKE_PMIC_VALID_DESIGN) != 0U) {
        Ctx->LearnedDesignMwh = UkeBattLearnedCapacityMwh(Ctx->LearnedDesignMwh, sample->DesignMah);
    }
    /* Granularity is static tag data. Promote the initial SPMI tag once,
     * together with any learned capacity change, even at 0% or 100%.
     * A missed decimal or a resume does not change the gauge capability. */
    if (!Ctx->Snapshot.GlinkBacked && (sample->ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U) {
        Ctx->Snapshot.GlinkBacked = TRUE;
        tag = UkeBattNextTag(Ctx->BatteryTag);
    } else {
        tag = UkeBattTagForCapacity(Ctx->BatteryTag, previousFull, previousDesign,
            UkeBattGetEffectiveFullMwh(Ctx), UkeBattGetEffectiveDesignMwh(Ctx));
    }
    if (tag != Ctx->BatteryTag) {
        Ctx->BatteryTag = tag;
        Ctx->NotifyActive = FALSE;
        Ctx->NotifyPending = FALSE;
    }
}

static VOID UkeBattServiceCore(_Inout_ UKE_BATT_CTX *Ctx);

static BOOLEAN UkeBattSetPmicGlinkProp(
    _Inout_ UKE_BATT_CTX *Ctx, _In_ ULONG Opcode, _In_ ULONG PropId, _In_ ULONG Value)
{
    uke_u8 req[UKE_PMIC_REQ_BYTES];
    (void)UkePmicBuildSetPropReq(Opcode, PropId, Value, req);
    return NT_SUCCESS(UkeBattGlinkExchange(Ctx, req, sizeof(req), UKE_PMIC_GLINK_OWNER_BATTMGR,
                       Opcode, PropId, UkeBattNowMs() + 250U)) &&
        UkePmicParseSetRsp(Ctx->WireMessage.Data, Ctx->WireMessage.Length, Opcode, PropId) != 0;
}

static uke_u16 UkeBattReadLe16(_In_reads_bytes_(2) const uke_u8 *p)
{
    return (uke_u16)(((uke_u16)p[0]) | (((uke_u16)p[1]) << 8U));
}

static BOOLEAN UkeBattUcsiRead(
    _Inout_ UKE_BATT_CTX *Ctx, _Out_ uke_u32 *OutCci, _Out_writes_bytes_opt_(16) uke_u8 *OutMsgIn)
{
    uke_u8 req[UKE_PMIC_UCSI_READ_REQ_BYTES];
    uke_u32 version;

    *OutCci = 0U;
    (void)UkePmicBuildUcsiReadReq(req);
    if (!NT_SUCCESS(UkeBattGlinkExchange(Ctx, req, sizeof(req), UKE_PMIC_GLINK_OWNER_USBC,
                    UKE_PMIC_UCSI_OP_READ, UKE_PMIC_RX_NO_PROPERTY, UkeBattNowMs() + 300U)) ||
        !UkePmicParseUcsiReadRsp(Ctx->WireMessage.Data, Ctx->WireMessage.Length,
                               &Ctx->UcsiBufBytes, &version, OutCci, OutMsgIn)) {
        return FALSE;
    }
    if (version != 0U) {
        Ctx->UcsiVersion = version;
    }
    Ctx->UcsiLastCci = *OutCci;
    return TRUE;
}

static BOOLEAN UkeBattUcsiExecCmd(
    _Inout_ UKE_BATT_CTX *Ctx,
    _In_ uke_u64 Control,
    _In_ uke_u32 ExpectCciMask,
    _In_ ULONG MaxPolls,
    _In_ ULONG PollDelayMs,
    _Out_ uke_u32 *OutCci,
    _Out_writes_bytes_opt_(16) uke_u8 *OutMsgIn
)
{
    uke_u8 req[UKE_PMIC_UCSI_MAX_MSG_BYTES];
    uke_u32 bufBytes = Ctx->UcsiBufBytes == UKE_PMIC_UCSI_BUF_V2 ? UKE_PMIC_UCSI_BUF_V2 : UKE_PMIC_UCSI_BUF_V1;
    ULONG len = UkePmicBuildUcsiWriteReq(bufBytes, Control, req);
    ULONGLONG gen = Ctx->SocCache.GlinkGen;
    ULONGLONG deadline;
    ULONG tries;
    PVOID events[2] = { &Ctx->StopEvent, &Ctx->AdspRemoveEvent };

    *OutCci = 0U;
    if (!NT_SUCCESS(UkeBattGlinkExchange(Ctx, req, len, UKE_PMIC_GLINK_OWNER_USBC,
                    UKE_PMIC_UCSI_OP_WRITE, UKE_PMIC_RX_NO_PROPERTY, UkeBattNowMs() + 300U)) ||
        !UkePmicParseUcsiWriteRsp(Ctx->WireMessage.Data, Ctx->WireMessage.Length, &Ctx->UcsiLastWrRc) ||
        Ctx->UcsiLastWrRc != 0U) {
        return FALSE;
    }

    deadline = UkeBattNowMs() + (ULONGLONG)MaxPolls * PollDelayMs;
    for (tries = 0U; tries < MaxPolls; ++tries) {
        uke_u32 cci = 0U;
        LARGE_INTEGER interval;

        /* There is no in-flight UCSI reply between CCI polls. Service the battery here. */
        UkeBattServiceCore(Ctx);
        if (gen != Ctx->SocCache.GlinkGen || !UkeBattUcsiRead(Ctx, &cci, OutMsgIn)) {
            return FALSE;
        }
        if ((cci & UKE_UCSI_CCI_BUSY) == 0U && (cci & ExpectCciMask) != 0U) {
            *OutCci = cci;
            return TRUE;
        }
        if (UkeBattMsRemaining(deadline) == 0U) {
            break;
        }
        interval.QuadPart = -((LONGLONG)PollDelayMs * 10000LL);
        if (KeWaitForMultipleObjects(ARRAYSIZE(events), events, WaitAny, Executive,
                                     KernelMode, FALSE, &interval, NULL) != STATUS_TIMEOUT) {
            return FALSE;
        }
    }
    return FALSE;
}

static BOOLEAN UkeBattUcsiQueryStatus(_Inout_ UKE_BATT_CTX *Ctx)
{
    uke_u32 cci = 0U;
    uke_u8 msgIn[16];
    uke_u32 connStatus;

    RtlZeroMemory(msgIn, sizeof(msgIn));
    if (!UkeBattUcsiExecCmd(
            Ctx, UKE_UCSI_CMD_GET_CONN_STATUS,
            UKE_UCSI_CCI_CMD_COMPLETE | UKE_UCSI_CCI_ERROR, 40U, 25U, &cci, msgIn)) {
        Ctx->UcsiErrors++;
        return FALSE;
    }
    if ((cci & UKE_UCSI_CCI_ERROR) != 0U) {
        Ctx->UcsiErrors++;
        (void)UkeBattUcsiExecCmd(Ctx, UKE_UCSI_CMD_ACK_CMD, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL);
        return FALSE;
    }

    connStatus = UkeBattReadLe32(msgIn + 0U);
    Ctx->UcsiConnStatus = connStatus;
    Ctx->UcsiRdo        = UkeBattReadLe32(msgIn + 4U);

    if (!UkeBattUcsiExecCmd(Ctx, UKE_UCSI_CMD_ACK_CMD, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL)) {
        Ctx->UcsiErrors++;
        return FALSE;
    }
    if (UKE_UCSI_CCI_CONN_CHG(cci) != 0U || (connStatus & (1U << 14U)) != 0U) {
        (void)UkeBattUcsiExecCmd(Ctx, UKE_UCSI_CMD_ACK_CHG, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL);
    }

    if ((connStatus & (1U << 19U)) != 0U) {
        RtlZeroMemory(msgIn, sizeof(msgIn));
        if (UkeBattUcsiExecCmd(
                Ctx, UKE_UCSI_CMD_GET_CURRENT_CAM,
                UKE_UCSI_CCI_CMD_COMPLETE | UKE_UCSI_CCI_ERROR, 40U, 25U, &cci, msgIn)) {
            if ((cci & UKE_UCSI_CCI_ERROR) == 0U && UKE_UCSI_CCI_DATA_LEN(cci) >= 1U) {
                Ctx->UcsiCurrentCam = msgIn[0];
            } else {
                Ctx->UcsiCurrentCam = 0xFFU;
            }
            (void)UkeBattUcsiExecCmd(Ctx, UKE_UCSI_CMD_ACK_CMD, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL);
        }

        RtlZeroMemory(msgIn, sizeof(msgIn));
        if (UkeBattUcsiExecCmd(
                Ctx, UKE_UCSI_CMD_GET_ALTMODES_SOP,
                UKE_UCSI_CCI_CMD_COMPLETE | UKE_UCSI_CCI_ERROR, 40U, 25U, &cci, msgIn)) {
            if ((cci & UKE_UCSI_CCI_ERROR) == 0U) {
                uke_u32 dataLen = UKE_UCSI_CCI_DATA_LEN(cci);
                if (dataLen >= 6U) {
                    Ctx->UcsiPartnerSvid0 = UkeBattReadLe16(msgIn + 0U);
                    Ctx->UcsiPartnerMid0  = UkeBattReadLe32(msgIn + 2U);
                }
                if (dataLen >= 12U) {
                    Ctx->UcsiPartnerSvid1 = UkeBattReadLe16(msgIn + 6U);
                }
            }
            (void)UkeBattUcsiExecCmd(Ctx, UKE_UCSI_CMD_ACK_CMD, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL);
        }
    } else {
        Ctx->UcsiCurrentCam   = 0xFFU;
        Ctx->UcsiPartnerSvid0 = 0U;
        Ctx->UcsiPartnerMid0  = 0U;
        Ctx->UcsiPartnerSvid1 = 0U;
    }

    return TRUE;
}

static VOID UkeBattInitUcsi(_Inout_ UKE_BATT_CTX *Ctx)
{
    uke_u32 cci = 0U;
    uke_u8 msgIn[16];

    Ctx->UcsiInitAttempts++;
    Ctx->UcsiCurrentCam = 0xFFU;
    RtlZeroMemory(msgIn, sizeof(msgIn));

    if (!UkeBattUcsiRead(Ctx, &cci, msgIn)) {
        Ctx->UcsiFailStep = 1U;
        Ctx->UcsiErrors++;
        return;
    }
    if ((cci & UKE_UCSI_CCI_RESET_COMPLETE) != 0U) {
        if (!UkeBattUcsiExecCmd(
                Ctx, UKE_UCSI_CMD_CLEAR_RESET,
                UKE_UCSI_CCI_CMD_COMPLETE | UKE_UCSI_CCI_ERROR, 40U, 25U, &cci, NULL)) {
            Ctx->UcsiFailStep = 2U;
            Ctx->UcsiErrors++;
            return;
        }
    }
    if (!UkeBattUcsiExecCmd(
            Ctx, UKE_UCSI_CMD_PPM_RESET,
            UKE_UCSI_CCI_RESET_COMPLETE | UKE_UCSI_CCI_ERROR, 100U, 30U, &cci, NULL) ||
        (cci & UKE_UCSI_CCI_RESET_COMPLETE) == 0U) {
        Ctx->UcsiFailStep = 3U;
        Ctx->UcsiErrors++;
        return;
    }
    if (!UkeBattUcsiExecCmd(
            Ctx, UKE_UCSI_CMD_ENABLE_ALL,
            UKE_UCSI_CCI_CMD_COMPLETE | UKE_UCSI_CCI_ERROR, 40U, 25U, &cci, NULL)) {
        Ctx->UcsiFailStep = 4U;
        Ctx->UcsiErrors++;
        return;
    }
    if (!UkeBattUcsiExecCmd(
            Ctx, UKE_UCSI_CMD_ACK_CMD, UKE_UCSI_CCI_ACK_COMPLETE, 40U, 25U, &cci, NULL)) {
        Ctx->UcsiFailStep = 5U;
        Ctx->UcsiErrors++;
        return;
    }
    if (!UkeBattUcsiQueryStatus(Ctx)) {
        Ctx->UcsiFailStep = 6U;
        return;
    }
    Ctx->UcsiFailStep = 0U;
    Ctx->UcsiReady = TRUE;
}

static VOID UkeBattPollCore(_Inout_ UKE_BATT_CTX *Ctx, _Out_ UKE_PMIC_BATT_DATA *Sample)
{
    static const struct { ULONG Op; ULONG Prop; } props[] = {
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_SOC_DECIMAL },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_STATUS },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_VOLTAGE_NOW },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_VOLTAGE_OCV },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CURRENT_NOW },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_ONLINE },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_FULL_DESIGN },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_FULL_CHARGE },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_TEMP }
    };
    ULONGLONG start = UkeBattNowMs();
    ULONGLONG deadline = start + UKE_BATT_CORE_BUDGET_MS;
    ULONGLONG received = 0U;
    UKE_PMIC_CAP_RESULT result = UKE_PMIC_CAP_MISSING;
    uke_i32 raw = 0;
    ULONG i;
    const ULONG powerGroup = UKE_PMIC_VALID_VOLTAGE | UKE_PMIC_VALID_CURRENT | UKE_PMIC_VALID_USB_ONLINE;
    BOOLEAN probeOnly = !Ctx->PmicGlinkOk &&
        Ctx->SocCache.CapacityMissStreak > UKE_PMIC_CAPACITY_GRACE_ROUNDS;

    /* Every validity bit, including SOC_DECIMAL, belongs to this round. */
    RtlZeroMemory(Sample, sizeof(*Sample));
    Ctx->CoreRefreshPending = FALSE;
    Ctx->LastCoreStartMs = start;
    if (Ctx->AdspDevObj != NULL && KeReadStateEvent(&Ctx->AdspRemoveEvent) != 0) {
        /* Finish this round on BCL before attempting a new open after query-remove. */
        UkeBattCloseAdspTarget(Ctx);
    } else if (start >= Ctx->GlinkBackoff.ProbeAfterMs &&
               (!Ctx->MaintainingGlink || Ctx->AdspDevObj != NULL) && UkeBattEnsureAdspOpen(Ctx)) {
        BOOLEAN checkStatus = probeOnly || Ctx->GlinkBackoff.ProbeAfterMs != 0U;
        if (checkStatus) {
            UkeBattProbeAdsp(Ctx, min(60U, UkeBattMsRemaining(deadline)));
        }
        for (i = 0U; i < ARRAYSIZE(props) && UkeBattCanUseAdsp(Ctx) &&
             UkeBattMsRemaining(deadline) != 0U; ++i) {
            uke_i32 value = 0;
            NTSTATUS st = UkeBattQueryPmicGlinkProp(Ctx, props[i].Op, props[i].Prop, &value, deadline);
            if (props[i].Op == UKE_PMIC_OP_BATTERY_GET && props[i].Prop == UKE_PMIC_BATT_PROP_CAPACITY) {
                if (NT_SUCCESS(st)) {
                    raw = value;
                    received = UkeBattNowMs();
                    result = UKE_PMIC_CAP_RECEIVED;
                } else if (st == STATUS_IO_TIMEOUT) {
                    result = UKE_PMIC_CAP_TIMEOUT;
                }
                if (probeOnly && result != UKE_PMIC_CAP_RECEIVED) {
                    break;
                }
            } else if (NT_SUCCESS(st)) {
                UkePmicApplyPropValue(Sample, props[i].Op, props[i].Prop, value);
            }
        }
        /* The ADSP device may stay present while its GLINK channel goes down. */
        if (!checkStatus && UkeBattCanUseAdsp(Ctx) && result != UKE_PMIC_CAP_RECEIVED &&
            (Sample->ValidMask & powerGroup) != powerGroup) {
            UkeBattProbeAdsp(Ctx, min(60U, UkeBattMsRemaining(deadline)));
        }
    }
    if (KeReadStateEvent(&Ctx->AdspRemoveEvent) != 0) {
        UkeBattCloseAdspTarget(Ctx);
    }
    if (!UkeBattCanUseAdsp(Ctx)) {
        RtlZeroMemory(Sample, sizeof(*Sample));
        result = UKE_PMIC_CAP_MISSING;
    }
    {
        ULONGLONG now = UkeBattNowMs();
        Ctx->LastGlinkRoundMs = (ULONG)(now - start);
        Ctx->SocSource = UkePmicResolveCapacity(&Ctx->SocCache, Sample, result, raw, received, now);
        Ctx->SocAgeMs = Ctx->SocSource == UKE_SOC_NONE ? UKE_SOC_AGE_UNKNOWN :
            UkePmicCapacityAgeMs(&Ctx->SocCache, now);
    }
    Ctx->PmicGlinkOk = Ctx->SocSource == UKE_SOC_GLINK_FRESH || (Sample->ValidMask & powerGroup) == powerGroup;
}

static VOID UkeBattMergeCore(_Inout_ UKE_BATT_CTX *Ctx)
{
    UKE_PMIC_BATT_DATA *data = &Ctx->PmicData;
    const UKE_PMIC_BATT_DATA *core = &Ctx->CoreData;

    data->ValidMask = (data->ValidMask & ~UKE_PMIC_CORE_MASK) | core->ValidMask;
    data->Status = core->Status;
    data->SocPercent = core->SocPercent;
    data->SocCentiPct = core->SocCentiPct;
    data->SocDecimal = core->SocDecimal;
    data->LastNonZeroSoc = core->LastNonZeroSoc;
    data->OcvMv = core->OcvMv;
    data->VoltageMv = core->VoltageMv;
    data->CurrentMa = core->CurrentMa;
    data->TempCentiC = core->TempCentiC;
    data->TempValid = core->TempValid;
    data->FullMah = core->FullMah;
    data->DesignMah = core->DesignMah;
    data->UsbOnline = core->UsbOnline;
}

static uke_u32 UkeBattReadDisplayOff(_In_ UKE_BATT_CTX *Ctx)
{
    return (InterlockedCompareExchange(&Ctx->DisplayOff, 0L, 0L) != 0L) ? 1U : 0U;
}

static VOID UkeBattSyncDisplayAndFgMonitor(_Inout_ UKE_BATT_CTX *Ctx)
{
    uke_u32 displayOff, usbValid, usbOnline, socPct;

    if (!UkeBattCanUseAdsp(Ctx) || KeReadStateEvent(&Ctx->StopEvent) != 0) {
        return;
    }
    displayOff = UkeBattReadDisplayOff(Ctx);
    if (displayOff != Ctx->LastAppliedFbBlank &&
        UkeBattSetPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_SET, UKE_PMIC_XM_PROP_FB_BLANK, displayOff)) {
        Ctx->LastAppliedFbBlank = displayOff;
    }
    if (!UkeBattCanUseAdsp(Ctx)) {
        return;
    }

    usbValid = (Ctx->CoreData.ValidMask & UKE_PMIC_VALID_USB_ONLINE) != 0U ? 1U : 0U;
    usbOnline = Ctx->CoreData.UsbOnline;
    socPct = (Ctx->CoreData.ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U
        ? Ctx->CoreData.SocPercent : Ctx->Diag.SocPercent;
    if (usbValid != 0U && usbOnline != 0U) {
        Ctx->LastFgKickMs = 0ULL; /* Kick immediately on the next unplug. */
        return;
    }

    /* CAPACITY reads cached UI SoC. On discharge XM BATT_TEMP arms the ADSP monitor for 200 ms. */
    if (UkePmicShouldKickFgMonitor(usbOnline, usbValid, UkeBattNowMs(), Ctx->LastFgKickMs, displayOff, socPct)) {
        uke_i32 xmTemp = 0;
        NTSTATUS st = UkeBattQueryPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_BATT_TEMP,
                                                &xmTemp, UkeBattNowMs() + UKE_BATT_PROP_BUDGET_MS);
        if (NT_SUCCESS(st)) {
            Ctx->LastFgKickMs = UkeBattNowMs();
            ++Ctx->FgKickCount;
            Ctx->LastXmBattTempDeciC = xmTemp;
        }
    }
}

static VOID UkeBattPollExtended(_Inout_ UKE_BATT_CTX *Ctx)
{
    static const ULONG penProps[] = {
        UKE_PMIC_XM_PROP_PEN_MAC_LO, UKE_PMIC_XM_PROP_PEN_MAC_HI, UKE_PMIC_XM_PROP_PEN_SOC,
        UKE_PMIC_XM_PROP_PEN_HALL3, UKE_PMIC_XM_PROP_PEN_HALL4,
        UKE_PMIC_XM_PROP_PEN_TX_STATE, UKE_PMIC_XM_PROP_PEN_TX_VOLTAGE, UKE_PMIC_XM_PROP_PEN_TX_CURRENT
    };
    static const struct { uke_u32 Op; uke_u32 Prop; } kProps[] = {
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CHARGE_TYPE },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_SOH },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_THERMAL_LEVEL },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CHG_CTRL_LIM },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CHARGE_COUNTER },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CYCLE_COUNT },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_TIME_TO_FULL },
        { UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_TIME_TO_EMPTY },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_VOLTAGE_NOW },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_VOLTAGE_MAX },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_CURRENT_NOW },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_CURRENT_MAX },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_INPUT_CURR_LIMIT },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_TYPE },
        { UKE_PMIC_OP_USB_GET,     UKE_PMIC_USB_PROP_REAL_TYPE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_FASTCHG_MODE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_APDO_MAX },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_PD_VERIFED },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_FG1_FASTCHARGE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_FG1_RSOC },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_SOC_DECIMAL_RATE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_SHUTDOWN_DELAY },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CC_ORIENTATION },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_NIGHT_CHARGING },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CHARGE_CONTROL_EN },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_PDO2 },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_ADAPTER_SVID },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_ADAPTER_ID },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CURRENT_STATE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_INPUT_SUSPEND },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_REAL_TYPE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CP_MODE },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CP_BUS_CURRENT },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CP_SLAVE_CURRENT },
        { UKE_PMIC_OP_XM_GET,      UKE_PMIC_XM_PROP_CP_BUS_VOLTAGE }
    };
    ULONGLONG deadline = UkeBattNowMs() + UKE_BATT_EXT_BUDGET_MS;
    ULONGLONG gen = Ctx->SocCache.GlinkGen;
    ULONG i;
    uke_i32 value;

    if ((Ctx->CoreData.ValidMask & UKE_PMIC_VALID_USB_ONLINE) != 0U && Ctx->CoreData.UsbOnline == 0U) {
        Ctx->PmicData.ChargePumpValidMask = 0U;
    }
    Ctx->PmicData.PenValidMask = 0U;
    Ctx->PmicData.PenTxValidMask = 0U;
    Ctx->PmicData.PenPlaceErrValid = 0U;
    Ctx->PmicData.PenCharging = 0U;
    for (i = 0U; i < ARRAYSIZE(penProps) && UkeBattCanUseAdsp(Ctx) &&
         UkeBattMsRemaining(deadline) != 0U; ++i) {
        if (i == 5U && ((Ctx->PmicData.PenValidMask & UKE_PEN_VALID_HALL3) == 0U || Ctx->PmicData.PenHall3 != 0U)) {
            break;
        }
        if (NT_SUCCESS(UkeBattQueryPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_GET, penProps[i], &value, deadline))) {
            UkePmicApplyPropValue(&Ctx->PmicData, UKE_PMIC_OP_XM_GET, penProps[i], value);
        }
        UkeBattServiceCore(Ctx);
        if (gen != Ctx->SocCache.GlinkGen) {
            return;
        }
    }
    Ctx->PmicData.PenCharging = (uke_u8)UkePmicIsPenCharging(&Ctx->PmicData);
    /* Independently sample placement error, including when both Hall inputs
     * indicate off-dock. Retain the original round deadline and no retries. */
    if (UkeBattCanUseAdsp(Ctx) && UkeBattMsRemaining(deadline) != 0U) {
        ULONGLONG placeDeadline = UkeBattNowMs() + 80U;
        if (placeDeadline > deadline) {
            placeDeadline = deadline;
        }
        if (NT_SUCCESS(UkeBattQueryPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_GET,
                       UKE_PMIC_XM_PROP_PEN_PLACE_ERR, &value, placeDeadline)) &&
            gen == Ctx->SocCache.GlinkGen) {
            Ctx->PmicData.PenPlaceErr = value;
            Ctx->PmicData.PenPlaceErrValid = 1U;
        }
    }
    for (i = 0U; i < ARRAYSIZE(kProps) && UkeBattCanUseAdsp(Ctx) &&
         UkeBattMsRemaining(deadline) != 0U; ++i) {
        ULONG next = Ctx->NextExtProperty;
        ULONG prop = kProps[next].Prop;
        ULONG op = kProps[next].Op;

        Ctx->NextExtProperty = (next + 1U) % ARRAYSIZE(kProps);
        if (op == UKE_PMIC_OP_XM_GET) {
            if ((prop == UKE_PMIC_XM_PROP_ADAPTER_SVID || prop == UKE_PMIC_XM_PROP_ADAPTER_ID ||
                 prop == UKE_PMIC_XM_PROP_CURRENT_STATE || prop == UKE_PMIC_XM_PROP_INPUT_SUSPEND ||
                 prop == UKE_PMIC_XM_PROP_REAL_TYPE) && Ctx->CoreData.UsbOnline == 0U) {
                continue;
            }
            if ((prop == UKE_PMIC_XM_PROP_CP_MODE || prop == UKE_PMIC_XM_PROP_CP_BUS_CURRENT ||
                 prop == UKE_PMIC_XM_PROP_CP_SLAVE_CURRENT || prop == UKE_PMIC_XM_PROP_CP_BUS_VOLTAGE) &&
                (Ctx->CoreData.UsbOnline == 0U || Ctx->PmicData.UsbRealType != UKE_USB_REAL_TYPE_PD_PPS)) {
                Ctx->PmicData.ChargePumpValidMask = 0U;
                continue;
            }
        }
        if (NT_SUCCESS(UkeBattQueryPmicGlinkProp(Ctx, op, prop, &value, deadline))) {
            UkePmicApplyPropValue(&Ctx->PmicData, op, prop, value);
        } else if (op == UKE_PMIC_OP_BATTERY_GET) {
            if (prop == UKE_PMIC_BATT_PROP_THERMAL_LEVEL) {
                Ctx->PmicData.ValidMask &= ~(1U << 19);
            } else if (prop == UKE_PMIC_BATT_PROP_TIME_TO_EMPTY) {
                Ctx->PmicData.TimeToEmptySec = 0;
            }
        }
        UkeBattServiceCore(Ctx);
        if (gen != Ctx->SocCache.GlinkGen) {
            return;
        }
    }
}

static VOID UkeBattApplyChargePolicy(_Inout_ UKE_BATT_CTX *Ctx)
{
    ULONG speedMode, limitPct, paused;
    uke_u32 desiredTherm, wantPause = 0U, wantNight = 0U, wantChgEn;

    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    if (InterlockedExchange(&Ctx->PolicyChanged, 0L) != 0L) {
        Ctx->LastAppliedThermalLevel = 0xFFFFFFFFU;
    }
    speedMode = Ctx->ChargeSpeedMode;
    limitPct = Ctx->ChargeLimitPct;
    paused = Ctx->ChargeLimitPaused;
    WdfWaitLockRelease(Ctx->DataLock);

    desiredTherm = UkePmicSelectThermalLevelEx(
        Ctx->PmicData.TempCentiC, Ctx->PmicData.TempValid, speedMode);
    if (Ctx->PmicData.UsbOnline != 0U && Ctx->PmicData.TempValid != 0U &&
        (Ctx->PmicData.ValidMask & (1U << 19)) != 0U &&
        (Ctx->PrevUsbOnline == 0U || desiredTherm != Ctx->LastAppliedThermalLevel ||
         Ctx->PmicData.ThermalLevel != desiredTherm)) {
        if (UkeBattSetPmicGlinkProp(Ctx, UKE_PMIC_OP_BATTERY_SET, UKE_PMIC_BATT_PROP_THERMAL_LEVEL, desiredTherm)) {
            Ctx->LastAppliedThermalLevel = desiredTherm;
        }
    }

    /* Missing gauge data must not release a charge limit or select a new limit state. */
    if ((Ctx->PmicData.ValidMask & UKE_PMIC_VALID_USB_ONLINE) == 0U ||
        (Ctx->PmicData.UsbOnline != 0U &&
         (Ctx->SocSource != UKE_SOC_GLINK_FRESH || (Ctx->PmicData.ValidMask & UKE_PMIC_VALID_CAPACITY) == 0U))) {
        return;
    }
    UkePmicComputeChargeLimitAction(
        Ctx->PmicData.UsbOnline,
        Ctx->PmicData.SocPercent,
        limitPct,
        paused,
        &wantPause,
        &wantNight
    );
    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    Ctx->ChargeLimitPaused = wantPause;
    WdfWaitLockRelease(Ctx->DataLock);
    wantChgEn = wantPause ? 0U : 1U;
    if (wantNight != 0U || Ctx->LastAppliedNightChg == 1U) {
        if (wantNight != Ctx->LastAppliedNightChg) {
            if (UkeBattSetPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_SET, UKE_PMIC_XM_PROP_NIGHT_CHARGING, wantNight)) {
                Ctx->LastAppliedNightChg = wantNight;
            }
        }
    }
    if (wantChgEn == 0U || Ctx->LastAppliedChgCtrlEn == 0U) {
        if (wantChgEn != Ctx->LastAppliedChgCtrlEn) {
            if (UkeBattSetPmicGlinkProp(Ctx, UKE_PMIC_OP_XM_SET, UKE_PMIC_XM_PROP_CHARGE_CONTROL_EN, wantChgEn)) {
                Ctx->LastAppliedChgCtrlEn = wantChgEn;
            }
        }
    }
    Ctx->PrevUsbOnline = Ctx->PmicData.UsbOnline;

}

static VOID UkeBattMaintainGlink(_Inout_ UKE_BATT_CTX *Ctx)
{
    ULONGLONG gen = Ctx->SocCache.GlinkGen;

    if (!UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    if (!Ctx->PmicNotifyEnabled) {
        uke_u8 req[UKE_PMIC_NOTIFY_REQ_BYTES];
        (void)UkePmicBuildEnableNotifyReq(req);
        Ctx->PmicNotifyEnabled = UkeBattSendPmicGlinkRaw(Ctx, req, sizeof(req));
    }
    /* Enable PAN before PPM_RESET so reset-triggered PAN events are dispatched. */
    if (!Ctx->PanNotifyEnabled) {
        uke_u8 req[UKE_PMIC_PAN_REQ_BYTES];
        (void)UkePmicBuildPanReq(UKE_PMIC_PAN_CMD_ENABLE, req);
        Ctx->PanNotifyEnabled = UkeBattSendPmicGlinkRaw(Ctx, req, sizeof(req));
        if (Ctx->PanNotifyEnabled) {
            UkeBattDrainGlinkRx(Ctx, 8U, 75U, 10U);
        }
    }
    UkeBattServiceCore(Ctx);
    if (gen != Ctx->SocCache.GlinkGen || !UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    UkeBattSyncDisplayAndFgMonitor(Ctx);
    if (gen != Ctx->SocCache.GlinkGen || !UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    if ((Ctx->PmicGlinkOk || Ctx->SocCache.CapacityMissStreak <= UKE_PMIC_CAPACITY_GRACE_ROUNDS) &&
        (UkeBattReadDisplayOff(Ctx) == 0U || Ctx->CoreData.UsbOnline != 0U)) {
        UkeBattPollExtended(Ctx);
    }
    if (gen != Ctx->SocCache.GlinkGen || !UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    UkeBattMergeCore(Ctx);
    UkeBattApplyChargePolicy(Ctx);
    UkeBattServiceCore(Ctx);
    if (gen != Ctx->SocCache.GlinkGen || !UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    if (!Ctx->UcsiReady && Ctx->UcsiInitAttempts < 10U) {
        UkeBattInitUcsi(Ctx);
        if (Ctx->UcsiReady && Ctx->PanNotifyEnabled) {
            UkeBattDrainGlinkRx(Ctx, 16U, 250U, 25U);
        }
    }
    if (gen != Ctx->SocCache.GlinkGen || !UkeBattCanUseAdsp(Ctx)) {
        return;
    }
    UkeBattDrainGlinkRx(Ctx, 8U, 15U, 10U);
    if (Ctx->UcsiReady && Ctx->UcsiRefreshPending) {
        Ctx->UcsiRefreshPending = FALSE;
        (void)UkeBattUcsiQueryStatus(Ctx);
        UkeBattDrainGlinkRx(Ctx, 8U, 15U, 10U);
    }
}

static VOID UkeBattApplyCoreStatus(_Inout_ UKE_BATT_CTX *Ctx, _In_ const UKE_PMIC_BATT_DATA *Core)
{
    if ((Core->ValidMask & UKE_PMIC_VALID_OCV) != 0U) {
        Ctx->Diag.OcvMv = Core->OcvMv;
    }
    if ((Core->ValidMask & UKE_PMIC_VALID_VOLTAGE) != 0U) {
        Ctx->Diag.VbatMv = Core->VoltageMv;
    }
    if ((Core->ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U) {
        Ctx->Diag.SocPercent = Core->SocPercent;
    }
    if ((Core->ValidMask & (UKE_PMIC_VALID_STATUS | UKE_PMIC_VALID_CURRENT | UKE_PMIC_VALID_USB_ONLINE)) != 0U) {
        ULONG power = Ctx->Diag.UsbPresent != 0U ? UKE_BATT_POWER_ON_LINE : 0U;
        const ULONG status = Core->Status;
        if ((Core->ValidMask & UKE_PMIC_VALID_USB_ONLINE) == 0U && status == 1U) {
            power |= UKE_BATT_POWER_ON_LINE;
        }
        if (power == 0U || status == 2U || Core->CurrentMa < -50) {
            power |= UKE_BATT_DISCHARGING;
        } else if ((status == 1U || Core->CurrentMa > 20) && Ctx->Diag.SocPercent < 100U) {
            power |= UKE_BATT_CHARGING;
        }
        Ctx->Diag.PowerState = power;
    }
    if ((Core->ValidMask & UKE_PMIC_VALID_CURRENT) != 0U && Ctx->Diag.VbatMv != BATTERY_UNKNOWN_VOLTAGE) {
        Ctx->Diag.RateMw = (uke_i32)(((uke_i64)Core->CurrentMa * Ctx->Diag.VbatMv) / 1000LL);
    }
    Ctx->Diag.PowerState &= ~UKE_BATT_CRITICAL;
    if ((Ctx->Diag.PowerState & UKE_BATT_DISCHARGING) != 0U &&
        Ctx->SocSource != UKE_SOC_NONE && Ctx->Diag.SocPercent <= 5U) {
        Ctx->Diag.PowerState |= UKE_BATT_CRITICAL;
    }

    if (Ctx->SocSource == UKE_SOC_GLINK_FRESH || Ctx->SocSource == UKE_SOC_GLINK_CACHED) {
        int hasDecimal = (Core->ValidMask & UKE_PMIC_VALID_SOC_DECIMAL) != 0U;

        /* Only the integer can come from cache. A whole-percent fallback
         * must not look like a decimal wrap when the next read succeeds. */
        Ctx->ReportedSocCentiPct = UkeBattComposeFineSocCentiPct(
            Ctx->Diag.SocPercent, hasDecimal, Core->SocDecimal,
            Ctx->HasPrevFineSoc && Ctx->FineCapacityActive, Ctx->ReportedSocCentiPct, Ctx->Diag.PowerState);
        Ctx->HasPrevFineSoc = TRUE;
        Ctx->FineCapacityActive = hasDecimal && Ctx->Diag.SocPercent > 0U && Ctx->Diag.SocPercent < 100U;
    }
}

static VOID UkeBattReadBcl(_Inout_ UKE_BATT_CTX *Ctx, _In_ const UKE_PMIC_BATT_DATA *Core)
{
    uke_u8 vbatBuf[2] = { 0U, 0U };
    uke_u8 ibatBuf[2] = { 0U, 0U };
    ULONG readLen = (Ctx->Diag.DigMajor >= 5U) ? 2U : 1U;
    uke_u32 vbatMv = 0U;
    uke_i32 ibatMa = 0;
    uke_i32 bclIbatMa;
    BOOLEAN ibatValid = FALSE;
    BOOLEAN bclCurrentValid;
    NTSTATUS st;

    st = UkeBattReadRegBytes(Ctx, UKE_BCL_REG_VBAT_ADC, vbatBuf, readLen);
    if (NT_SUCCESS(st)) {
        uke_u32 rawV = (readLen == 2U) ? ((uke_u32)vbatBuf[0] | (((uke_u32)vbatBuf[1]) << 8U)) : (uke_u32)vbatBuf[0];
        uke_u32 decodedMv = 0U;
        Ctx->Diag.RawVbat = rawV;
        if (UkeBclDecodeVbatMv((uke_u8)Ctx->Diag.DigMajor, vbatBuf, &decodedMv) != 0 &&
            decodedMv >= 2500U && decodedMv <= 5500U) {
            vbatMv = decodedMv;
        } else {
            Ctx->Diag.ReadErrors++;
        }
    } else {
        Ctx->Diag.ReadErrors++;
    }

    st = UkeBattReadRegBytes(Ctx, UKE_BCL_REG_IBAT_ADC, ibatBuf, readLen);
    if (NT_SUCCESS(st)) {
        uke_i32 rawI = (readLen == 2U)
            ? (uke_i32)(signed short)(uke_u16)(((uke_u16)ibatBuf[0]) | (((uke_u16)ibatBuf[1]) << 8U))
            : (uke_i32)(signed char)ibatBuf[0];
        uke_i32 decodedMa = 0;
        Ctx->Diag.RawIbat = rawI;
        if (UkeBclDecodeIbatMa(
                (uke_u8)Ctx->Diag.DigMajor,
                (uke_u8)Ctx->Diag.Subtype,
                UKE_BCL_DEFAULT_IBAT_SCALE_FACTOR,
                ibatBuf,
                &decodedMa) != 0) {
            ibatMa = decodedMa;
            ibatValid = TRUE;
        } else {
            Ctx->Diag.ReadErrors++;
        }
    } else {
        Ctx->Diag.ReadErrors++;
    }

    bclIbatMa = ibatMa;
    bclCurrentValid = ibatValid;
    {
        uke_u8 typecSnk = 0U, typecMisc = 0U, usbinRt = 0U, chgrSts1 = 0U;
        uke_u32 hwValid = 0U;
        uke_u32 hwUsbPresent = 0U;
        uke_u32 hwChgrActive = 0U;
        uke_u32 chargeSoc = 0U;
        ULONGLONG now = UkeBattNowMs();
        BOOLEAN canCharge;

        if (NT_SUCCESS(UkeBattReadPeriphRegBytes(Ctx, UKE_SCPQ_TYPEC_PERIPH, UKE_SCPQ_TYPEC_REG_SNK_STS, &typecSnk, 1U))) {
            hwValid = 1U;
            Ctx->Diag.TypecSnkSts = typecSnk;
            if ((typecSnk & UKE_SCPQ_TYPEC_SNK_ATTACHED_MASK) != 0U) {
                hwUsbPresent = 1U;
            }
        }
        if (NT_SUCCESS(UkeBattReadPeriphRegBytes(Ctx, UKE_SCPQ_TYPEC_PERIPH, UKE_SCPQ_TYPEC_REG_MISC_STS, &typecMisc, 1U))) {
            Ctx->Diag.TypecMiscSts = typecMisc;
        }
        if (NT_SUCCESS(UkeBattReadPeriphRegBytes(Ctx, UKE_SCPQ_USBIN_PERIPH, UKE_SCPQ_USBIN_REG_INT_RT_STS, &usbinRt, 1U))) {
            hwValid = 1U;
            Ctx->Diag.UsbinRtSts = usbinRt;
            if ((usbinRt & UKE_SCPQ_USBIN_PLUGIN_BIT) != 0U) {
                hwUsbPresent = 1U;
            }
        }
        if (NT_SUCCESS(UkeBattReadPeriphRegBytes(Ctx, UKE_SCPQ_CHGR_PERIPH, UKE_SCPQ_CHGR_REG_STS1, &chgrSts1, 1U))) {
            uke_u8 chgCode = chgrSts1 & 0x07U;
            Ctx->Diag.ChgrSts1 = chgrSts1;
            /* SCPQ CHGR_STATUS_1 [2:0]: 0=TRICKLE, 1=PRE, 2=FAST, 3=FULLON, 4=TAPER */
            if (hwUsbPresent != 0U && chgCode <= 4U) {
                hwChgrActive = 1U;
            }
        }
        if ((Core->ValidMask & UKE_PMIC_VALID_USB_ONLINE) != 0U) {
            hwValid = 1U;
            hwUsbPresent = Core->UsbOnline;
        }
        if ((Core->ValidMask & UKE_PMIC_VALID_CURRENT) != 0U) {
            ibatMa = -Core->CurrentMa;
            ibatValid = TRUE;
            hwChgrActive = (Core->CurrentMa > 20);
        }
        if ((Core->ValidMask & UKE_PMIC_VALID_STATUS) != 0U && Core->Status == 2U &&
            ibatMa < 0) {
            ibatMa = 0;
            hwChgrActive = 0U;
        }

        Ctx->Diag.UsbPresent = hwValid != 0U ? hwUsbPresent : (ibatMa < -UKE_BATT_CHG_THRESHOLD_MA);
        canCharge = hwValid != 0U ? hwUsbPresent != 0U :
            bclCurrentValid && bclIbatMa < -UKE_BATT_CHG_THRESHOLD_MA;
        if (Ctx->SocSource != UKE_SOC_GLINK_FRESH && Ctx->CoulombState.Anchored) {
            ULONG fullMah = Ctx->LearnedFullMwh != 0U ?
                (Ctx->LearnedFullMwh * 1000U + UKE_BATT_NOMINAL_MV / 2U) / UKE_BATT_NOMINAL_MV :
                UKE_BATT_FALLBACK_FULL_MAH;
            chargeSoc = UkeBattCoulombUpdate(&Ctx->CoulombState, fullMah, now,
                                            vbatMv, bclIbatMa, bclCurrentValid, canCharge);
        }
        Ctx->Diag.VbatMv = vbatMv != 0U ? vbatMv : BATTERY_UNKNOWN_VOLTAGE;
        Ctx->Diag.IbatMa = ibatMa;
        Ctx->Diag.OcvMv = 0U;
        Ctx->Diag.SocPercent = 0U;
        Ctx->Diag.PowerState = Ctx->Diag.UsbPresent != 0U ? UKE_BATT_POWER_ON_LINE : UKE_BATT_DISCHARGING;
        Ctx->Diag.RateMw = BATTERY_UNKNOWN_RATE;
        if (vbatMv != 0U && Ctx->SocSource == UKE_SOC_NONE) {
            ULONGLONG elapsed = Ctx->LastBclSampleMs != 0U ? now - Ctx->LastBclSampleMs : 0U;
            if (Ctx->CoulombState.Anchored && Ctx->FilterState.Initialized != 0U) {
                Ctx->FilterState.StableSocPercent = chargeSoc / 100U;
            }
            UkeBattFilterUpdateElapsed(&Ctx->FilterState, vbatMv, ibatMa,
                hwValid, hwUsbPresent, hwChgrActive, elapsed,
                &Ctx->Diag.OcvMv, &Ctx->Diag.SocPercent, &Ctx->Diag.PowerState, NULL, &Ctx->Diag.RateMw);
            Ctx->LastBclSampleMs = now;
        } else {
            Ctx->LastBclSampleMs = 0U;
            if (Ctx->FilterState.Initialized != 0U) {
                UkeBattFilterAnchor(&Ctx->FilterState, Ctx->FilterState.StableSocPercent, Ctx->FilterState.StablePowerState);
            }
            if (vbatMv != 0U) {
                Ctx->Diag.OcvMv = UkeBattEstimateOcvMv(vbatMv, ibatMa);
            }
        }
        if (Ctx->SocSource == UKE_SOC_NONE) {
            Ctx->HasPrevFineSoc = FALSE;
            Ctx->FineCapacityActive = FALSE;
            Ctx->ReportedSocCentiPct = 0U;
            if (Ctx->CoulombState.Anchored &&
                now - Ctx->CoulombState.LastValidMs <= UKE_PMIC_CAPACITY_GRACE_MS) {
                Ctx->ReportedSocCentiPct = chargeSoc;
                Ctx->Diag.SocPercent = chargeSoc / 100U;
                Ctx->SocSource = UKE_SOC_SPMI_FALLBACK;
                Ctx->SocAgeMs = (ULONG)(now - Ctx->CoulombState.LastValidMs);
            } else if (vbatMv != 0U) {
                Ctx->ReportedSocCentiPct = Ctx->Diag.SocPercent * 100U;
                Ctx->SocSource = UKE_SOC_SPMI_FALLBACK;
                Ctx->SocAgeMs = 0U;
            } else if (Ctx->CoulombState.Anchored) {
                Ctx->ReportedSocCentiPct = chargeSoc;
                Ctx->Diag.SocPercent = chargeSoc / 100U;
                Ctx->SocSource = UKE_SOC_SPMI_FALLBACK;
                Ctx->SocAgeMs = UKE_SOC_AGE_UNKNOWN;
            }
        }
        if (!ibatValid) {
            Ctx->Diag.RateMw = BATTERY_UNKNOWN_RATE;
        } else if (vbatMv != 0U && Ctx->Diag.RateMw == (uke_i32)BATTERY_UNKNOWN_RATE) {
            Ctx->Diag.RateMw = (uke_i32)((-(uke_i64)ibatMa * vbatMv) / 1000LL);
        }
        UkeBattApplyCoreStatus(Ctx, Core);
        if (Ctx->SocSource == UKE_SOC_GLINK_FRESH) {
            /* Start any subsequent BCL fallback at the published gauge SOC. */
            UkeBattCoulombAnchor(&Ctx->CoulombState, Ctx->ReportedSocCentiPct, now,
                                 bclIbatMa, bclCurrentValid, canCharge);
        }
    }
}

static VOID UkeBattSampleCore(_Inout_ UKE_BATT_CTX *Ctx)
{
    UKE_PMIC_BATT_DATA core;

    UkeBattPollCore(Ctx, &core);
    if (KeReadStateEvent(&Ctx->StopEvent) != 0) {
        return;
    }
    UkeBattReadBcl(Ctx, &core);

    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    if (KeReadStateEvent(&Ctx->StopEvent) != 0 ||
        (Ctx->AdspDevObj != NULL && KeReadStateEvent(&Ctx->AdspRemoveEvent) != 0)) {
        WdfWaitLockRelease(Ctx->DataLock);
        return;
    }
    if ((core.ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U) {
        UkeBattFilterAnchor(&Ctx->FilterState, core.SocPercent, Ctx->Diag.PowerState);
    }
    Ctx->CoreData = core;
    UkeBattMergeCore(Ctx);
    UkeBattUpdateCapacityInfoLocked(Ctx);
    Ctx->Snapshot.FullMwh = UkeBattGetEffectiveFullMwh(Ctx);
    Ctx->Snapshot.DesignMwh = UkeBattGetEffectiveDesignMwh(Ctx);
    Ctx->Diag.CapacityMwh = Ctx->SocSource == UKE_SOC_NONE ? BATTERY_UNKNOWN_CAPACITY :
        UkeBattCapacityMwh(Ctx->Snapshot.FullMwh, Ctx->Diag.SocPercent != 0U ? Ctx->ReportedSocCentiPct : 0U);
    Ctx->Diag.PollCount = (ULONG)++Ctx->PollCount;
    Ctx->Snapshot.Diag = Ctx->Diag;
    Ctx->Snapshot.SocSource = Ctx->SocSource;
    if (Ctx->SocSource != UKE_SOC_NONE && Ctx->SocSource != UKE_SOC_SPMI_FALLBACK) {
        Ctx->SocAgeMs = UkePmicCapacityAgeMs(&Ctx->SocCache, UkeBattNowMs());
    }
    Ctx->Snapshot.LastFreshCapacityMs = Ctx->SocCache.LastFreshCapacityMs;
    Ctx->Snapshot.TempValid = core.TempValid;
    Ctx->Snapshot.TempCentiC = core.TempCentiC;
    WdfWaitLockRelease(Ctx->DataLock);
}

static ULONG UkeBattSnapshotCapacity(_In_ const UKE_BATT_SNAPSHOT *Snapshot)
{
    return UkeBattSelectPublishedCapacity(
        Snapshot->SocSource != UKE_SOC_NONE ? 1 : 0,
        Snapshot->Diag.CapacityMwh);
}

static VOID UkeBattNotifySnapshot(_Inout_ UKE_BATT_CTX *Ctx)
{
    PVOID classData = NULL;
    ULONG tag, power, capacity;

    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    tag = Ctx->BatteryTag;
    power = Ctx->Snapshot.Diag.PowerState;
    capacity = UkeBattSnapshotCapacity(&Ctx->Snapshot);
    if (KeReadStateEvent(&Ctx->StopEvent) == 0 && Ctx->ClassData != NULL &&
        UkeBattShouldNotify(tag, power, capacity,
            Ctx->LastNotifiedTag, Ctx->LastNotifiedPower, Ctx->LastNotifiedCapacity,
            Ctx->NotifyActive, Ctx->NotifyPending, Ctx->NotifyState.PowerState,
            Ctx->NotifyState.LowCapacity, Ctx->NotifyState.HighCapacity)) {
        classData = Ctx->ClassData;
        Ctx->NotifyPending = FALSE;
        Ctx->LastNotifiedTag = tag;
        Ctx->LastNotifiedPower = power;
        Ctx->LastNotifiedCapacity = capacity;
    }
    WdfWaitLockRelease(Ctx->DataLock);
    if (classData != NULL) {
        (void)BatteryClassStatusNotify(classData);
    }
}

static ULONG UkeBattPollIntervalMs(PUKE_BATT_CTX Ctx)
{
    return UkeBattSelectPollIntervalMs(UkeBattReadDisplayOff(Ctx), Ctx->Diag.SocPercent);
}

static VOID UkeBattServiceCore(_Inout_ UKE_BATT_CTX *Ctx)
{
    ULONGLONG age = UkeBattNowMs() - Ctx->LastCoreStartMs;

    if (KeReadStateEvent(&Ctx->StopEvent) != 0) {
        return;
    }
    UkeBattNotifySnapshot(Ctx);
    if (Ctx->LastCoreStartMs == 0U || age >= UkeBattPollIntervalMs(Ctx) ||
        (Ctx->CoreRefreshPending && age >= UKE_BATT_NOTIFY_MIN_MS) ||
        (Ctx->AdspDevObj != NULL && KeReadStateEvent(&Ctx->AdspRemoveEvent) != 0)) {
        UkeBattSampleCore(Ctx);
    }
    UkeBattNotifySnapshot(Ctx);
    UkeBattPublishPanEvents(Ctx);
}

static NTSTATUS UkeBattQueryTag(_In_ PVOID Context, _Out_ PULONG BatteryTag)
{
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;
    if (ctx == NULL || BatteryTag == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    *BatteryTag = ctx->BatteryTag;
    WdfWaitLockRelease(ctx->DataLock);
    return (*BatteryTag != BATTERY_TAG_INVALID) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static BOOLEAN UkeBattLockForTag(_Inout_ PUKE_BATT_CTX Ctx, _In_ ULONG BatteryTag)
{
    WdfWaitLockAcquire(Ctx->DataLock, NULL);
    if (BatteryTag == BATTERY_TAG_INVALID || BatteryTag != Ctx->BatteryTag) {
        WdfWaitLockRelease(Ctx->DataLock);
        return FALSE;
    }
    return TRUE;
}

static NTSTATUS UkeBattCopyWideResult(
    _In_z_ PCWSTR Str,
    _In_ ULONG ByteLenWithNull,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_ ULONG BufferLength,
    _Out_ PULONG ReturnedLength
)
{
    *ReturnedLength = ByteLenWithNull;
    if (BufferLength < ByteLenWithNull) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (Buffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(Buffer, Str, ByteLenWithNull);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattQueryInformation(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ BATTERY_QUERY_INFORMATION_LEVEL Level,
    _In_ LONG AtRate,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_ ULONG BufferLength,
    _Out_ PULONG ReturnedLength
)
{
    static const WCHAR kDeviceName[] = L"O82_8850mAh";
    static const WCHAR kMfgName[]    = L"Xiaomi";
    static const WCHAR kUniqueId[]   = L"UKE-PM7550BA-O82";
    static const WCHAR kSerial[]     = L"0001";

    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    UKE_BATT_SNAPSHOT snapshot;

    if (ctx == NULL || ReturnedLength == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *ReturnedLength = 0U;

    if (!UkeBattLockForTag(ctx, BatteryTag)) {
        return STATUS_NO_SUCH_DEVICE;
    }
    snapshot = ctx->Snapshot;
    WdfWaitLockRelease(ctx->DataLock);

    switch (Level) {
    case BatteryInformation:
    {
        BATTERY_INFORMATION info;
        *ReturnedLength = (ULONG)sizeof(info);
        if (BufferLength < sizeof(info)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (Buffer == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        RtlZeroMemory(&info, sizeof(info));
        info.Capabilities = BATTERY_SYSTEM_BATTERY | BATTERY_SEALED;
        info.Technology = 1U;
        info.Chemistry[0] = 'L';
        info.Chemistry[1] = 'I';
        info.Chemistry[2] = 'P';
        info.Chemistry[3] = 0;
        info.DesignedCapacity    = snapshot.DesignMwh;
        info.FullChargedCapacity = snapshot.FullMwh;
        info.DefaultAlert1       = (snapshot.FullMwh * 5U) / 100U;
        info.DefaultAlert2       = (snapshot.FullMwh * 10U) / 100U;
        info.CriticalBias        = 0U;
        info.CycleCount          = snapshot.Cycles;
        RtlCopyMemory(Buffer, &info, sizeof(info));
        status = STATUS_SUCCESS;
        break;
    }

    case BatteryGranularityInformation:
    {
        BATTERY_REPORTING_SCALE scale;
        *ReturnedLength = (ULONG)sizeof(scale);
        if (BufferLength < sizeof(scale)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (Buffer == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        scale.Granularity = UkeBattReportingGranularityMwhEx(snapshot.FullMwh, snapshot.GlinkBacked);
        scale.Capacity = snapshot.FullMwh;
        RtlCopyMemory(Buffer, &scale, sizeof(scale));
        status = STATUS_SUCCESS;
        break;
    }

    case BatteryEstimatedTime:
    {
        ULONG estSec = BATTERY_UNKNOWN_TIME;
        *ReturnedLength = (ULONG)sizeof(ULONG);
        if (BufferLength < sizeof(ULONG)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (Buffer == NULL) {
            return STATUS_INVALID_PARAMETER;
        }

        ULONG capacity = UkeBattSnapshotCapacity(&snapshot);
        if (capacity != BATTERY_UNKNOWN_CAPACITY) {
            LONG rate = snapshot.Diag.RateMw == (uke_i32)BATTERY_UNKNOWN_RATE ? 0 : snapshot.Diag.RateMw;
            estSec = UkeBattEstimateRuntimeSeconds(capacity, snapshot.Diag.PowerState,
                                                   rate, AtRate, snapshot.TimeToEmptySec);
        }

        RtlCopyMemory(Buffer, &estSec, sizeof(estSec));
        status = STATUS_SUCCESS;
        break;
    }

    case BatteryDeviceName:
        status = UkeBattCopyWideResult(kDeviceName, (ULONG)sizeof(kDeviceName), Buffer, BufferLength, ReturnedLength);
        break;

    case BatteryManufactureName:
        status = UkeBattCopyWideResult(kMfgName, (ULONG)sizeof(kMfgName), Buffer, BufferLength, ReturnedLength);
        break;

    case BatteryUniqueID:
        status = UkeBattCopyWideResult(kUniqueId, (ULONG)sizeof(kUniqueId), Buffer, BufferLength, ReturnedLength);
        break;

    case BatterySerialNumber:
        status = UkeBattCopyWideResult(kSerial, (ULONG)sizeof(kSerial), Buffer, BufferLength, ReturnedLength);
        break;

    case BatteryTemperature:
    {
        ULONG tempTenthsK = 0U;
        *ReturnedLength = (ULONG)sizeof(ULONG);
        if (BufferLength < sizeof(ULONG)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (Buffer == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        if (snapshot.TempValid != 0U) {
            tempTenthsK = UkePmicCentiCToTenthsKelvin(snapshot.TempCentiC);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_INVALID_DEVICE_REQUEST;
        }
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(Buffer, &tempTenthsK, sizeof(tempTenthsK));
        }
        break;
    }

    case BatteryManufactureDate:
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    return status;
}

static NTSTATUS UkeBattSetInformation(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ BATTERY_SET_INFORMATION_LEVEL Level,
    _In_opt_ PVOID Buffer
)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(BatteryTag);
    UNREFERENCED_PARAMETER(Level);
    UNREFERENCED_PARAMETER(Buffer);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS UkeBattQueryStatus(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _Out_ PBATTERY_STATUS BatteryStatus
)
{
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;
    BOOLEAN queueRefresh = FALSE;

    if (ctx == NULL || BatteryStatus == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!UkeBattLockForTag(ctx, BatteryTag)) {
        return STATUS_NO_SUCH_DEVICE;
    }

    BatteryStatus->PowerState = ctx->Snapshot.Diag.PowerState;
    BatteryStatus->Capacity = UkeBattSnapshotCapacity(&ctx->Snapshot);
    BatteryStatus->Voltage = ctx->Snapshot.Diag.VbatMv;
    BatteryStatus->Rate = ctx->Snapshot.Diag.RateMw;
    if (ctx->Snapshot.SocSource != UKE_SOC_NONE) {
        ULONGLONG now = UkeBattNowMs();
        ULONG refreshMs = UkeBattPollIntervalMs(ctx);
        if (now >= ctx->Snapshot.LastFreshCapacityMs &&
            now - ctx->Snapshot.LastFreshCapacityMs >= refreshMs) {
            queueRefresh = TRUE;
        }
    }
    WdfWaitLockRelease(ctx->DataLock);
    if (queueRefresh) {
        UkeBattQueuePoll(ctx);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattSetStatusNotify(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ PBATTERY_NOTIFY BatteryNotify
)
{
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;

    if (ctx == NULL || BatteryNotify == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!UkeBattLockForTag(ctx, BatteryTag)) {
        return STATUS_NO_SUCH_DEVICE;
    }

    ctx->NotifyState = *BatteryNotify;
    ctx->NotifyActive = TRUE;
    ctx->NotifyPending = UkeBattStatusOutsideLimits(
        ctx->Snapshot.Diag.PowerState, UkeBattSnapshotCapacity(&ctx->Snapshot), BatteryNotify->PowerState,
        BatteryNotify->LowCapacity, BatteryNotify->HighCapacity) != 0;
    BOOLEAN pending = ctx->NotifyPending;
    WdfWaitLockRelease(ctx->DataLock);
    if (pending) {
        UkeBattQueuePoll(ctx);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattDisableStatusNotify(_In_ PVOID Context)
{
    PUKE_BATT_CTX ctx = (PUKE_BATT_CTX)Context;
    if (ctx == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    ctx->NotifyActive = FALSE;
    ctx->NotifyPending = FALSE;
    WdfWaitLockRelease(ctx->DataLock);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattQueryWmiRegInfo(
    _Inout_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PULONG RegFlags,
    _Inout_ PUNICODE_STRING InstanceName,
    _Outptr_result_maybenull_ PUNICODE_STRING *RegistryPath,
    _Inout_ PUNICODE_STRING MofResourceName,
    _Outptr_result_maybenull_ PDEVICE_OBJECT *Pdo
)
{
    WDFDEVICE wdfDev = WdfWdmDeviceGetWdfDeviceHandle(DeviceObject);
    PUKE_BATT_CTX ctx = (wdfDev != NULL) ? UkeBattGetCtx(wdfDev) : NULL;

    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);

    if (ctx == NULL || RegFlags == NULL || RegistryPath == NULL || Pdo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &ctx->ServicePath;
    *Pdo = WdfDeviceWdmGetPhysicalDevice(ctx->Device);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattQueryWmiDataBlock(
    _Inout_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp,
    _In_ ULONG GuidIndex,
    _In_ ULONG InstanceIndex,
    _In_ ULONG InstanceCount,
    _Out_writes_opt_(InstanceCount) PULONG InstanceLengthArray,
    _In_ ULONG BufferAvail,
    _Out_writes_bytes_opt_(BufferAvail) PUCHAR Buffer
)
{
    WDFDEVICE wdfDev = WdfWdmDeviceGetWdfDeviceHandle(DeviceObject);
    PUKE_BATT_CTX ctx = (wdfDev != NULL) ? UkeBattGetCtx(wdfDev) : NULL;
    NTSTATUS status = STATUS_WMI_GUID_NOT_FOUND;

    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(InstanceCount);

    if (ctx != NULL && ctx->ClassData != NULL) {
        status = BatteryClassQueryWmiDataBlock(
            ctx->ClassData,
            DeviceObject,
            Irp,
            GuidIndex,
            InstanceLengthArray,
            BufferAvail,
            Buffer
        );
    }

    if (status == STATUS_WMI_GUID_NOT_FOUND) {
        status = WmiCompleteRequest(
            DeviceObject,
            Irp,
            STATUS_WMI_GUID_NOT_FOUND,
            0U,
            IO_NO_INCREMENT
        );
    }
    return status;
}

static NTSTATUS UkeBattEvtWdmDeviceControl(_In_ WDFDEVICE Device, _Inout_ PIRP Irp)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);
    if (ctx->ClassData != NULL) {
        NTSTATUS status = BatteryClassIoctl(ctx->ClassData, Irp);
        if (status != STATUS_NOT_SUPPORTED) {
            return status;
        }
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
}

static NTSTATUS UkeBattEvtWdmSystemControl(_In_ WDFDEVICE Device, _Inout_ PIRP Irp)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);
    if (ctx->ClassData != NULL && ctx->WmiRegistered) {
        SYSCTL_IRP_DISPOSITION disp = IrpForward;
        NTSTATUS status = BatteryClassSystemControl(
            ctx->ClassData,
            &ctx->WmiLibContext,
            WdfDeviceWdmGetDeviceObject(Device),
            Irp,
            &disp
        );
        if (disp == IrpProcessed) {
            return status;
        }
        if (disp == IrpNotCompleted) {
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return status;
        }
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
}

static VOID UkeBattEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    if (IoControlCode == IOCTL_UKE_BATTERY_GET_DIAG) {
        UKE_BATTERY_DIAG *outDiag = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_BATTERY_DIAG), (PVOID *)&outDiag, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->DataLock, NULL);
            *outDiag = ctx->Snapshot.Diag;
            outDiag->CapacityMwh = UkeBattSnapshotCapacity(&ctx->Snapshot);
            WdfWaitLockRelease(ctx->DataLock);
            info = sizeof(UKE_BATTERY_DIAG);
            status = STATUS_SUCCESS;
        }
    } else if (IoControlCode == IOCTL_UKE_BATTERY_SET_POLICY) {
        UKE_BATTERY_POLICY *inPol = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(UKE_BATTERY_POLICY), (PVOID *)&inPol, NULL);
        if (NT_SUCCESS(status)) {
            if (inPol->ChargeSpeedMode <= UKE_CHG_SPEED_TURBO &&
                (inPol->ChargeLimitPct == 0U || (inPol->ChargeLimitPct >= 60U && inPol->ChargeLimitPct <= 95U))) {
                WdfWaitLockAcquire(ctx->DataLock, NULL);
                ctx->ChargeSpeedMode = inPol->ChargeSpeedMode;
                ctx->ChargeLimitPct = inPol->ChargeLimitPct;
                (void)InterlockedExchange(&ctx->PolicyChanged, 1L);
                WdfWaitLockRelease(ctx->DataLock);
                UkeBattQueuePoll(ctx);
                status = STATUS_SUCCESS;
            } else {
                status = STATUS_INVALID_PARAMETER;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_BATTERY_GET_POLICY) {
        UKE_BATTERY_POLICY *outPol = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_BATTERY_POLICY), (PVOID *)&outPol, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->DataLock, NULL);
            outPol->Version = 1U;
            outPol->ChargeSpeedMode = ctx->ChargeSpeedMode;
            outPol->ChargeLimitPct = ctx->ChargeLimitPct;
            outPol->LimitPaused = ctx->ChargeLimitPaused;
            WdfWaitLockRelease(ctx->DataLock);
            info = sizeof(UKE_BATTERY_POLICY);
            status = STATUS_SUCCESS;
        }
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

static NTSTATUS UkeBattEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);
    BATTERY_MINIPORT_INFO_V1_1 bmi;
    PVOID classData = NULL;
    uke_u8 regByte = 0U;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    RtlZeroMemory(&ctx->Diag, sizeof(ctx->Diag));
    RtlZeroMemory(&ctx->FilterState, sizeof(ctx->FilterState));
    ctx->Diag.Version = UKE_BATTERY_DIAG_VERSION;
    ctx->Diag.BclApid = 0xFFFFFFFFU;
    ctx->Diag.BclOwner = 0xFFU;
    ctx->BatteryTag = 1U;
    ctx->LearnedFullMwh = 0U;
    ctx->LearnedDesignMwh = 0U;
    ctx->LastNotifiedTag = BATTERY_TAG_INVALID;
    ctx->LastNotifiedPower = 0U;
    ctx->LastNotifiedCapacity = 0U;
    ctx->NotifyActive = FALSE;
    ctx->PollCount = 0ULL;

    status = WdfFdoQueryForInterface(
        Device,
        &GUID_UKE_SPMI_BUS_INTERFACE,
        (PINTERFACE)&ctx->SpmiIf,
        (USHORT)sizeof(ctx->SpmiIf),
        UKE_SPMI_BUS_INTERFACE_VERSION,
        NULL
    );
    if (!NT_SUCCESS(status)) {
        UkeBattPublishTelemetry(ctx, TRUE);
        return status;
    }
    ctx->HasSpmiIf = TRUE;

    if (ctx->SpmiIf.FindApid != NULL) {
        ULONG apid = 0xFFFFFFFFU;
        UINT8 owner = 0xFFU;
        if (NT_SUCCESS(ctx->SpmiIf.FindApid(
                ctx->SpmiIf.InterfaceHeader.Context,
                UKE_BCL_SID,
                UKE_BCL_PERIPH,
                &apid,
                &owner))) {
            ctx->Diag.BclApid = apid;
            ctx->Diag.BclOwner = (uke_u32)owner;
        }
    }

    if (NT_SUCCESS(UkeBattReadRegBytes(ctx, UKE_BCL_REG_DIG_MINOR, &regByte, 1U))) {
        ctx->Diag.DigMinor = regByte;
    } else {
        ctx->Diag.ReadErrors++;
    }
    if (NT_SUCCESS(UkeBattReadRegBytes(ctx, UKE_BCL_REG_DIG_MAJOR, &regByte, 1U))) {
        ctx->Diag.DigMajor = regByte;
    } else {
        ctx->Diag.ReadErrors++;
    }
    if (NT_SUCCESS(UkeBattReadRegBytes(ctx, UKE_BCL_REG_SUBTYPE, &regByte, 1U))) {
        ctx->Diag.Subtype = regByte;
    } else {
        ctx->Diag.ReadErrors++;
    }
    if (ctx->Diag.DigMajor >= 4U) {
        if (NT_SUCCESS(UkeBattReadRegBytes(ctx, UKE_BCL_REG_PARAM_1, &regByte, 1U))) {
            ctx->Diag.Param1 = regByte;
        }
        if (NT_SUCCESS(UkeBattReadRegBytes(ctx, UKE_BCL_REG_PARAM_2, &regByte, 1U))) {
            ctx->Diag.Param2 = regByte;
        }
    }

    if (ctx->DpAltModeCbObj == NULL) {
        UNICODE_STRING cbName;
        OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&cbName, L"\\Callback\\WinShengDpAltMode");
        InitializeObjectAttributes(&oa, &cbName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        (void)ExCreateCallback(&ctx->DpAltModeCbObj, &oa, TRUE, TRUE);
    }
    if (ctx->DpAltModeReqCbObj == NULL) {
        UNICODE_STRING reqName;
        OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&reqName, L"\\Callback\\WinShengDpAltModeReq");
        InitializeObjectAttributes(&oa, &reqName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&ctx->DpAltModeReqCbObj, &oa, TRUE, TRUE)) &&
            ctx->DpAltModeReqCbObj != NULL) {
            ctx->DpAltModeReqReg = ExRegisterCallback(ctx->DpAltModeReqCbObj, UkeBattDpAltModeReqCb, ctx);
        }
    }

    ctx->DiagStep = 2U;
    ctx->SocSource = UKE_SOC_NONE;
    {
        const UKE_PMIC_BATT_DATA noGlink = { 0 };
        UkeBattReadBcl(ctx, &noGlink);
    }
    ctx->Diag.CapacityMwh = ctx->SocSource == UKE_SOC_NONE ? BATTERY_UNKNOWN_CAPACITY :
        UkeBattCapacityMwh(UKE_BATT_FULL_CAP_MWH, ctx->Diag.SocPercent * 100U);
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    ctx->Snapshot.Diag = ctx->Diag;
    ctx->Snapshot.SocSource = ctx->SocSource;
    ctx->Snapshot.GlinkBacked = FALSE;
    ctx->Snapshot.FullMwh = UKE_BATT_FULL_CAP_MWH;
    ctx->Snapshot.DesignMwh = UKE_BATT_DESIGN_CAP_MWH;
    ctx->Snapshot.Cycles = UKE_BATT_CYCLE_COUNT;
    WdfWaitLockRelease(ctx->DataLock);

    RtlZeroMemory(&ctx->WmiLibContext, sizeof(ctx->WmiLibContext));
    ctx->WmiLibContext.GuidCount = 0U;
    ctx->WmiLibContext.GuidList = NULL;
    ctx->WmiLibContext.QueryWmiRegInfo = UkeBattQueryWmiRegInfo;
    ctx->WmiLibContext.QueryWmiDataBlock = UkeBattQueryWmiDataBlock;

    RtlZeroMemory(&bmi, sizeof(bmi));
    bmi.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    bmi.MinorVersion = BATTERY_CLASS_MINOR_VERSION_1;
    bmi.Context = ctx;
    bmi.QueryTag = UkeBattQueryTag;
    bmi.QueryInformation = UkeBattQueryInformation;
    bmi.SetInformation = UkeBattSetInformation;
    bmi.QueryStatus = UkeBattQueryStatus;
    bmi.SetStatusNotify = UkeBattSetStatusNotify;
    bmi.DisableStatusNotify = UkeBattDisableStatusNotify;
    bmi.Pdo = WdfDeviceWdmGetPhysicalDevice(Device);
    bmi.DeviceName = NULL;
    bmi.Fdo = WdfDeviceWdmGetDeviceObject(Device);

    status = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&bmi, &classData);
    if (NT_SUCCESS(status)) {
        ctx->ClassData = classData;
        ctx->Diag.BattcReady = 1U;
        status = IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(Device), WMIREG_ACTION_REGISTER);
        if (NT_SUCCESS(status)) {
            ctx->WmiRegistered = TRUE;
            ctx->Diag.WmiRegistered = 1U;
        }
    } else {
        UkeBattPublishTelemetry(ctx, TRUE);
        if (ctx->HasSpmiIf && ctx->SpmiIf.InterfaceHeader.InterfaceDereference != NULL) {
            ctx->SpmiIf.InterfaceHeader.InterfaceDereference(ctx->SpmiIf.InterfaceHeader.Context);
        }
        ctx->HasSpmiIf = FALSE;
        return status;
    }

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    ctx->Snapshot.Diag = ctx->Diag;
    WdfWaitLockRelease(ctx->DataLock);
    ctx->DiagStep = 3U;
    UkeBattPublishTelemetry(ctx, TRUE);
    return STATUS_SUCCESS;
}

static VOID UkeBattStopPolling(_Inout_ UKE_BATT_CTX *Ctx)
{
    KIRQL irql;

    KeAcquireSpinLock(&Ctx->PollLock, &irql);
    Ctx->PollingActive = FALSE;
    Ctx->PollWorkPending = FALSE;
    KeReleaseSpinLock(&Ctx->PollLock, irql);
    KeSetEvent(&Ctx->StopEvent, IO_NO_INCREMENT, FALSE);
    (VOID)WdfTimerStop(Ctx->PollTimer, TRUE);
    WdfWorkItemFlush(Ctx->PollWorkItem);
    UkeBattCloseAdspTarget(Ctx);
}

static NTSTATUS UkeBattEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);
    UKE_PEN_DOCK_SNAPSHOT clearedSnap;
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    UkeBattStopPolling(ctx);
    if (ctx->DisplayRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayRegistration);
        ctx->DisplayRegistration = NULL;
    }
    if (ctx->PmicNotificationRegistration != NULL) {
        ExUnregisterCallback(ctx->PmicNotificationRegistration);
        ctx->PmicNotificationRegistration = NULL;
    }
    if (ctx->PmicNotification != NULL) {
        ObDereferenceObject(ctx->PmicNotification);
        ctx->PmicNotification = NULL;
    }
    if (ctx->DpAltModeReqReg != NULL) {
        ExUnregisterCallback(ctx->DpAltModeReqReg);
        ctx->DpAltModeReqReg = NULL;
    }
    if (ctx->DpAltModeReqCbObj != NULL) {
        ObDereferenceObject(ctx->DpAltModeReqCbObj);
        ctx->DpAltModeReqCbObj = NULL;
    }
    if (ctx->DpAltModeCbObj != NULL) {
        ObDereferenceObject(ctx->DpAltModeCbObj);
        ctx->DpAltModeCbObj = NULL;
    }

    if (ctx->WmiRegistered) {
        (VOID)IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(Device), WMIREG_ACTION_DEREGISTER);
        ctx->WmiRegistered = FALSE;
        ctx->Diag.WmiRegistered = 0U;
    }
    if (ctx->ClassData != NULL) {
        (VOID)BatteryClassUnload(ctx->ClassData);
        ctx->ClassData = NULL;
        ctx->Diag.BattcReady = 0U;
    }
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    ctx->Snapshot.Diag.WmiRegistered = 0U;
    ctx->Snapshot.Diag.BattcReady = 0U;
    WdfWaitLockRelease(ctx->DataLock);
    if (ctx->HasSpmiIf) {
        if (ctx->SpmiIf.InterfaceHeader.InterfaceDereference != NULL) {
            ctx->SpmiIf.InterfaceHeader.InterfaceDereference(ctx->SpmiIf.InterfaceHeader.Context);
        }
        RtlZeroMemory(&ctx->SpmiIf, sizeof(ctx->SpmiIf));
        ctx->HasSpmiIf = FALSE;
    }

    UkePmicClearPenDockSnapshot(&clearedSnap);
    UkeBattPublishPenDockSnapshot(ctx, &clearedSnap, NULL);
    UkeBattPublishTelemetry(ctx, TRUE);
    UKE_TRACE_LIFECYCLE(g_UkeBattTrace, "ReleaseHardware", STATUS_SUCCESS, 0U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);

    /* S9: Keep D0Entry non-blocking; trigger initial SPMI/ADSP sample asynchronously on PollWorkItem. */
    KIRQL irql;
    if (ctx->PmicNotification == NULL) {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES attrs;

        RtlInitUnicodeString(&name, UKE_ADSP_PMIC_NOTIFICATION_CALLBACK);
        InitializeObjectAttributes(&attrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&ctx->PmicNotification, &attrs, TRUE, TRUE))) {
            ctx->PmicNotificationRegistration = ExRegisterCallback(ctx->PmicNotification,
                UkeBattPmicNotification, ctx);
        }
    }
    if (ctx->DisplayRegistration == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
            &kConsoleDisplayState, UkeBattDisplayChanged, ctx, &ctx->DisplayRegistration);
    }
    InterlockedExchange(&ctx->PmicRxPending, 0);
    ctx->DiagStep = 4U;
    ctx->LastCoreStartMs = 0U;
    ctx->LastMaintenanceMs = 0U;
    ctx->LastFgKickMs = 0ULL;
    ctx->LastAppliedFbBlank = 0xFFFFFFFFU;
    ctx->LastBclSampleMs = 0U;
    ctx->CoulombState.HasCurrent = 0;
    ctx->HasPrevFineSoc = FALSE;
    ctx->FineCapacityActive = FALSE;
    if (ctx->FilterState.Initialized != 0U) {
        UkeBattFilterAnchor(&ctx->FilterState, ctx->FilterState.StableSocPercent, ctx->FilterState.StablePowerState);
    }
    KeClearEvent(&ctx->StopEvent);
    KeAcquireSpinLock(&ctx->PollLock, &irql);
    ctx->PollingActive = TRUE;
    KeReleaseSpinLock(&ctx->PollLock, irql);
    UkeBattQueuePoll(ctx);
    UKE_TRACE_POWER(g_UkeBattTrace, "D0Entry", (ULONG)PreviousState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBattEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(Device);
    UKE_PEN_DOCK_SNAPSHOT clearedSnap;

    UkeBattStopPolling(ctx);
    UkePmicClearPenDockSnapshot(&clearedSnap);
    UkeBattPublishPenDockSnapshot(ctx, &clearedSnap, NULL);
    UkeBattPublishTelemetry(ctx, TRUE);
    UKE_TRACE_POWER(g_UkeBattTrace, "D0Exit", (ULONG)TargetState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static VOID UkeBattEvtPollTimer(_In_ WDFTIMER Timer)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(WdfTimerGetParentObject(Timer));
    UkeBattQueuePoll(ctx);
}

static VOID UkeBattEvtPollWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BATT_CTX ctx = UkeBattGetCtx(WdfWorkItemGetParentObject(WorkItem));
    UKE_PEN_DOCK_SNAPSHOT dockSnap;
    BOOLEAN fastchgChanged;
    BOOLEAN penChanged;
    ULONG prevPanAny = ctx->PanAnyRxCount;
    ULONG prevNotifyRx = ctx->NotifyRxCount;
    ULONG prevFresh = ctx->SocCache.CapFreshCount;
    ULONG prevMiss = ctx->SocCache.CapMissCount;
    ULONG prevFgKick = ctx->FgKickCount;
    uke_u32 prevFbBlank = ctx->LastAppliedFbBlank;
    UKE_SOC_SOURCE prevSource = ctx->SocSource;
    ULONGLONG prevPoll = ctx->PollCount;
    ULONGLONG now;
    ULONGLONG pc;
    KIRQL irql;
    BOOLEAN maintained = FALSE;
    BOOLEAN canSchedule;

    if (InterlockedExchange(&ctx->PmicRxPending, 0) != 0 && UkeBattCanUseAdsp(ctx)) {
        UkeBattDrainGlinkRx(ctx, 16U, 2U, 2U);
        if (ctx->UcsiReady && ctx->UcsiRefreshPending) {
            ctx->UcsiRefreshPending = FALSE;
            (void)UkeBattUcsiQueryStatus(ctx);
        }
    }
    UkeBattServiceCore(ctx);
    now = UkeBattNowMs();
    if (KeReadStateEvent(&ctx->StopEvent) == 0 &&
        (ctx->LastMaintenanceMs == 0U || now - ctx->LastMaintenanceMs >= UkeBattPollIntervalMs(ctx))) {
        ctx->LastMaintenanceMs = now;
        ctx->MaintainingGlink = TRUE;
        UkeBattMaintainGlink(ctx);
        ctx->MaintainingGlink = FALSE;
        maintained = TRUE;
    } else if (UkeBattCanUseAdsp(ctx) && KeReadStateEvent(&ctx->StopEvent) == 0) {
        if (UkeBattReadDisplayOff(ctx) != ctx->LastAppliedFbBlank) {
            UkeBattSyncDisplayAndFgMonitor(ctx);
        }
        if (InterlockedCompareExchange(&ctx->PolicyChanged, 0L, 0L) != 0 && UkeBattCanUseAdsp(ctx)) {
            UkeBattApplyChargePolicy(ctx);
        }
    }
    UkeBattServiceCore(ctx);
    if (KeReadStateEvent(&ctx->StopEvent) != 0) {
        goto done;
    }
    pc = ctx->PollCount;
    if (maintained) {
        WdfWaitLockAcquire(ctx->DataLock, NULL);
        if (UkeBattCanUseAdsp(ctx)) {
            ctx->Snapshot.Cycles = (ctx->PmicData.ValidMask & (1U << 7)) != 0U ?
                ctx->PmicData.Cycles : UKE_BATT_CYCLE_COUNT;
            ctx->Snapshot.TimeToEmptySec = ctx->PmicData.TimeToEmptySec;
        }
        WdfWaitLockRelease(ctx->DataLock);

        if (UkeBattCanUseAdsp(ctx)) {
            UkePmicBuildPenDockSnapshot(&ctx->PmicData, &ctx->PenDockSequence, KeQueryInterruptTime(), &dockSnap);
            UkeBattPublishPenDockSnapshot(ctx, &dockSnap, &ctx->PmicData);
        } else {
            UkePmicClearPenDockSnapshot(&dockSnap);
            UkeBattPublishPenDockSnapshot(ctx, &dockSnap, NULL);
        }
    }

    penChanged =
        ctx->PmicData.PenValidMask != ctx->LastPenValidMask ||
        ctx->PmicData.PenMacLo != ctx->LastPenMacLo ||
        ctx->PmicData.PenMacHi != ctx->LastPenMacHi ||
        ctx->PmicData.PenSoc != ctx->LastPenSoc ||
        ctx->PmicData.PenHall3 != ctx->LastPenHall3 ||
        ctx->PmicData.PenHall4 != ctx->LastPenHall4 ||
        ctx->PmicData.PenTxValidMask != ctx->LastPenTxValidMask ||
        ctx->PmicData.PenTxState != ctx->LastPenTxState ||
        ctx->PmicData.PenCharging != ctx->LastPenCharging;
    ctx->LastPenValidMask = ctx->PmicData.PenValidMask;
    ctx->LastPenMacLo = ctx->PmicData.PenMacLo;
    ctx->LastPenMacHi = ctx->PmicData.PenMacHi;
    ctx->LastPenSoc = ctx->PmicData.PenSoc;
    ctx->LastPenHall3 = ctx->PmicData.PenHall3;
    ctx->LastPenHall4 = ctx->PmicData.PenHall4;
    ctx->LastPenTxValidMask = ctx->PmicData.PenTxValidMask;
    ctx->LastPenTxState = ctx->PmicData.PenTxState;
    ctx->LastPenCharging = ctx->PmicData.PenCharging;

    fastchgChanged =
        ctx->PmicData.UsbRealType != ctx->LastPubUsbRealType ||
        ctx->PmicData.ApdoMaxWatts != ctx->LastPubApdoMaxWatts ||
        ctx->PmicData.FastchgMode != ctx->LastPubFastchgMode ||
        ctx->PmicData.PdVerified != ctx->LastPubPdVerified ||
        ctx->PmicData.SocPercent != ctx->LastPubSocPct ||
        ctx->ChargeLimitPaused != ctx->LastPubLimitPaused ||
        (ctx->PmicData.UsbOnline != 0U &&
         (ctx->PmicData.AdapterWatts > ctx->LastPubAdapterWatts + 1U ||
          ctx->LastPubAdapterWatts > ctx->PmicData.AdapterWatts + 1U));
    if (fastchgChanged || (ctx->PmicData.UsbOnline != 0U && pc != prevPoll && (pc % 2ULL) == 0ULL)) {
        ctx->LastPubUsbRealType = ctx->PmicData.UsbRealType;
        ctx->LastPubApdoMaxWatts = ctx->PmicData.ApdoMaxWatts;
        ctx->LastPubFastchgMode = ctx->PmicData.FastchgMode;
        ctx->LastPubPdVerified = ctx->PmicData.PdVerified;
        ctx->LastPubSocPct = ctx->PmicData.SocPercent;
        ctx->LastPubAdapterWatts = ctx->PmicData.AdapterWatts;
        ctx->LastPubLimitPaused = ctx->ChargeLimitPaused;
        fastchgChanged = TRUE;
    }

    if (prevPanAny != ctx->PanAnyRxCount || penChanged || fastchgChanged ||
        (pc != prevPoll && (pc <= 2ULL || (pc % 15ULL) == 0ULL))) {
        UkeBattPublishTelemetry(ctx, TRUE);
    } else if (pc != prevPoll || prevSource != ctx->SocSource || prevNotifyRx != ctx->NotifyRxCount ||
               prevFresh != ctx->SocCache.CapFreshCount || prevMiss != ctx->SocCache.CapMissCount ||
               prevFgKick != ctx->FgKickCount || prevFbBlank != ctx->LastAppliedFbBlank) {
        UkeBattPublishTelemetry(ctx, FALSE);
    }

done:
    KeAcquireSpinLock(&ctx->PollLock, &irql);
    canSchedule = ctx->PollingActive && KeReadStateEvent(&ctx->StopEvent) == 0;
    if (canSchedule && ctx->PollWorkPending) {
        ctx->PollWorkPending = FALSE;
        WdfWorkItemEnqueue(WorkItem);
    } else {
        ctx->PollWorkQueued = FALSE;
        if (canSchedule) {
            ULONGLONG age = UkeBattNowMs() - ctx->LastCoreStartMs;
            ULONG interval = UkeBattPollIntervalMs(ctx);
            ULONG delayMs = UkeBattNextPollDelayMs(age, ctx->CoreRefreshPending);
            if (!ctx->CoreRefreshPending && interval != UKE_BATT_POLL_INTERVAL_MS) {
                delayMs = age < interval ? interval - (ULONG)age : 1U;
            }
            (VOID)WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(delayMs));
        }
    }
    KeReleaseSpinLock(&ctx->PollLock, irql);
}

static NTSTATUS UkeBattEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_TIMER_CONFIG timerCfg;
    WDF_WORKITEM_CONFIG wiCfg;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDFDEVICE device;
    PUKE_BATT_CTX ctx;
    UNICODE_STRING symLink;
    NTSTATUS status;

    status = WdfDeviceInitAssignWdmIrpPreprocessCallback(
        DeviceInit,
        UkeBattEvtWdmDeviceControl,
        IRP_MJ_DEVICE_CONTROL,
        NULL,
        0U
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfDeviceInitAssignWdmIrpPreprocessCallback(
        DeviceInit,
        UkeBattEvtWdmSystemControl,
        IRP_MJ_SYSTEM_CONTROL,
        NULL,
        0U
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = UkeBattEvtPrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = UkeBattEvtReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = UkeBattEvtD0Entry;
    pnpCfg.EvtDeviceD0Exit = UkeBattEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    {
        UNICODE_STRING devName;
        RtlInitUnicodeString(&devName, L"\\Device\\UkeBattery");
        status = WdfDeviceInitAssignName(DeviceInit, &devName);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = WdfDeviceInitAssignSDDLString(DeviceInit, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_R_RES_R);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_BATT_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeBattGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    RtlInitUnicodeString(&ctx->ServicePath, WdfDriverGetRegistryPath(Driver));
    KeInitializeSpinLock(&ctx->PollLock);
    KeInitializeEvent(&ctx->StopEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&ctx->AdspRemoveEvent, NotificationEvent, FALSE);
    ctx->SocAgeMs = UKE_SOC_AGE_UNKNOWN;
    ctx->SocCache.LastRawCap = -1;
    ctx->DiagStep = 1U;
    ctx->BatteryTag = 1U;
    ctx->LastAppliedFbBlank = 0xFFFFFFFFU;
    ctx->LastAppliedThermalLevel = 0xFFFFFFFFU;
    ctx->LastAppliedNightChg = 0U;
    ctx->LastAppliedChgCtrlEn = 1U;
    UkeBattLoadPolicy(ctx);

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->DataLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, UkeBattEvtPollTimer);
    timerCfg.AutomaticSerialization = FALSE;
    timerCfg.TolerableDelay = UKE_BATT_POLL_TOLERABLE_DELAY_MS;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    attrs.ExecutionLevel = WdfExecutionLevelDispatch;
    status = WdfTimerCreate(&timerCfg, &attrs, &ctx->PollTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, UkeBattEvtPollWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->PollWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = UkeBattEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &qCfg, &attrs, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlInitUnicodeString(&symLink, L"\\DosDevices\\UkeBattery");
    (VOID)WdfDeviceCreateSymbolicLink(device, &symLink);

    UkeBattPublishTelemetry(ctx, TRUE);
    return STATUS_SUCCESS;
}

static VOID UkeBattEvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeBattTrace);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeBattTrace);
    WDF_DRIVER_CONFIG_INIT(&config, UkeBattEvtDeviceAdd);
    config.EvtDriverUnload = UkeBattEvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeBattTrace);
    }
    return status;
}
