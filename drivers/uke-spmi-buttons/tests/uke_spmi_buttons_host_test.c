// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_spmi_hw.h"
#include "uke_spmi_buttons_irq.h"
#include "../../common/include/uke/spmi_button_irq.h"

static int g_AssertCount = 0;

#define ASSERT_TRUE(cond)                                                       \
    do {                                                                        \
        g_AssertCount++;                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

#define ASSERT_EQ_U32(actual, expected)                                         \
    do {                                                                        \
        uke_u32 a_ = (uke_u32)(actual);                                         \
        uke_u32 e_ = (uke_u32)(expected);                                       \
        g_AssertCount++;                                                        \
        if (a_ != e_) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s = 0x%08X (expected 0x%08X)\n",     \
                    __FILE__, __LINE__, #actual, a_, e_);                       \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

typedef struct _MOCK_ACCESS {
    UKE_SPMI_REGION Region;
    uke_u32         Offset;
    uke_u32         Value;
    int             IsWrite;
} MOCK_ACCESS;

typedef struct _MOCK_SPMI_HW {
    uke_u32     CoreVersion;
    uke_u32     CoreFeatures;
    uke_u32     CoreMap[UKE_SPMI_HW_MAX_APIDS];
    uke_u32     CnfgOwner[UKE_SPMI_MAX_EE][UKE_SPMI_HW_MAX_APIDS];

    /* Simulated response queue for status polls & read payload */
    uke_u32     PollStatuses[16];
    int         PollStatusLen;
    int         PollStatusIdx;

    uke_u32     NextRdata0;
    uke_u32     NextRdata1;
    uke_u32     LastWdata0;
    uke_u32     LastWdata1;
    uke_u32     LastCmd;

    /* Chunked read/write backing arrays indexed by reg offset [0..255] */
    uke_u8      Regs[256];
    int         UseRegMemory;

    uke_u32     DelayTotalUs;
    MOCK_ACCESS Trace[128];
    int         TraceCount;
} MOCK_SPMI_HW;

static void
MockRecordAccess(MOCK_SPMI_HW *hw, UKE_SPMI_REGION region, uke_u32 offset, uke_u32 value, int isWrite)
{
    if (hw->TraceCount < (int)(sizeof(hw->Trace) / sizeof(hw->Trace[0]))) {
        MOCK_ACCESS *a = &hw->Trace[hw->TraceCount++];
        a->Region = region;
        a->Offset = offset;
        a->Value = value;
        a->IsWrite = isWrite;
    }
}

static uke_u32
MockPack4Bytes(const uke_u8 *buf, uke_u8 startReg, uke_u32 count)
{
    uke_u32 v = 0U;
    uke_u32 i;
    for (i = 0; i < count; ++i) {
        v |= ((uke_u32)buf[(uke_u8)(startReg + i)]) << (8U * i);
    }
    return v;
}

static void
MockUnpack4Bytes(uke_u8 *buf, uke_u8 startReg, uke_u32 count, uke_u32 val)
{
    uke_u32 i;
    for (i = 0; i < count; ++i) {
        buf[(uke_u8)(startReg + i)] = (uke_u8)((val >> (8U * i)) & 0xFFU);
    }
}

static uke_u32
MockRead32(void *rawCtx, UKE_SPMI_REGION region, uke_u32 offset)
{
    MOCK_SPMI_HW *hw = (MOCK_SPMI_HW *)rawCtx;
    uke_u32 val = 0U;

    if (region == UkeSpmiRegionCore) {
        if (offset == UKE_SPMI_CORE_VERSION_REG) {
            val = hw->CoreVersion;
        } else if (offset == UKE_SPMI_CORE_FEATURES_REG) {
            val = hw->CoreFeatures;
        } else if (offset >= UKE_SPMI_CORE_APID_MAP_OFF) {
            uke_u32 apid = (offset - UKE_SPMI_CORE_APID_MAP_OFF) / 4U;
            if (apid < UKE_SPMI_HW_MAX_APIDS) {
                val = hw->CoreMap[apid];
            }
        }
    } else if (region == UkeSpmiRegionCnfg) {
        uke_u32 ee = offset / UKE_SPMI_CNFG_EE_STRIDE;
        uke_u32 apid = (offset % UKE_SPMI_CNFG_EE_STRIDE) / 4U;
        if (ee < UKE_SPMI_MAX_EE && apid < UKE_SPMI_HW_MAX_APIDS) {
            val = hw->CnfgOwner[ee][apid];
        }
    } else if (region == UkeSpmiRegionObsrvr || region == UkeSpmiRegionChnls) {
        uke_u32 reg = offset & 0x1FU;
        if (reg == UKE_SPMI_REG_STATUS) {
            if (hw->PollStatusIdx < hw->PollStatusLen) {
                val = hw->PollStatuses[hw->PollStatusIdx++];
            } else {
                val = UKE_SPMI_STATUS_DONE;
            }
        } else if (reg == UKE_SPMI_REG_RDATA0) {
            val = hw->NextRdata0;
        } else if (reg == UKE_SPMI_REG_RDATA1) {
            val = hw->NextRdata1;
        }
    }

    MockRecordAccess(hw, region, offset, val, 0);
    return val;
}

static void
MockWrite32(void *rawCtx, UKE_SPMI_REGION region, uke_u32 offset, uke_u32 value)
{
    MOCK_SPMI_HW *hw = (MOCK_SPMI_HW *)rawCtx;
    MockRecordAccess(hw, region, offset, value, 1);

    if (region == UkeSpmiRegionObsrvr || region == UkeSpmiRegionChnls) {
        uke_u32 reg = offset & 0x1FU;
        if (reg == UKE_SPMI_REG_WDATA0) {
            hw->LastWdata0 = value;
        } else if (reg == UKE_SPMI_REG_WDATA1) {
            hw->LastWdata1 = value;
        } else if (reg == UKE_SPMI_REG_CMD) {
            uke_u32 op = (value >> 27U) & 0x1FU;
            uke_u8 regOff = (uke_u8)((value >> 4U) & 0xFFU);
            uke_u32 len = (value & 0x07U) + 1U;
            hw->LastCmd = value;

            if (hw->UseRegMemory) {
                if (op == UKE_SPMI_OP_EXT_READL) {
                    uke_u32 lo = (len > 4U) ? 4U : len;
                    uke_u32 hi = (len > 4U) ? (len - 4U) : 0U;
                    hw->NextRdata0 = MockPack4Bytes(hw->Regs, regOff, lo);
                    hw->NextRdata1 = (hi > 0U)
                        ? MockPack4Bytes(hw->Regs, (uke_u8)(regOff + 4U), hi)
                        : 0U;
                } else if (op == UKE_SPMI_OP_EXT_WRITEL) {
                    uke_u32 lo = (len > 4U) ? 4U : len;
                    uke_u32 hi = (len > 4U) ? (len - 4U) : 0U;
                    MockUnpack4Bytes(hw->Regs, regOff, lo, hw->LastWdata0);
                    if (hi > 0U) {
                        MockUnpack4Bytes(hw->Regs, (uke_u8)(regOff + 4U), hi, hw->LastWdata1);
                    }
                }
            }
        }
    }
}

static void
MockDelayUs(void *rawCtx, uke_u32 microseconds)
{
    MOCK_SPMI_HW *hw = (MOCK_SPMI_HW *)rawCtx;
    hw->DelayTotalUs += microseconds;
}

static const UKE_SPMI_BUS_OPS g_MockOps = {
    MockRead32,
    MockWrite32,
    MockDelayUs
};

static void
TestPpidAndCmdEncoding(void)
{
    ASSERT_EQ_U32(UkeSpmiBuildPpid(0U, 0x13U), 0x0013U);
    ASSERT_EQ_U32(UkeSpmiBuildPpid(1U, 0x8DU), 0x018DU);
    ASSERT_EQ_U32(UkeSpmiBuildPpid(0x1FU, 0xABU), 0x0FABU);

    ASSERT_EQ_U32(UkeSpmiDecodePpidFromMapEntry(0x01001300U), 0x0013U);
    ASSERT_EQ_U32(UkeSpmiDecodePpidFromMapEntry(0x00018D00U), 0x018DU);
    ASSERT_EQ_U32(UkeSpmiDecodePpidFromMapEntry(0x000FFF00U), 0x0FFFU);
    ASSERT_EQ_U32(UkeSpmiDecodePpidFromMapEntry(0x00000000U), 0x0000U);

    ASSERT_EQ_U32(UkeSpmiBuildCmd(UKE_SPMI_OP_EXT_READL, UKE_SPMI_CMD_PRIO_LOW, 0x10U, 1U), 0x08000100U);
    ASSERT_EQ_U32(UkeSpmiBuildCmd(UKE_SPMI_OP_EXT_WRITEL, UKE_SPMI_CMD_PRIO_HIGH, 0x40U, 4U), 0x04000403U);
    ASSERT_EQ_U32(UkeSpmiBuildCmd(UKE_SPMI_OP_EXT_READL, UKE_SPMI_CMD_PRIO_LOW, 0xFFU, 8U), 0x08000FF7U);
}

static void
TestBusInitValidation(void)
{
    UKE_SPMI_BUS bus;
    UKE_SPMI_BUS_OPS badOps = g_MockOps;
    MOCK_SPMI_HW hw;

    memset(&hw, 0, sizeof(hw));

    ASSERT_EQ_U32(
        UkeSpmiBusInit(NULL, 0U, 896U, 0x3000U, 0x4000U, 0x8000U, 0x400000U, &g_MockOps, &hw),
        UKE_SPMI_ERR_INVALID
        );
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x3000U, 0x4000U, 0x8000U, 0x400000U, NULL, &hw),
        UKE_SPMI_ERR_INVALID
        );

    badOps.Read32 = NULL;
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x3000U, 0x4000U, 0x8000U, 0x400000U, &badOps, &hw),
        UKE_SPMI_ERR_INVALID
        );

    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, UKE_SPMI_MAX_EE, 896U, 0x3000U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_ERR_INVALID
        );
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 0U, 0x3000U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(bus.MaxApids, UKE_SPMI_UEFI_MAX_APIDS);

    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 1025U, 0x3000U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(bus.MaxApids, UKE_SPMI_HW_MAX_APIDS);

    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x2000U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_ERR_BOUNDS
        );
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x2003U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_ERR_BOUNDS
        );
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x3000U, 0x4000U, 0x100U, 0U, &g_MockOps, &hw),
        UKE_SPMI_OK
        );
    /* Reading an APID whose obsrvr slot exceeds obsrvrSpanBytes returns UKE_SPMI_ERR_BOUNDS */
    {
        uke_u8 b = 0U;
        bus.Apids[20].Valid = 1U;
        bus.Apids[20].Ppid = 0x0013U;
        ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 20U, 0x10U, &b, 1U), UKE_SPMI_ERR_BOUNDS);
    }
    ASSERT_EQ_U32(
        UkeSpmiBusInit(&bus, 0U, 896U, 0x3000U, 0x4000U, 0x8000U, 0U, &g_MockOps, &hw),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(bus.EnforceWriteOwner, 1U);
    ASSERT_EQ_U32(bus.TimeoutUs, UKE_SPMI_POLL_TIMEOUT_US);
}

static void
TestScanAndFindOwnerPreference(void)
{
    MOCK_SPMI_HW hw;
    UKE_SPMI_BUS bus;
    uke_u32 apid = 0U;
    uke_u8 owner = 0xFFU;

    memset(&hw, 0, sizeof(hw));
    hw.CoreVersion = 0x70010000U;
    hw.CoreMap[0] = 0x010000FFU;      /* invalid PPID 0 */
    hw.CoreMap[42] = 0x00001300U;     /* SID 0, 0x13 (duplicate non-EE0) */
    hw.CnfgOwner[0][42] = 2U;
    hw.CoreMap[105] = 0x01001300U;    /* SID 0, 0x13 (preferred EE0 owner) */
    hw.CnfgOwner[0][105] = 0xF0U | 0U; /* masked & 0xF == 0 */
    hw.CoreMap[312] = 0x00018D00U;    /* SID 1, 0x8D (owner 1 only) */
    hw.CnfgOwner[0][312] = 1U;
    hw.CoreMap[900] = 0x00019900U;    /* outside UEFI maxApids = 896 */
    hw.CnfgOwner[0][900] = 0U;

    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            0U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            UKE_SPMI_SPAN_CNFG,
            UKE_SPMI_SPAN_OBSRVR_EE,
            UKE_SPMI_SPAN_CHNLS,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );

    ASSERT_EQ_U32(UkeSpmiReadCoreId(&bus), 0x70010000U);
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);

    /* SM7675 hardware quirk: return the first valid APID match (not a later shadow entry). */
    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 0U, 0x13U, &apid, &owner), UKE_SPMI_OK);
    ASSERT_EQ_U32(apid, 42U);
    ASSERT_EQ_U32(owner, 2U);

    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 1U, 0x8DU, &apid, &owner), UKE_SPMI_OK);
    ASSERT_EQ_U32(apid, 312U);
    ASSERT_EQ_U32(owner, 1U);

    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 0U, 0x00U, &apid, &owner), UKE_SPMI_ERR_NOT_FOUND);
    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 1U, 0x99U, &apid, &owner), UKE_SPMI_ERR_NOT_FOUND);
}

static void
TestObsrvrV7ReadStridesAndErrors(void)
{
    MOCK_SPMI_HW hw;
    UKE_SPMI_BUS bus;
    uke_u8 outBuf[12];
    int i;

    memset(&hw, 0, sizeof(hw));
    hw.CoreMap[105] = 0x01001300U;
    hw.CoreMap[312] = 0x00018D00U;
    hw.CnfgOwner[0][312] = 1U;

    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            0U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            UKE_SPMI_SPAN_CNFG,
            UKE_SPMI_SPAN_OBSRVR_EE,
            UKE_SPMI_SPAN_CHNLS,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);

    /* Busy 3 times then DONE */
    hw.TraceCount = 0;
    hw.DelayTotalUs = 0;
    hw.PollStatuses[0] = 0U;
    hw.PollStatuses[1] = 0U;
    hw.PollStatuses[2] = 0U;
    hw.PollStatuses[3] = UKE_SPMI_STATUS_DONE;
    hw.PollStatusLen = 4;
    hw.PollStatusIdx = 0;
    hw.NextRdata0 = 0x000000C0U;

    ASSERT_EQ_U32(UkeSpmiReadBytes(&bus, 0U, 0x13U, 0x10U, outBuf, 1U), UKE_SPMI_OK);
    ASSERT_EQ_U32(outBuf[0], 0xC0U);
    ASSERT_EQ_U32(hw.DelayTotalUs, 3U);

    /* Expected APID 105 v7 observer base: 105 * 0x20 = 0xD20 */
    ASSERT_TRUE(hw.TraceCount >= 6);
    ASSERT_EQ_U32(hw.Trace[0].Region, UkeSpmiRegionObsrvr);
    ASSERT_EQ_U32(hw.Trace[0].IsWrite, 1U);
    ASSERT_EQ_U32(hw.Trace[0].Offset, 105U * 0x20U + UKE_SPMI_REG_CMD);
    ASSERT_EQ_U32(hw.Trace[0].Value, 0x08000100U);
    ASSERT_EQ_U32(hw.Trace[1].Offset, 105U * 0x20U + UKE_SPMI_REG_STATUS);
    ASSERT_EQ_U32(hw.Trace[5].Offset, 105U * 0x20U + UKE_SPMI_REG_RDATA0);

    /* Multi-chunk 11B read across register window via reg-backed memory */
    memset(outBuf, 0, sizeof(outBuf));
    hw.UseRegMemory = 1;
    hw.PollStatusLen = 0;
    hw.PollStatusIdx = 0;
    for (i = 0; i < 11; ++i) {
        hw.Regs[0x20 + i] = (uke_u8)(0xA0 + i);
    }
    ASSERT_EQ_U32(UkeSpmiReadBytes(&bus, 1U, 0x8DU, 0x20U, outBuf, 11U), UKE_SPMI_OK);
    for (i = 0; i < 11; ++i) {
        ASSERT_EQ_U32(outBuf[i], (uke_u8)(0xA0 + i));
    }

    /* Non-zero EE offset verification: ee=2, apid=17 -> 2*0x8000 + 17*0x20 = 0x10220 */
    memset(&hw, 0, sizeof(hw));
    hw.CoreMap[17] = 0x00023400U;
    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            2U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            0x20000U,
            0x80000U,
            0U,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);
    hw.TraceCount = 0;
    hw.NextRdata0 = 0x5AU;
    ASSERT_EQ_U32(UkeSpmiReadBytes(&bus, 2U, 0x34U, 0x10U, outBuf, 1U), UKE_SPMI_OK);
    ASSERT_EQ_U32(outBuf[0], 0x5AU);
    ASSERT_EQ_U32(hw.Trace[0].Offset, 0x10220U);
    ASSERT_EQ_U32(hw.Trace[1].Offset, 0x10228U);
    ASSERT_EQ_U32(hw.Trace[2].Offset, 0x10238U);

    /* Error codes */
    hw.PollStatuses[0] = UKE_SPMI_STATUS_DONE | UKE_SPMI_STATUS_FAILURE;
    hw.PollStatusLen = 1;
    hw.PollStatusIdx = 0;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 17U, 0x10U, outBuf, 1U), UKE_SPMI_ERR_FAILED);

    hw.PollStatuses[0] = UKE_SPMI_STATUS_DONE | UKE_SPMI_STATUS_DENIED;
    hw.PollStatusIdx = 0;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 17U, 0x10U, outBuf, 1U), UKE_SPMI_ERR_DENIED);

    hw.PollStatuses[0] = UKE_SPMI_STATUS_DONE | UKE_SPMI_STATUS_DROPPED;
    hw.PollStatusIdx = 0;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 17U, 0x10U, outBuf, 1U), UKE_SPMI_ERR_DROPPED);

    bus.TimeoutUs = 4U;
    hw.PollStatusLen = 10;
    memset(hw.PollStatuses, 0, sizeof(hw.PollStatuses));
    hw.PollStatusIdx = 0;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 17U, 0x10U, outBuf, 1U), UKE_SPMI_ERR_TIMEOUT);

    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 17U, 0xFEU, outBuf, 3U), UKE_SPMI_ERR_BOUNDS);
}

static void
TestChnlsWritesAndOwnerGuard(void)
{
    MOCK_SPMI_HW hw;
    UKE_SPMI_BUS bus;
    const uke_u8 payload[10] = {
        0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU
    };
    int i;

    memset(&hw, 0, sizeof(hw));
    hw.UseRegMemory = 1;
    hw.CoreMap[5] = 0x01001300U;
    hw.CnfgOwner[0][5] = 0U;
    hw.CoreMap[6] = 0x00018D00U;
    hw.CnfgOwner[0][6] = 1U;

    /* Zero Chnls span refuses writes gracefully */
    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            0U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            UKE_SPMI_SPAN_CNFG,
            UKE_SPMI_SPAN_OBSRVR_EE,
            0U,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);
    ASSERT_EQ_U32(UkeSpmiWriteBytes(&bus, 0U, 0x13U, 0x40U, payload, 1U), UKE_SPMI_ERR_NO_CHNLS);

    /* With full Chnls span mapped, enforce owner match */
    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            0U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            UKE_SPMI_SPAN_CNFG,
            UKE_SPMI_SPAN_OBSRVR_EE,
            UKE_SPMI_SPAN_CHNLS,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);

    ASSERT_EQ_U32(UkeSpmiWriteBytes(&bus, 1U, 0x8DU, 0x40U, payload, 1U), UKE_SPMI_ERR_NOT_OWNER);

    hw.TraceCount = 0;
    ASSERT_EQ_U32(UkeSpmiWriteBytes(&bus, 0U, 0x13U, 0x50U, payload, 10U), UKE_SPMI_OK);
    for (i = 0; i < 10; ++i) {
        ASSERT_EQ_U32(hw.Regs[0x50 + i], payload[i]);
    }
    /* First write must target chnls apid 5 stride 0x1000 -> WDATA0 at 0x5010, WDATA1 at 0x5014, CMD at 0x5000 */
    ASSERT_EQ_U32(hw.Trace[0].Region, UkeSpmiRegionChnls);
    ASSERT_EQ_U32(hw.Trace[0].Offset, 5U * 0x1000U + UKE_SPMI_REG_WDATA0);
    ASSERT_EQ_U32(hw.Trace[0].Value, 0x44332211U);
    ASSERT_EQ_U32(hw.Trace[1].Offset, 5U * 0x1000U + UKE_SPMI_REG_WDATA1);
    ASSERT_EQ_U32(hw.Trace[1].Value, 0x88776655U);
    ASSERT_EQ_U32(hw.Trace[2].Offset, 5U * 0x1000U + UKE_SPMI_REG_CMD);
    ASSERT_EQ_U32(hw.Trace[2].Value, 0x00000507U);

    bus.EnforceWriteOwner = 0U;
    ASSERT_EQ_U32(UkeSpmiWriteBytes(&bus, 1U, 0x8DU, 0x60U, payload, 2U), UKE_SPMI_OK);
    ASSERT_EQ_U32(hw.Regs[0x60], 0x11U);
    ASSERT_EQ_U32(hw.Regs[0x61], 0x22U);
}

static void
TestButtonsDecodeEdgesAndHid(void)
{
    uke_u8 rpt[UKE_SPMI_BTN_REPORT_LEN];
    const uke_u8 expectedDesc[UKE_SPMI_BTN_HID_DESC_LEN] = {
        0x05U, 0x0CU, 0x09U, 0x01U, 0xA1U, 0x01U,
        0x85U, 0x01U,
        0x09U, 0xE9U, 0x09U, 0xEAU,
        0x15U, 0x00U, 0x25U, 0x01U,
        0x75U, 0x01U, 0x95U, 0x02U,
        0x81U, 0x02U,
        0x95U, 0x06U, 0x81U, 0x03U,
        0xC0U,
        0x05U, 0x01U, 0x09U, 0x80U, 0xA1U, 0x01U,
        0x85U, 0x02U,
        0x09U, 0x81U,
        0x15U, 0x00U, 0x25U, 0x01U,
        0x75U, 0x01U, 0x95U, 0x01U,
        0x81U, 0x02U,
        0x95U, 0x07U, 0x81U, 0x03U,
        0xC0U
    };

    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0x00U, 1, 0x01U, 1), 0U);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0x80U, 1, 0x01U, 1), UKE_BTN_BIT_POWER);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0x40U, 1, 0x01U, 1), UKE_BTN_BIT_VOL_DOWN);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0x00U, 1, 0x00U, 1), UKE_BTN_BIT_VOL_UP);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0xC0U, 1, 0x00U, 1), UKE_BTN_MASK_ALL);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0xC0U, 0, 0x00U, 1), UKE_BTN_BIT_VOL_UP);
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0xC0U, 1, 0x00U, 0), (UKE_BTN_BIT_POWER | UKE_BTN_BIT_VOL_DOWN));
    ASSERT_EQ_U32(UkeSpmiButtonsDecode(0xFFU, 0, 0x00U, 0), 0U);

    ASSERT_EQ_U32(UkeSpmiButtonsCountPressEdges(0x00U, 0x07U), 3U);
    ASSERT_EQ_U32(UkeSpmiButtonsCountPressEdges(0x07U, 0x05U), 0U);
    ASSERT_EQ_U32(UkeSpmiButtonsCountPressEdges(0x01U, 0x03U), 1U);
    ASSERT_EQ_U32(UkeSpmiButtonsCountPressEdges(0x02U, 0x04U), 1U);

    ASSERT_EQ_U32(sizeof(g_UkeSpmiButtonsHidDescriptor), UKE_SPMI_BTN_HID_DESC_LEN);
    ASSERT_TRUE(memcmp(g_UkeSpmiButtonsHidDescriptor, expectedDesc, sizeof(expectedDesc)) == 0);

    UkeSpmiButtonsBuildConsumerReport(0U, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_CONSUMER);
    ASSERT_EQ_U32(rpt[1], 0x00U);

    UkeSpmiButtonsBuildConsumerReport(UKE_BTN_BIT_VOL_UP, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_CONSUMER);
    ASSERT_EQ_U32(rpt[1], 0x01U);

    UkeSpmiButtonsBuildConsumerReport(UKE_BTN_BIT_VOL_DOWN, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_CONSUMER);
    ASSERT_EQ_U32(rpt[1], 0x02U);

    UkeSpmiButtonsBuildConsumerReport(UKE_BTN_MASK_ALL, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_CONSUMER);
    ASSERT_EQ_U32(rpt[1], 0x03U);

    UkeSpmiButtonsBuildPowerReport(UKE_BTN_BIT_VOL_UP | UKE_BTN_BIT_VOL_DOWN, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_POWER);
    ASSERT_EQ_U32(rpt[1], 0x00U);

    UkeSpmiButtonsBuildPowerReport(UKE_BTN_BIT_POWER, rpt);
    ASSERT_EQ_U32(rpt[0], UKE_SPMI_BTN_REPORT_ID_POWER);
    ASSERT_EQ_U32(rpt[1], 0x01U);
}

static void
TestV7SafetyAndSentinelGuards(void)
{
    MOCK_SPMI_HW hw;
    UKE_SPMI_BUS bus;
    uke_u32 apid = 0U;
    uke_u8 owner = 0xFFU;
    uke_u8 outByte = 0U;
    int i;
    int sawCnfgForInvalid = 0;
    int sawCoreAboveLimit = 0;

    ASSERT_EQ_U32(UkeSpmiIsV7CoreId(0x70010000U), 1U);
    ASSERT_EQ_U32(UkeSpmiIsV7CoreId(0x50000000U), 0U);
    ASSERT_EQ_U32(UkeSpmiIsV7CoreId(0x00000000U), 0U);
    ASSERT_EQ_U32(UkeSpmiIsV7CoreId(0xFFFFFFFFU), 0U);

    memset(&hw, 0, sizeof(hw));
    hw.CoreVersion = 0x70010000U;
    hw.CoreFeatures = 0x80000100U; /* HwApidCount & 0x7FF == 256 */
    hw.CoreMap[0] = 0x00000000U;
    hw.CoreMap[1] = 0xFFFFFFFFU;
    hw.CoreMap[2] = 0x010FFF00U;   /* sentinel PPID 0x0FFF */
    hw.CoreMap[3] = 0x010000FFU;   /* sentinel PPID 0x0000 */
    hw.CoreMap[105] = 0x01001300U;
    hw.CnfgOwner[0][105] = 0x08U;  /* bit 3 ignored: owner & 0x07 == 0 */
    hw.CoreMap[106] = 0x00023400U;
    hw.CnfgOwner[0][106] = 0xFFFFFFFAU; /* 0xA & 0x07 == 2 */
    hw.CoreMap[300] = 0x00018D00U; /* beyond HwApidCount = 256 */
    hw.CnfgOwner[0][300] = 0U;

    ASSERT_EQ_U32(
        UkeSpmiBusInit(
            &bus,
            0U,
            UKE_SPMI_UEFI_MAX_APIDS,
            UKE_SPMI_SPAN_CORE,
            UKE_SPMI_SPAN_CNFG,
            UKE_SPMI_SPAN_OBSRVR_EE,
            0U,
            &g_MockOps,
            &hw
            ),
        UKE_SPMI_OK
        );
    ASSERT_EQ_U32(UkeSpmiScanApids(&bus), UKE_SPMI_OK);
    ASSERT_EQ_U32(bus.HwApidCount, 256U);
    ASSERT_EQ_U32(bus.CoreId, 0x70010000U);

    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 0U, 0x13U, &apid, &owner), UKE_SPMI_OK);
    ASSERT_EQ_U32(apid, 105U);
    ASSERT_EQ_U32(owner, 0U);
    ASSERT_EQ_U32(bus.Apids[106].Owner, 2U);
    ASSERT_EQ_U32(bus.Apids[1].Valid, 0U);
    ASSERT_EQ_U32(bus.Apids[2].Valid, 0U);
    ASSERT_EQ_U32(bus.Apids[300].Valid, 0U);
    ASSERT_EQ_U32(UkeSpmiFindApid(&bus, 1U, 0x8DU, &apid, &owner), UKE_SPMI_ERR_NOT_FOUND);

    for (i = 0; i < hw.TraceCount; ++i) {
        if (hw.Trace[i].Region == UkeSpmiRegionCnfg) {
            uke_u32 cApid = hw.Trace[i].Offset / 4U;
            if (cApid <= 3U || cApid >= 256U) {
                sawCnfgForInvalid = 1;
            }
        } else if (hw.Trace[i].Region == UkeSpmiRegionCore &&
                   hw.Trace[i].Offset >= UKE_SPMI_CORE_APID_MAP_OFF) {
            uke_u32 mApid = (hw.Trace[i].Offset - UKE_SPMI_CORE_APID_MAP_OFF) / 4U;
            if (mApid >= 256U) {
                sawCoreAboveLimit = 1;
            }
        }
    }
    ASSERT_EQ_U32(sawCnfgForInvalid, 0U);
    ASSERT_EQ_U32(sawCoreAboveLimit, 0U);

    /* Reject invalid/unmapped APIDs and >= HwApidCount before touching OBSRVR */
    hw.TraceCount = 0;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 50U, 0x10U, &outByte, 1U), UKE_SPMI_ERR_NOT_FOUND);
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 300U, 0x10U, &outByte, 1U), UKE_SPMI_ERR_BOUNDS);
    ASSERT_EQ_U32(hw.TraceCount, 0U);

    /* WaitForDone checks DONE first before non-DONE FAILURE bit, and fast-fails on 0xFFFFFFFF */
    hw.PollStatuses[0] = UKE_SPMI_STATUS_FAILURE; /* no DONE yet */
    hw.PollStatuses[1] = UKE_SPMI_STATUS_DONE;
    hw.PollStatusLen = 2;
    hw.PollStatusIdx = 0;
    hw.NextRdata0 = 0x80U;
    hw.DelayTotalUs = 0U;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 105U, 0x10U, &outByte, 1U), UKE_SPMI_OK);
    ASSERT_EQ_U32(outByte, 0x80U);
    ASSERT_EQ_U32(hw.DelayTotalUs, 1U);

    hw.PollStatuses[0] = 0xFFFFFFFFU;
    hw.PollStatusLen = 1;
    hw.PollStatusIdx = 0;
    hw.DelayTotalUs = 0U;
    ASSERT_EQ_U32(UkeSpmiReadBytesApid(&bus, 105U, 0x10U, &outByte, 1U), UKE_SPMI_ERR_FAILED);
    ASSERT_EQ_U32(hw.DelayTotalUs, 0U);
}

static void TestResumeAndIrqScheduling(void)
{
    uke_u8 held = UKE_BTN_BIT_POWER;

    ASSERT_EQ_U32(UkeSpmiButtonFilterHeld(&held, UKE_BTN_BIT_POWER, UKE_BTN_MASK_ALL), 0U);
    ASSERT_EQ_U32(UkeSpmiButtonFilterHeld(&held, 0U, UKE_BTN_BIT_VOL_UP), 0U);
    ASSERT_EQ_U32(held, UKE_BTN_BIT_POWER);
    ASSERT_EQ_U32(UkeSpmiButtonFilterHeld(&held, UKE_BTN_BIT_VOL_UP, UKE_BTN_MASK_ALL), UKE_BTN_BIT_VOL_UP);
    ASSERT_EQ_U32(held, 0U);
    ASSERT_EQ_U32(UkeSpmiButtonFilterHeld(&held, UKE_BTN_BIT_POWER, UKE_BTN_MASK_ALL), UKE_BTN_BIT_POWER);

    ASSERT_EQ_U32(UkeSpmiButtonNextSampleDelay(1, 0, 100, 200000), 0);
    ASSERT_EQ_U32(UkeSpmiButtonNextSampleDelay(1, 130, 100, 200000), 30);
    ASSERT_EQ_U32(UkeSpmiButtonNextSampleDelay(1, 100, 100, 200000), 1);
    ASSERT_EQ_U32(UkeSpmiButtonNextSampleDelay(1, 99, 100, 200000), 1);
    ASSERT_EQ_U32(UkeSpmiButtonNextSampleDelay(0, 130, 100, 200000), 200000);
}

int
main(void)
{
    TestResumeAndIrqScheduling();
    TestPpidAndCmdEncoding();
    TestBusInitValidation();
    TestScanAndFindOwnerPreference();
    TestObsrvrV7ReadStridesAndErrors();
    TestChnlsWritesAndOwnerGuard();
    TestButtonsDecodeEdgesAndHid();
    TestV7SafetyAndSentinelGuards();

    {
        UKE_SPMI_BUTTON_DEBOUNCE debounce = {0};
        unsigned int down = UkeSpmiButtonsDecode(0x80U, 1, 0U, 1);
        ASSERT_TRUE(UkeSpmiButtonIrqUsable(1, 476, 503, 0, 0));
        ASSERT_TRUE(!UkeSpmiButtonIrqUsable(0, 476, 503, 0, 0));
        ASSERT_TRUE(!UkeSpmiButtonIrqUsable(1, 476, 503, 0, 3));
        ASSERT_TRUE(!UkeSpmiButtonIrqUsable(1, 477, 503, 0, 0));
        ASSERT_EQ_U32(down, UKE_BTN_BIT_POWER | UKE_BTN_BIT_VOL_UP);
        ASSERT_TRUE(!UkeSpmiButtonConfirm(&debounce, 0, down, 1U));
        ASSERT_TRUE(!UkeSpmiButtonConfirm(&debounce, 0, down, UKE_SPMI_BUTTON_DEBOUNCE_TICKS));
        ASSERT_TRUE(!UkeSpmiButtonConfirm(&debounce, 0, 0, UKE_SPMI_BUTTON_DEBOUNCE_TICKS));
        ASSERT_EQ_U32(debounce.Due, 0U);
        ASSERT_TRUE(!UkeSpmiButtonConfirm(&debounce, 0, down, 200000U));
        ASSERT_TRUE(UkeSpmiButtonConfirm(&debounce, 0, down, 320000U));
        ASSERT_TRUE(!UkeSpmiButtonConfirm(&debounce, down, 0, 400000U));
        ASSERT_TRUE(UkeSpmiButtonConfirm(&debounce, down, 0, 520000U));
        ASSERT_EQ_U32(debounce.Due, 0U);
    }
    printf("UKE_SPMI_BUTTONS_HOST_TEST=PASS (%d assertions passed)\n", g_AssertCount);
    return 0;
}
