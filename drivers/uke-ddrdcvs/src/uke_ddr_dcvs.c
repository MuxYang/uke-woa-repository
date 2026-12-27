/* SPDX-License-Identifier: MIT
 * Three-tier SM7675 DDR DCVS governor.
 *
 * It reads MC4 from AOP CmdDb, obtains the bcm_db aux data (unit/width/vcd),
 * computes the vote from the Android dcvs_fp contract:
 *     vote = freq_kHz * width / (unit / 1000)
 * and submits it through uke-soc-arb's VoteBcmByAddr interface.  The arbiter
 * holds its RscLock around every BCM/VRM/ARC TCS update, so this driver no
 * longer writes RPMh TCS registers directly.
 *
 * A system thread samples the SM7675 DDR bwmon5 hardware every ~200 ms and
 * maps the measured DDR bandwidth to 3194 / 3690 / 4237 MHz tiers.
 */
#include <ntddk.h>
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "uke_ddr_dcvs_logic.h"

#define UKE_DDR_CMDDB_PHYS   0x81C60000ULL
#define UKE_DDR_CMDDB_SIZE   0x00020000U
#define UKE_DDR_MCCC_PHYS    0x240BA000ULL
#define UKE_DDR_MCCC_SIZE    0x00001000U
#define UKE_DDR_MCCC_OFFSET  0x50U

#define UKE_DDR_CMDDB_MAGIC      0x0C0330DBU
#define UKE_DDR_CMDDB_HDR_SIZE   0x0090U

#define IOCTL_UKE_DDR_GET_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801U, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_UKE_DDR_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802U, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_UKE_DDR_SET_FORCE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803U, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define UKE_DDR_LOW_FREQ_KHZ    1555000UL
#define UKE_DDR_MID_FREQ_KHZ    3194000UL
#define UKE_DDR_HIGH_FREQ_KHZ   4224000UL
#define UKE_DDR_UP_CONFIRM_SAMPLES      2UL
#define UKE_DDR_DOWN_CONFIRM_SAMPLES    6UL

#define UKE_DDR_BWMON_PHYS      0x24091000ULL
#define UKE_DDR_BWMON_SIZE      0x00001000U

typedef struct _UKE_DDR_INFO {
    ULONG    NtStatus;
    ULONG    Mc4Addr;
    ULONG    AuxLen;
    ULONG    UnitRaw;
    ULONG    Unit;
    ULONG    Width;
    ULONG    Vcd;
    ULONG    PeriodPs;
    ULONG    Mhz;
    ULONG    Reserved0;
    ULONGLONG Hz;
    ULONG    Aux[2];
} UKE_DDR_INFO, *PUKE_DDR_INFO;

typedef struct _UKE_DDR_VOTE_REQ {
    ULONG FreqKHz;
    ULONG Reserved;
} UKE_DDR_VOTE_REQ, *PUKE_DDR_VOTE_REQ;

typedef struct _UKE_DDR_VOTE_RESULT {
    ULONG NtStatus;
    ULONG Vote;
    ULONG PeriodBefore;
    ULONG PeriodAfter;
    ULONG MhzBefore;
    ULONG MhzAfter;
    ULONG FreqKHz;
    ULONG Reserved;
} UKE_DDR_VOTE_RESULT, *PUKE_DDR_VOTE_RESULT;

typedef struct _UKE_DDR_GOV_STATUS {
    ULONG    BandwidthMBps;
    ULONG    BandwidthRawMBps;
    ULONG    State;
    ULONG    ForceMode;
    ULONG    Vote;
    ULONG    PeriodPs;
    ULONG    MHz;
    ULONG    LastNtStatus;
    ULONG    UpStreak;
    ULONG    DownStreak;
    ULONG    Samples;
    ULONG    Switches;
    ULONG    Reasserts;
    ULONG    Reserved0;
    ULONG    ArbInitStatus;
    ULONG    ArbInitFailStep;
    ULONGLONG Hz;
} UKE_DDR_GOV_STATUS, *PUKE_DDR_GOV_STATUS;

/* {554B4502-4444-5252-0000-00000000000B} */
static const GUID GUID_UKE_ARB_CLIENT_DDR = {
    0x554B4502U, 0x4444U, 0x5252U,
    { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x0BU }
};

static PVOID g_CmdDbBase;
static PVOID g_McccBase;
static PVOID g_BwmonBase;
static UKE_ARB_CLIENT_SESSION g_Arb;
static KMUTEX g_StateLock;
static volatile ULONG g_ForceMode;
static ULONG g_State;
static ULONG g_BandwidthMBps;
static ULONG g_BandwidthRawMBps;
static ULONG g_Vote;
static ULONG g_PeriodPs;
static ULONG g_MHz;
static ULONG g_LastNtStatus;
static ULONG g_UpStreak;
static ULONG g_DownStreak;
static ULONG g_Samples;
static ULONG g_Switches;
static ULONG g_Reasserts;
static ULONG g_ArbInitStatus;
static ULONG g_ArbInitFailStep;

static __forceinline ULONG UkeDdrRd32(PVOID base, ULONG off)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)base + off));
}

static ULONG UkeDdrStatusU(NTSTATUS status)
{
    union {
        NTSTATUS S;
        ULONG U;
    } v;
    v.S = status;
    return v.U;
}

static __forceinline USHORT UkeDdrCmdDbRd16(ULONG off)
{
    const volatile UCHAR *p = (const volatile UCHAR *)g_CmdDbBase;
    return (USHORT)((USHORT)p[off] | ((USHORT)p[off + 1U] << 8U));
}

static __forceinline ULONG UkeDdrCmdDbRd32(ULONG off)
{
    const volatile UCHAR *p = (const volatile UCHAR *)g_CmdDbBase;
    return (ULONG)p[off] |
           ((ULONG)p[off + 1U] << 8U) |
           ((ULONG)p[off + 2U] << 16U) |
           ((ULONG)p[off + 3U] << 24U);
}

static ULONG UkeDdrMhzFromPeriod(ULONG period)
{
    ULONGLONG hz;

    if (period == 0U) {
        return 0U;
    }
    hz = 1000000000000ULL / (ULONGLONG)period;
    return (ULONG)(hz / 1000000ULL);
}

static __forceinline ULONG UkeDdrBwRd(ULONG off)
{
    return READ_REGISTER_ULONG((PULONG)((PUCHAR)g_BwmonBase + off));
}

static __forceinline VOID UkeDdrBwWr(ULONG off, ULONG val)
{
    WRITE_REGISTER_ULONG((PULONG)((PUCHAR)g_BwmonBase + off), val);
}

/*
 * bwmon5 MON3 setup matching the downstream Linux start_bw_hwmon3 path.
 * Interrupts stay disabled; the governor polls the zone maximum once per
 * sampling window and reprograms/clears the monitor for the next window.
 */
static VOID UkeDdrBwConfigure(VOID)
{
    UkeDdrBwWr(0x0CU, 0U);           /* MON3_INT_EN */
    UkeDdrBwWr(0x10U, 0U);           /* MON3_EN */
    UkeDdrBwWr(0x14U, 1U);           /* MON3_CLEAR */
    UkeDdrBwWr(0x14U, 0U);
    UkeDdrBwWr(0x08U, 0x0FU);        /* MON3_INT_CLR */
    UkeDdrBwWr(0x08U, 0U);
    UkeDdrBwWr(0x20U, 960000U);      /* MON3_SW: 50 ms @ 19.2 MHz */
    UkeDdrBwWr(0x24U, 32000U);       /* MON3_THRES_HI */
    UkeDdrBwWr(0x28U, 16000U);       /* MON3_THRES_MED */
    UkeDdrBwWr(0x2CU, 0U);           /* MON3_THRES_LO */
    UkeDdrBwWr(0x30U, 0x95092501U);  /* MON3_ZONE_ACTIONS */
    UkeDdrBwWr(0x34U, 0x0103FFFFU);  /* MON3_ZONE_CNT_THRES */
    KeMemoryBarrier();
    UkeDdrBwWr(0x10U, 1U);           /* MON3_EN */
    KeMemoryBarrier();
}

static ULONG UkeDdrBwSampleMBps(VOID)
{
    ULONG i;
    ULONG maxCount = 0U;

    for (i = 0U; i < 4U; ++i) {
        ULONG v = UkeDdrBwRd(0x44U + i * 4U); /* MON3_ZONE_MAX[i] */
        if (v > maxCount) {
            maxCount = v;
        }
    }
    return UkeDdrBwCountToMBps(maxCount);
}

static NTSTATUS UkeDdrFindMc4(
    ULONG *outAddr,
    UCHAR *outAux,
    ULONG *outAuxLen
)
{
    UCHAR key[8] = { 0 };
    ULONG slv;
    ULONG k;

    if (g_CmdDbBase == NULL || outAddr == NULL || outAux == NULL ||
        outAuxLen == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (UkeDdrCmdDbRd32(4U) != UKE_DDR_CMDDB_MAGIC) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    key[0] = 'M';
    key[1] = 'C';
    key[2] = '4';

    for (slv = 0U; slv < 8U; ++slv) {
        ULONG hdr = 0x08U + (slv * 0x10U);
        USHORT slvId = UkeDdrCmdDbRd16(hdr + 0U);
        USHORT hdrOffset = UkeDdrCmdDbRd16(hdr + 2U);
        USHORT dataOffset = UkeDdrCmdDbRd16(hdr + 4U);
        USHORT cnt = UkeDdrCmdDbRd16(hdr + 6U);
        ULONG e;

        if (slvId == 0U || cnt == 0U) {
            continue;
        }
        for (e = 0U; e < (ULONG)cnt; ++e) {
            ULONG entOff = UKE_DDR_CMDDB_HDR_SIZE + (ULONG)hdrOffset +
                           (e * 0x18U);
            BOOLEAN match = TRUE;

            if (entOff + 0x18U > UKE_DDR_CMDDB_SIZE) {
                break;
            }
            for (k = 0U; k < 8U; ++k) {
                if (((const volatile UCHAR *)g_CmdDbBase)[entOff + k] != key[k]) {
                    match = FALSE;
                    break;
                }
            }
            if (match) {
                ULONG addr = UkeDdrCmdDbRd32(entOff + 0x10U);
                USHORT auxLen = UkeDdrCmdDbRd16(entOff + 0x14U);
                USHORT auxOff = UkeDdrCmdDbRd16(entOff + 0x16U);
                ULONG dataBase = UKE_DDR_CMDDB_HDR_SIZE +
                                 (ULONG)dataOffset + (ULONG)auxOff;
                ULONG copyLen = (auxLen > 64U) ? 64U : (ULONG)auxLen;
                ULONG i;

                if (dataBase + copyLen > UKE_DDR_CMDDB_SIZE) {
                    return STATUS_DEVICE_DATA_ERROR;
                }
                RtlZeroMemory(outAux, 64U);
                for (i = 0U; i < copyLen; ++i) {
                    outAux[i] = ((const volatile UCHAR *)g_CmdDbBase)[dataBase + i];
                }
                *outAddr = addr;
                *outAuxLen = (ULONG)auxLen;
                return STATUS_SUCCESS;
            }
        }
    }
    return STATUS_NOT_FOUND;
}

static NTSTATUS UkeDdrGetInfo(PVOID outBuf)
{
    PUKE_DDR_INFO info = (PUKE_DDR_INFO)outBuf;
    UCHAR aux[64];
    ULONG auxLen = 0U;
    ULONG addr = 0U;
    NTSTATUS status;
    ULONG unitRaw, unit, width, vcd, period;
    ULONGLONG hz;

    RtlZeroMemory(info, sizeof(*info));
    RtlZeroMemory(aux, sizeof(aux));
    status = UkeDdrFindMc4(&addr, aux, &auxLen);
    info->NtStatus = UkeDdrStatusU(status);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (auxLen != 8U) {
        info->NtStatus = UkeDdrStatusU(STATUS_DEVICE_DATA_ERROR);
        return STATUS_DEVICE_DATA_ERROR;
    }

    unitRaw = (ULONG)aux[0] |
              ((ULONG)aux[1] << 8U) |
              ((ULONG)aux[2] << 16U) |
              ((ULONG)aux[3] << 24U);
    width = (ULONG)aux[4] | ((ULONG)aux[5] << 8U);
    vcd = (ULONG)aux[6];
    unit = unitRaw / 1000U;
    period = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
    hz = (period != 0U) ? (1000000000000ULL / (ULONGLONG)period) : 0ULL;

    info->Mc4Addr = addr;
    info->AuxLen = auxLen;
    info->UnitRaw = unitRaw;
    info->Unit = unit;
    info->Width = width;
    info->Vcd = vcd;
    info->PeriodPs = period;
    info->Mhz = (ULONG)(hz / 1000000ULL);
    info->Hz = hz;
    info->Aux[0] = (ULONG)aux[0] |
                   ((ULONG)aux[1] << 8U) |
                   ((ULONG)aux[2] << 16U) |
                   ((ULONG)aux[3] << 24U);
    info->Aux[1] = (ULONG)aux[4] |
                   ((ULONG)aux[5] << 8U) |
                   ((ULONG)aux[6] << 16U) |
                   ((ULONG)aux[7] << 24U);
    info->NtStatus = UkeDdrStatusU(STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeDdrVote(PVOID inBuf, PVOID outBuf)
{
    PUKE_DDR_VOTE_REQ req = (PUKE_DDR_VOTE_REQ)inBuf;
    PUKE_DDR_VOTE_RESULT res = (PUKE_DDR_VOTE_RESULT)outBuf;
    UCHAR aux[64];
    ULONG auxLen = 0U;
    ULONG addr = 0U;
    NTSTATUS status;
    ULONG unitRaw, unit, width;
    ULONGLONG vote64;
    ULONG vote;
    ULONG periodBefore, periodAfter;
    ULONG freqKHz;

    if (req == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    /* METHOD_BUFFERED uses one SystemBuffer for input and output. */
    freqKHz = req->FreqKHz;
    RtlZeroMemory(res, sizeof(*res));
    res->FreqKHz = freqKHz;
    RtlZeroMemory(aux, sizeof(aux));
    status = UkeDdrFindMc4(&addr, aux, &auxLen);
    res->NtStatus = UkeDdrStatusU(status);
    if (!NT_SUCCESS(status) || auxLen != 8U) {
        res->NtStatus = UkeDdrStatusU(STATUS_DEVICE_DATA_ERROR);
        return STATUS_SUCCESS;
    }
    unitRaw = (ULONG)aux[0] |
              ((ULONG)aux[1] << 8U) |
              ((ULONG)aux[2] << 16U) |
              ((ULONG)aux[3] << 24U);
    width = (ULONG)aux[4] | ((ULONG)aux[5] << 8U);
    unit = unitRaw / 1000U;
    if (unit == 0U || width == 0U) {
        res->NtStatus = UkeDdrStatusU(STATUS_DEVICE_DATA_ERROR);
        return STATUS_SUCCESS;
    }
    vote64 = ((ULONGLONG)freqKHz * (ULONGLONG)width) / (ULONGLONG)unit;
    if (vote64 > 0x3FFFULL) {
        res->NtStatus = UkeDdrStatusU(STATUS_INVALID_PARAMETER);
        return STATUS_SUCCESS;
    }
    vote = (ULONG)vote64;
    res->Vote = vote;
    periodBefore = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
    res->PeriodBefore = periodBefore;
    res->MhzBefore = UkeDdrMhzFromPeriod(periodBefore);

    status = UkeArbVoteBcmByAddr(&g_Arb, addr, 0U, vote);
    res->NtStatus = UkeDdrStatusU(status);
    if (NT_SUCCESS(status)) {
        KeStallExecutionProcessor(5000U);
        periodAfter = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
        res->PeriodAfter = periodAfter;
        res->MhzAfter = UkeDdrMhzFromPeriod(periodAfter);
    } else {
        res->PeriodAfter = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
        res->MhzAfter = UkeDdrMhzFromPeriod(res->PeriodAfter);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeDdrApplyState(ULONG tier)
{
    UKE_DDR_VOTE_REQ req;
    UKE_DDR_VOTE_RESULT res;
    NTSTATUS lockStatus;
    NTSTATUS result = STATUS_SUCCESS;
    ULONG freqKHz;

    if (tier > 2U) {
        return STATUS_INVALID_PARAMETER;
    }

    lockStatus = KeWaitForSingleObject(
        &g_StateLock, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(lockStatus)) {
        return lockStatus;
    }
    RtlZeroMemory(&req, sizeof(req));
    RtlZeroMemory(&res, sizeof(res));
    if (tier == 2U) {
        freqKHz = UKE_DDR_HIGH_FREQ_KHZ;
    } else if (tier == 1U) {
        freqKHz = UKE_DDR_MID_FREQ_KHZ;
    } else {
        freqKHz = UKE_DDR_LOW_FREQ_KHZ;
    }
    req.FreqKHz = freqKHz;
    (VOID)UkeDdrVote(&req, &res);
    g_LastNtStatus = res.NtStatus;
    if (res.NtStatus == 0U) {
        if (tier != g_State) {
            g_Switches++;
        }
        g_State = tier;
        g_Vote = res.Vote;
        g_PeriodPs = res.PeriodAfter;
        g_MHz = res.MhzAfter;
    } else {
        result = STATUS_UNSUCCESSFUL;
    }
    KeReleaseMutex(&g_StateLock, FALSE);
    return result;
}

static VOID UkeDdrCheckPeriod(ULONG *mismatchStreak)
{
    ULONG period;
    NTSTATUS status;

    if (mismatchStreak == NULL || g_PeriodPs == 0U) {
        return;
    }
    period = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
    if (period == g_PeriodPs) {
        *mismatchStreak = 0U;
        return;
    }
    (*mismatchStreak)++;
    if (*mismatchStreak < 3U) {
        return;
    }
    status = UkeDdrApplyState(g_State);
    if (NT_SUCCESS(status)) {
        g_Reasserts++;
        *mismatchStreak = 0U;
    }
}

static VOID UkeDdrGetStatus(PVOID outBuf)
{
    PUKE_DDR_GOV_STATUS s = (PUKE_DDR_GOV_STATUS)outBuf;
    NTSTATUS lockStatus;
    ULONG period;

    RtlZeroMemory(s, sizeof(*s));
    lockStatus = KeWaitForSingleObject(
        &g_StateLock, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(lockStatus)) {
        s->LastNtStatus = UkeDdrStatusU(lockStatus);
        return;
    }
    s->BandwidthMBps = g_BandwidthMBps;
    s->BandwidthRawMBps = g_BandwidthRawMBps;
    s->State = g_State;
    s->ForceMode = g_ForceMode;
    s->Vote = g_Vote;
    s->LastNtStatus = g_LastNtStatus;
    s->UpStreak = g_UpStreak;
    s->DownStreak = g_DownStreak;
    s->Samples = g_Samples;
    s->Switches = g_Switches;
    s->Reasserts = g_Reasserts;
    s->ArbInitStatus = g_ArbInitStatus;
    s->ArbInitFailStep = g_ArbInitFailStep;
    period = UkeDdrRd32(g_McccBase, UKE_DDR_MCCC_OFFSET);
    s->PeriodPs = period;
    s->MHz = UkeDdrMhzFromPeriod(period);
    s->Hz = (period != 0U) ?
            (1000000000000ULL / (ULONGLONG)period) : 0ULL;
    KeReleaseMutex(&g_StateLock, FALSE);
}

static NTSTATUS UkeDdrSetForce(ULONG mode)
{
    if (mode > 3U) {
        return STATUS_INVALID_PARAMETER;
    }
    g_ForceMode = mode;
    if (mode == 1U) {
        return UkeDdrApplyState(0U);
    }
    if (mode == 2U) {
        return UkeDdrApplyState(1U);
    }
    if (mode == 3U) {
        return UkeDdrApplyState(2U);
    }
    return STATUS_SUCCESS;
}

static VOID UkeDdrGovThread(PVOID Context)
{
    ULONG upStreak = 0U;
    ULONG downStreak = 0U;
    ULONG periodMismatchStreak = 0U;
    LARGE_INTEGER sampleDelay;
    LARGE_INTEGER cycleDelay;

    UNREFERENCED_PARAMETER(Context);
    sampleDelay.QuadPart = -1000000LL; /* 100 ms */
    cycleDelay.QuadPart = -1000000LL;

    for (;;) {
        ULONG rawMBps;
        ULONG forceMode;
        ULONG current;
        ULONG target;
        ULONG avgMBps;

        UkeDdrBwConfigure();
        KeDelayExecutionThread(KernelMode, FALSE, &sampleDelay);
        rawMBps = UkeDdrBwSampleMBps();
        g_BandwidthRawMBps = rawMBps;
        g_BandwidthMBps = UkeDdrNextAvgMBps(
            g_BandwidthMBps, rawMBps, g_Samples == 0U);
        g_Samples++;

        forceMode = g_ForceMode;
        if (forceMode >= 1U && forceMode <= 3U) {
            target = forceMode - 1U;
            if (g_State != target) {
                (VOID)UkeDdrApplyState(target);
            }
            UkeDdrCheckPeriod(&periodMismatchStreak);
            KeDelayExecutionThread(KernelMode, FALSE, &cycleDelay);
            continue;
        }

        avgMBps = g_BandwidthMBps;
        current = g_State;
        target = UkeDdrNextState(current, avgMBps);

        if (target > current) {
            upStreak++;
            downStreak = 0U;
            if (upStreak >= UKE_DDR_UP_CONFIRM_SAMPLES) {
                (VOID)UkeDdrApplyState(target);
                upStreak = 0U;
            }
        } else if (target < current) {
            downStreak++;
            upStreak = 0U;
            if (downStreak >= UKE_DDR_DOWN_CONFIRM_SAMPLES) {
                (VOID)UkeDdrApplyState(target);
                downStreak = 0U;
            }
        } else {
            upStreak = 0U;
            downStreak = 0U;
        }
        g_UpStreak = upStreak;
        g_DownStreak = downStreak;
        UkeDdrCheckPeriod(&periodMismatchStreak);
        KeDelayExecutionThread(KernelMode, FALSE, &cycleDelay);
    }
}

static NTSTATUS UkeDdrCreateClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp
)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeDdrDeviceControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp
)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen = stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID inBuf = Irp->AssociatedIrp.SystemBuffer;
    PVOID outBuf = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (code == IOCTL_UKE_DDR_GET_INFO) {
        if (outLen < sizeof(UKE_DDR_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            (VOID)UkeDdrGetInfo(outBuf);
            Irp->IoStatus.Information = sizeof(UKE_DDR_INFO);
            status = STATUS_SUCCESS;
        }
    } else if (code == IOCTL_UKE_DDR_GET_STATUS) {
        if (outLen < sizeof(UKE_DDR_GOV_STATUS)) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            UkeDdrGetStatus(outBuf);
            Irp->IoStatus.Information = sizeof(UKE_DDR_GOV_STATUS);
            status = STATUS_SUCCESS;
        }
    } else if (code == IOCTL_UKE_DDR_SET_FORCE) {
        if (inLen < sizeof(ULONG)) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            status = UkeDdrSetForce(*(PULONG)inBuf);
        }
    }
    Irp->IoStatus.Status = status;
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Information = 0;
    }
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

NTSTATUS DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
)
{
    UNICODE_STRING devName;
    UNICODE_STRING symLink;
    PDEVICE_OBJECT device = NULL;
    PHYSICAL_ADDRESS pa;
    NTSTATUS status;
    HANDLE threadHandle = NULL;
    ULONG arbFailStep = 0U;
    NTSTATUS arbRawStatus = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(RegistryPath);

    pa.QuadPart = (LONGLONG)UKE_DDR_CMDDB_PHYS;
    g_CmdDbBase = MmMapIoSpaceEx(pa, UKE_DDR_CMDDB_SIZE,
                                PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)UKE_DDR_MCCC_PHYS;
    g_McccBase = MmMapIoSpaceEx(pa, UKE_DDR_MCCC_SIZE,
                                PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)UKE_DDR_BWMON_PHYS;
    g_BwmonBase = MmMapIoSpaceEx(pa, UKE_DDR_BWMON_SIZE,
                                 PAGE_READWRITE | PAGE_NOCACHE);
    if (g_CmdDbBase == NULL || g_McccBase == NULL || g_BwmonBase == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto fail;
    }
    KeInitializeMutex(&g_StateLock, 0U);
    status = UkeArbClientConnectEx(
        &g_Arb, &GUID_UKE_ARB_CLIENT_DDR, "uke-ddr-dcvs",
        &arbFailStep, &arbRawStatus);
    g_ArbInitStatus = UkeDdrStatusU(arbRawStatus);
    g_ArbInitFailStep = arbFailStep;

    RtlInitUnicodeString(&devName, L"\\Device\\UkeDdrDcvs");
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\UkeDdrDcvs");
    status = IoCreateDevice(DriverObject, 0, &devName, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }
    device->Flags |= DO_BUFFERED_IO;
    DriverObject->MajorFunction[IRP_MJ_CREATE] = UkeDdrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = UkeDdrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = UkeDdrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = UkeDdrDeviceControl;
    status = IoCreateSymbolicLink(&symLink, &devName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(device);
        goto fail;
    }
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    if (g_Arb.Connected) {
        (VOID)UkeDdrApplyState(0U);
    }
    status = PsCreateSystemThread(
        &threadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
        UkeDdrGovThread, NULL);
    if (!NT_SUCCESS(status)) {
        IoDeleteSymbolicLink(&symLink);
        IoDeleteDevice(device);
        goto fail;
    }
    ZwClose(threadHandle);
    return STATUS_SUCCESS;

fail:
    if (g_BwmonBase != NULL) MmUnmapIoSpace(g_BwmonBase, UKE_DDR_BWMON_SIZE);
    if (g_McccBase != NULL) MmUnmapIoSpace(g_McccBase, UKE_DDR_MCCC_SIZE);
    if (g_CmdDbBase != NULL) MmUnmapIoSpace(g_CmdDbBase, UKE_DDR_CMDDB_SIZE);
    g_BwmonBase = NULL;
    g_McccBase = NULL;
    g_CmdDbBase = NULL;
    return status;
}
