// SPDX-License-Identifier: MIT
#include "uke_spmi_hw.h"

/*
 * Dual-collection HID descriptor verified against inbox buttonconverter.sys (0x0C225..0x0C260):
 *  - Report ID 1: Consumer Control (0x0C/0x01) -> Volume Increment (0xE9), Volume Decrement (0xEA)
 *  - Report ID 2: Generic Desktop System Control (0x01/0x80) -> System Power Down (0x81)
 */
const uke_u8 g_UkeSpmiButtonsHidDescriptor[UKE_SPMI_BTN_HID_DESC_LEN] = {
    0x05U, 0x0CU,       /* Usage Page (Consumer Devices) */
    0x09U, 0x01U,       /* Usage (Consumer Control) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x01U,       /*   Report ID (1) */
    0x09U, 0xE9U,       /*   Usage (Volume Increment) */
    0x09U, 0xEAU,       /*   Usage (Volume Decrement) */
    0x15U, 0x00U,       /*   Logical Minimum (0) */
    0x25U, 0x01U,       /*   Logical Maximum (1) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x02U,       /*   Report Count (2) */
    0x81U, 0x02U,       /*   Input (Data, Variable, Absolute) */
    0x95U, 0x06U,       /*   Report Count (6) */
    0x81U, 0x03U,       /*   Input (Constant, Variable, Absolute) */
    0xC0U,              /* End Collection */

    0x05U, 0x01U,       /* Usage Page (Generic Desktop) */
    0x09U, 0x80U,       /* Usage (System Control) */
    0xA1U, 0x01U,       /* Collection (Application) */
    0x85U, 0x02U,       /*   Report ID (2) */
    0x09U, 0x81U,       /*   Usage (System Power Down) */
    0x15U, 0x00U,       /*   Logical Minimum (0) */
    0x25U, 0x01U,       /*   Logical Maximum (1) */
    0x75U, 0x01U,       /*   Report Size (1) */
    0x95U, 0x01U,       /*   Report Count (1) */
    0x81U, 0x02U,       /*   Input (Data, Variable, Absolute) */
    0x95U, 0x07U,       /*   Report Count (7) */
    0x81U, 0x03U,       /*   Input (Constant, Variable, Absolute) */
    0xC0U               /* End Collection */
};

static uke_u32 UkeSpmiPackBytesLe(const uke_u8 *buf, uke_u32 count)
{
    uke_u32 word = 0U;
    uke_u32 i;

    for (i = 0U; i < count; ++i) {
        word |= ((uke_u32)buf[i]) << (i * 8U);
    }
    return word;
}

static void UkeSpmiUnpackBytesLe(uke_u32 word, uke_u8 *outBuf, uke_u32 count)
{
    uke_u32 i;

    for (i = 0U; i < count; ++i) {
        outBuf[i] = (uke_u8)((word >> (i * 8U)) & 0xFFU);
    }
}

static UKE_SPMI_STATUS UkeSpmiWaitForDone(
    UKE_SPMI_BUS *bus,
    UKE_SPMI_REGION region,
    uke_u32 baseOff
)
{
    uke_u32 statusOff = baseOff + UKE_SPMI_REG_STATUS;
    uke_u32 timeoutUs = (bus->TimeoutUs != 0U) ? bus->TimeoutUs : UKE_SPMI_POLL_TIMEOUT_US;
    uke_u32 iter;
    uke_u32 raw = 0U;

    for (iter = 0U; iter < timeoutUs; ++iter) {
        raw = bus->Ops.Read32(bus->OpsCtx, region, statusOff);
        bus->LastRawStatus = raw;

        if (raw == 0xFFFFFFFFU) {
            bus->LastOpStatus = UKE_SPMI_ERR_FAILED;
            return UKE_SPMI_ERR_FAILED;
        }

        /* spmi-pmic-arb.ko 0x15f8: check DONE (BIT(0)) before decoding error bits */
        if ((raw & UKE_SPMI_STATUS_DONE) != 0U) {
            if ((raw & UKE_SPMI_STATUS_DENIED) != 0U) {
                bus->LastOpStatus = UKE_SPMI_ERR_DENIED;
                return UKE_SPMI_ERR_DENIED;
            }
            if ((raw & UKE_SPMI_STATUS_FAILURE) != 0U) {
                bus->LastOpStatus = UKE_SPMI_ERR_FAILED;
                return UKE_SPMI_ERR_FAILED;
            }
            if ((raw & UKE_SPMI_STATUS_DROPPED) != 0U) {
                bus->LastOpStatus = UKE_SPMI_ERR_DROPPED;
                return UKE_SPMI_ERR_DROPPED;
            }
            bus->LastOpStatus = UKE_SPMI_OK;
            return UKE_SPMI_OK;
        }

        if ((raw & UKE_SPMI_STATUS_DROPPED) != 0U) {
            bus->LastOpStatus = UKE_SPMI_ERR_DROPPED;
            return UKE_SPMI_ERR_DROPPED;
        }

        if (bus->Ops.DelayUs != 0 && (iter + 1U) < timeoutUs) {
            bus->Ops.DelayUs(bus->OpsCtx, 1U);
        }
    }

    bus->LastOpStatus = UKE_SPMI_ERR_TIMEOUT;
    return UKE_SPMI_ERR_TIMEOUT;
}

uke_u32 UkeSpmiBuildCmd(uke_u8 op, uke_u8 prio, uke_u8 regOff, uke_u32 byteLen)
{
    uke_u32 clampedLen = byteLen;

    if (clampedLen == 0U) {
        clampedLen = 1U;
    } else if (clampedLen > UKE_SPMI_MAX_CHUNK_BYTES) {
        clampedLen = UKE_SPMI_MAX_CHUNK_BYTES;
    }

    return (((uke_u32)(op & 0x1FU)) << 27U) |
           ((prio != 0U) ? (1U << 26U) : 0U) |
           (((uke_u32)regOff) << 4U) |
           ((clampedLen - 1U) & 0x07U);
}

UKE_SPMI_STATUS UkeSpmiBusInit(
    UKE_SPMI_BUS *bus,
    uke_u8 ee,
    uke_u32 maxApids,
    uke_u32 coreSpanBytes,
    uke_u32 cnfgSpanBytes,
    uke_u32 obsrvrSpanBytes,
    uke_u32 chnlsSpanBytes,
    const UKE_SPMI_BUS_OPS *ops,
    void *opsCtx
)
{
    uke_u32 i;
    uke_u32 coreLimit;

    if (bus == 0 || ops == 0 || ops->Read32 == 0 || ops->Write32 == 0 || ee >= UKE_SPMI_MAX_EE) {
        return UKE_SPMI_ERR_INVALID;
    }
    if (coreSpanBytes <= UKE_SPMI_CORE_APID_MAP_OFF) {
        return UKE_SPMI_ERR_BOUNDS;
    }

    coreLimit = (coreSpanBytes - UKE_SPMI_CORE_APID_MAP_OFF) / 4U;
    if (coreLimit > UKE_SPMI_HW_MAX_APIDS) {
        coreLimit = UKE_SPMI_HW_MAX_APIDS;
    }
    if (maxApids == 0U) {
        maxApids = UKE_SPMI_UEFI_MAX_APIDS;
    }
    if (maxApids > coreLimit) {
        maxApids = coreLimit;
    }
    if (maxApids == 0U) {
        return UKE_SPMI_ERR_BOUNDS;
    }

    bus->Ee = ee;
    bus->Scanned = 0U;
    bus->EnforceWriteOwner = 1U;
    bus->Reserved0 = 0U;
    bus->CoreId = 0U;
    bus->MaxApids = maxApids;
    bus->HwApidCount = 0U;
    bus->CoreSpanBytes = coreSpanBytes;
    bus->CnfgSpanBytes = cnfgSpanBytes;
    bus->ObsrvrSpanBytes = obsrvrSpanBytes;
    bus->ChnlsSpanBytes = chnlsSpanBytes;
    bus->TimeoutUs = UKE_SPMI_POLL_TIMEOUT_US;
    bus->LastRawStatus = 0U;
    bus->LastOpStatus = UKE_SPMI_OK;
    bus->Ops = *ops;
    bus->OpsCtx = opsCtx;

    for (i = 0U; i < UKE_SPMI_HW_MAX_APIDS; ++i) {
        bus->Apids[i].Ppid = 0U;
        bus->Apids[i].Owner = 0xFFU;
        bus->Apids[i].Valid = 0U;
    }

    return UKE_SPMI_OK;
}

uke_u32 UkeSpmiReadCoreId(UKE_SPMI_BUS *bus)
{
    if (bus == 0 || bus->Ops.Read32 == 0 || bus->CoreSpanBytes < 4U) {
        return 0U;
    }
    bus->CoreId = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionCore, UKE_SPMI_CORE_VERSION_REG);
    return bus->CoreId;
}

UKE_SPMI_STATUS UkeSpmiScanApids(UKE_SPMI_BUS *bus)
{
    uke_u32 apid;
    uke_u32 eeOffset;
    uke_u32 coreId;
    uke_u32 features;
    uke_u32 hwApids;
    uke_u32 scanLimit;

    if (bus == 0 || bus->Ops.Read32 == 0) {
        return UKE_SPMI_ERR_INVALID;
    }
    if (bus->CoreSpanBytes < 8U ||
        bus->CoreSpanBytes < UKE_SPMI_CORE_APID_MAP_OFF + (bus->MaxApids * 4U)) {
        return UKE_SPMI_ERR_BOUNDS;
    }

    coreId = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionCore, UKE_SPMI_CORE_VERSION_REG);
    bus->CoreId = coreId;
    if (coreId == 0xFFFFFFFFU) {
        bus->LastOpStatus = UKE_SPMI_ERR_FAILED;
        return UKE_SPMI_ERR_FAILED;
    }

    /* spmi-pmic-arb.ko 0x5d0: bound APID scan to core + 0x04 & 0x7FF when reported */
    features = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionCore, UKE_SPMI_CORE_FEATURES_REG);
    hwApids = (features == 0xFFFFFFFFU) ? 0U : (features & UKE_SPMI_FEATURES_APID_MASK);
    bus->HwApidCount = hwApids;

    scanLimit = bus->MaxApids;
    if (hwApids != 0U && hwApids < scanLimit) {
        scanLimit = hwApids;
    }

    eeOffset = ((uke_u32)bus->Ee) * UKE_SPMI_CNFG_EE_STRIDE;

    for (apid = 0U; apid < scanLimit; ++apid) {
        uke_u32 mapOff = UKE_SPMI_CORE_APID_MAP_OFF + (apid * 4U);
        uke_u32 rawEntry = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionCore, mapOff);
        uke_u16 ppid = UkeSpmiDecodePpidFromMapEntry(rawEntry);
        uke_u8 owner = 0xFFU;

        if (rawEntry == 0U || rawEntry == 0xFFFFFFFFU || ppid == 0U || ppid == 0x0FFFU) {
            bus->Apids[apid].Ppid = 0U;
            bus->Apids[apid].Owner = 0xFFU;
            bus->Apids[apid].Valid = 0U;
            continue;
        }

        if ((eeOffset + (apid * 4U) + 4U) <= bus->CnfgSpanBytes) {
            uke_u32 rawOwner = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionCnfg, eeOffset + (apid * 4U));
            owner = (uke_u8)(rawOwner & UKE_SPMI_CNFG_OWNER_MASK);
        }

        bus->Apids[apid].Ppid = ppid;
        bus->Apids[apid].Owner = owner;
        bus->Apids[apid].Valid = 1U;
    }

    for (apid = scanLimit; apid < UKE_SPMI_HW_MAX_APIDS; ++apid) {
        bus->Apids[apid].Ppid = 0U;
        bus->Apids[apid].Owner = 0xFFU;
        bus->Apids[apid].Valid = 0U;
    }

    bus->Scanned = 1U;
    bus->LastOpStatus = UKE_SPMI_OK;
    return UKE_SPMI_OK;
}

UKE_SPMI_STATUS UkeSpmiFindApid(
    UKE_SPMI_BUS *bus,
    uke_u8 sid,
    uke_u8 periphId,
    uke_u32 *outApid,
    uke_u8 *outOwner
)
{
    uke_u16 targetPpid;
    uke_u32 apid;
    uke_u32 firstMatch = UKE_SPMI_INVALID_APID;
    uke_u8 firstOwner = 0xFFU;
    UKE_SPMI_STATUS st;

    if (bus == 0 || outApid == 0 || sid > 0x0FU) {
        return UKE_SPMI_ERR_INVALID;
    }

    if (bus->Scanned == 0U) {
        st = UkeSpmiScanApids(bus);
        if (st != UKE_SPMI_OK) {
            return st;
        }
    }

    targetPpid = UkeSpmiBuildPpid(sid, periphId);
    /* Return the primary (first) valid APID matching targetPpid to avoid secondary
     * shadow entries whose CHNLS page is XPU/Stage-2 blocked from HLOS on SM7675. */
    for (apid = 0U; apid < bus->MaxApids; ++apid) {
        if (bus->Apids[apid].Valid != 0U && bus->Apids[apid].Ppid == targetPpid) {
            firstMatch = apid;
            firstOwner = bus->Apids[apid].Owner;
            break;
        }
    }

    if (firstMatch != UKE_SPMI_INVALID_APID) {
        *outApid = firstMatch;
        if (outOwner != 0) {
            *outOwner = firstOwner;
        }
        return UKE_SPMI_OK;
    }

    *outApid = UKE_SPMI_INVALID_APID;
    if (outOwner != 0) {
        *outOwner = 0xFFU;
    }
    return UKE_SPMI_ERR_NOT_FOUND;
}

static UKE_SPMI_STATUS UkeSpmiValidateApidXfer(
    UKE_SPMI_BUS *bus,
    uke_u32 apid,
    uke_u8 regOff,
    const void *buf,
    uke_u32 len
)
{
    if (bus == 0 || buf == 0 || len == 0U || apid >= bus->MaxApids ||
        bus->Ops.Read32 == 0 || bus->Ops.Write32 == 0) {
        return UKE_SPMI_ERR_INVALID;
    }
    if (((uke_u32)regOff + len) > 256U) {
        return UKE_SPMI_ERR_BOUNDS;
    }
    if (bus->HwApidCount != 0U && apid >= bus->HwApidCount) {
        bus->LastOpStatus = UKE_SPMI_ERR_BOUNDS;
        return UKE_SPMI_ERR_BOUNDS;
    }
    if (bus->Scanned != 0U && bus->Apids[apid].Valid == 0U) {
        bus->LastOpStatus = UKE_SPMI_ERR_NOT_FOUND;
        return UKE_SPMI_ERR_NOT_FOUND;
    }
    return UKE_SPMI_OK;
}

UKE_SPMI_STATUS UkeSpmiReadBytesApid(
    UKE_SPMI_BUS *bus,
    uke_u32 apid,
    uke_u8 regOff,
    uke_u8 *outBuf,
    uke_u32 len
)
{
    uke_u32 obsBase;
    uke_u32 pos = 0U;
    UKE_SPMI_STATUS st = UkeSpmiValidateApidXfer(bus, apid, regOff, outBuf, len);

    if (st != UKE_SPMI_OK) {
        return st;
    }

    obsBase = (((uke_u32)bus->Ee) * UKE_SPMI_V7_OBSRVR_EE_STRIDE) +
              (apid * UKE_SPMI_V7_OBSRVR_APID_STRIDE);
    if ((obsBase + UKE_SPMI_CHNL_REG_WINDOW) > bus->ObsrvrSpanBytes) {
        bus->LastOpStatus = UKE_SPMI_ERR_BOUNDS;
        return UKE_SPMI_ERR_BOUNDS;
    }

    while (pos < len) {
        uke_u32 chunk = len - pos;
        uke_u32 cmd;
        uke_u32 rdata0;
        uke_u32 rdata1;

        if (chunk > UKE_SPMI_MAX_CHUNK_BYTES) {
            chunk = UKE_SPMI_MAX_CHUNK_BYTES;
        }

        cmd = UkeSpmiBuildCmd(
            UKE_SPMI_OP_EXT_READL,
            UKE_SPMI_CMD_PRIO_LOW,
            (uke_u8)(regOff + pos),
            chunk
        );
        bus->Ops.Write32(bus->OpsCtx, UkeSpmiRegionObsrvr, obsBase + UKE_SPMI_REG_CMD, cmd);

        st = UkeSpmiWaitForDone(bus, UkeSpmiRegionObsrvr, obsBase);
        if (st != UKE_SPMI_OK) {
            return st;
        }

        rdata0 = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionObsrvr, obsBase + UKE_SPMI_REG_RDATA0);
        if (chunk <= 4U) {
            UkeSpmiUnpackBytesLe(rdata0, outBuf + pos, chunk);
        } else {
            UkeSpmiUnpackBytesLe(rdata0, outBuf + pos, 4U);
            rdata1 = bus->Ops.Read32(bus->OpsCtx, UkeSpmiRegionObsrvr, obsBase + UKE_SPMI_REG_RDATA1);
            UkeSpmiUnpackBytesLe(rdata1, outBuf + pos + 4U, chunk - 4U);
        }

        pos += chunk;
    }

    bus->LastOpStatus = UKE_SPMI_OK;
    return UKE_SPMI_OK;
}

UKE_SPMI_STATUS UkeSpmiWriteBytesApid(
    UKE_SPMI_BUS *bus,
    uke_u32 apid,
    uke_u8 regOff,
    const uke_u8 *buf,
    uke_u32 len
)
{
    uke_u32 chnlBase;
    uke_u32 pos = 0U;
    UKE_SPMI_STATUS st = UkeSpmiValidateApidXfer(bus, apid, regOff, buf, len);

    if (st != UKE_SPMI_OK) {
        return st;
    }
    if (bus->ChnlsSpanBytes == 0U) {
        bus->LastOpStatus = UKE_SPMI_ERR_NO_CHNLS;
        return UKE_SPMI_ERR_NO_CHNLS;
    }

    if (bus->EnforceWriteOwner != 0U && bus->Scanned != 0U &&
        bus->Apids[apid].Valid != 0U && bus->Apids[apid].Owner != 0xFFU &&
        bus->Apids[apid].Owner != bus->Ee) {
        bus->LastOpStatus = UKE_SPMI_ERR_NOT_OWNER;
        return UKE_SPMI_ERR_NOT_OWNER;
    }

    chnlBase = apid * UKE_SPMI_V7_CHNLS_STRIDE;
    if ((chnlBase + UKE_SPMI_CHNL_REG_WINDOW) > bus->ChnlsSpanBytes) {
        bus->LastOpStatus = UKE_SPMI_ERR_BOUNDS;
        return UKE_SPMI_ERR_BOUNDS;
    }

    while (pos < len) {
        uke_u32 chunk = len - pos;
        uke_u32 wdata0;
        uke_u32 wdata1;
        uke_u32 cmd;

        if (chunk > UKE_SPMI_MAX_CHUNK_BYTES) {
            chunk = UKE_SPMI_MAX_CHUNK_BYTES;
        }

        if (chunk <= 4U) {
            wdata0 = UkeSpmiPackBytesLe(buf + pos, chunk);
            bus->Ops.Write32(bus->OpsCtx, UkeSpmiRegionChnls, chnlBase + UKE_SPMI_REG_WDATA0, wdata0);
        } else {
            wdata0 = UkeSpmiPackBytesLe(buf + pos, 4U);
            wdata1 = UkeSpmiPackBytesLe(buf + pos + 4U, chunk - 4U);
            bus->Ops.Write32(bus->OpsCtx, UkeSpmiRegionChnls, chnlBase + UKE_SPMI_REG_WDATA0, wdata0);
            bus->Ops.Write32(bus->OpsCtx, UkeSpmiRegionChnls, chnlBase + UKE_SPMI_REG_WDATA1, wdata1);
        }

        cmd = UkeSpmiBuildCmd(
            UKE_SPMI_OP_EXT_WRITEL,
            UKE_SPMI_CMD_PRIO_LOW,
            (uke_u8)(regOff + pos),
            chunk
        );
        bus->Ops.Write32(bus->OpsCtx, UkeSpmiRegionChnls, chnlBase + UKE_SPMI_REG_CMD, cmd);

        st = UkeSpmiWaitForDone(bus, UkeSpmiRegionChnls, chnlBase);
        if (st != UKE_SPMI_OK) {
            return st;
        }

        pos += chunk;
    }

    bus->LastOpStatus = UKE_SPMI_OK;
    return UKE_SPMI_OK;
}

UKE_SPMI_STATUS UkeSpmiReadBytes(
    UKE_SPMI_BUS *bus,
    uke_u8 sid,
    uke_u8 periphId,
    uke_u8 regOff,
    uke_u8 *outBuf,
    uke_u32 len
)
{
    uke_u32 apid = UKE_SPMI_INVALID_APID;
    UKE_SPMI_STATUS st = UkeSpmiFindApid(bus, sid, periphId, &apid, 0);

    if (st != UKE_SPMI_OK) {
        return st;
    }
    return UkeSpmiReadBytesApid(bus, apid, regOff, outBuf, len);
}

UKE_SPMI_STATUS UkeSpmiWriteBytes(
    UKE_SPMI_BUS *bus,
    uke_u8 sid,
    uke_u8 periphId,
    uke_u8 regOff,
    const uke_u8 *buf,
    uke_u32 len
)
{
    uke_u32 apid = UKE_SPMI_INVALID_APID;
    UKE_SPMI_STATUS st = UkeSpmiFindApid(bus, sid, periphId, &apid, 0);

    if (st != UKE_SPMI_OK) {
        return st;
    }
    return UkeSpmiWriteBytesApid(bus, apid, regOff, buf, len);
}

uke_u8 UkeSpmiButtonsDecode(
    uke_u8 ponRtSts,
    int havePon,
    uke_u8 gpio6RtSts,
    int haveGpio6
)
{
    uke_u8 state = 0U;

    if (havePon != 0) {
        if ((ponRtSts & UKE_SPMI_PON_PWRKEY_BIT) != 0U) {
            state |= UKE_BTN_BIT_POWER;
        }
        if ((ponRtSts & UKE_SPMI_PON_RESIN_BIT) != 0U) {
            state |= UKE_BTN_BIT_VOL_DOWN;
        }
    }

    if (haveGpio6 != 0) {
        if ((gpio6RtSts & UKE_SPMI_VOL_UP_BIT) == 0U) {
            state |= UKE_BTN_BIT_VOL_UP;
        }
    }

    return state;
}

uke_u32 UkeSpmiButtonsCountPressEdges(uke_u8 prevState, uke_u8 curState)
{
    uke_u8 rising = (uke_u8)((curState & (uke_u8)(~prevState)) & UKE_BTN_MASK_ALL);
    uke_u32 count = 0U;

    if ((rising & UKE_BTN_BIT_POWER) != 0U) {
        count++;
    }
    if ((rising & UKE_BTN_BIT_VOL_UP) != 0U) {
        count++;
    }
    if ((rising & UKE_BTN_BIT_VOL_DOWN) != 0U) {
        count++;
    }
    return count;
}

void UkeSpmiButtonsBuildConsumerReport(uke_u8 btnState, uke_u8 outReport[UKE_SPMI_BTN_REPORT_LEN])
{
    uke_u8 bits = 0U;

    if (outReport == 0) {
        return;
    }
    if ((btnState & UKE_BTN_BIT_VOL_UP) != 0U) {
        bits |= 0x01U; /* Volume Increment (0x0C/0xE9) */
    }
    if ((btnState & UKE_BTN_BIT_VOL_DOWN) != 0U) {
        bits |= 0x02U; /* Volume Decrement (0x0C/0xEA) */
    }
    outReport[0] = UKE_SPMI_BTN_REPORT_ID_CONSUMER;
    outReport[1] = bits;
}

void UkeSpmiButtonsBuildPowerReport(uke_u8 btnState, uke_u8 outReport[UKE_SPMI_BTN_REPORT_LEN])
{
    if (outReport == 0) {
        return;
    }
    outReport[0] = UKE_SPMI_BTN_REPORT_ID_POWER;
    outReport[1] = ((btnState & UKE_BTN_BIT_POWER) != 0U) ? 0x01U : 0x00U;
}
