// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_wpss_hw.h"
#include "uke_wpss_power.h"
#include "../tests/uke_wpss_test.h"
#include "uke_wpss_pil.h"
#include "uke_wpss_qmi.h"
#include "uke_wpss_smmu.h"
#include "uke_wpss_ce.h"
#include "uke_wpss_dp.h"
#include "uke_wpss_wmi.h"
#include "uke_wpss_wifi_util.h"

int g_AssertCount = 0;

static UINT32 ReadLe32(const UINT8 *buf, UINT32 off)
{
    return (UINT32)buf[off + 0U] |
           ((UINT32)buf[off + 1U] << 8U) |
           ((UINT32)buf[off + 2U] << 16U) |
           ((UINT32)buf[off + 3U] << 24U);
}

static void WriteLe32(UINT8 *buf, UINT32 off, UINT32 val)
{
    buf[off + 0U] = (UINT8)(val & 0xFFU);
    buf[off + 1U] = (UINT8)((val >> 8U) & 0xFFU);
    buf[off + 2U] = (UINT8)((val >> 16U) & 0xFFU);
    buf[off + 3U] = (UINT8)((val >> 24U) & 0xFFU);
}

static void WriteLe16(UINT8 *buf, UINT32 off, UINT16 val)
{
    buf[off + 0U] = (UINT8)(val & 0xFFU);
    buf[off + 1U] = (UINT8)((val >> 8U) & 0xFFU);
}

static void WriteCmdDbEntry(
    UINT8 *buf,
    UINT32 entryOff,
    const char *key,
    UINT32 prio0,
    UINT32 prio1,
    UINT32 addr,
    UINT16 auxLen,
    UINT16 auxRelOff
)
{
    size_t len = strlen(key);
    if (len > 8U) {
        len = 8U;
    }
    memset(buf + entryOff, 0, 8U);
    memcpy(buf + entryOff, key, len);
    WriteLe32(buf, entryOff + 0x08U, prio0);
    WriteLe32(buf, entryOff + 0x0CU, prio1);
    WriteLe32(buf, entryOff + 0x10U, addr);
    WriteLe16(buf, entryOff + 0x14U, auxLen);
    WriteLe16(buf, entryOff + 0x16U, auxRelOff);
}

static void BuildSyntheticSmemImage(UINT8 *smem, int swapHosts, UINT32 cacheline)
{
    const UINT32 tocOff = UKE_SMEM_TOC_OFFSET;
    const UINT32 wpssOff = 0x00100000U;
    const UINT32 wpssSize = 0x00010000U; /* 64 KiB */
    const UINT32 hdrSpan = (cacheline == 0U)
        ? 16U
        : (((16U + cacheline - 1U) / cacheline) * cacheline);
    const UINT16 h0 = swapHosts ? UKE_SMEM_HOST_WPSS : UKE_SMEM_HOST_APPS;
    const UINT16 h1 = swapHosts ? UKE_SMEM_HOST_APPS : UKE_SMEM_HOST_WPSS;
    UINT32 uPos;
    UINT32 cPos;

    memset(smem, 0, UKE_WPSS_SMEM_SPAN);

    /* TOC header at +0x1FF000 */
    WriteLe32(smem, tocOff + 0x00U, UKE_SMEM_TOC_MAGIC);
    WriteLe32(smem, tocOff + 0x04U, UKE_SMEM_TOC_VERSION);
    WriteLe32(smem, tocOff + 0x08U, 3U); /* global + adsp + wpss */

    /* Entry 0: Global partition (0xFFFE, 0xFFFE) */
    {
        UINT32 e0 = tocOff + 32U + 0U * 48U;
        WriteLe32(smem, e0 + 0x00U, 0x00010000U);
        WriteLe32(smem, e0 + 0x04U, 0x00010000U);
        WriteLe32(smem, e0 + 0x08U, 0U);
        WriteLe16(smem, e0 + 0x0CU, UKE_SMEM_HOST_GLOBAL);
        WriteLe16(smem, e0 + 0x0EU, UKE_SMEM_HOST_GLOBAL);
        WriteLe32(smem, e0 + 0x10U, 64U);
    }

    /* Entry 1: ADSP partition (0, 2) */
    {
        UINT32 e1 = tocOff + 32U + 1U * 48U;
        WriteLe32(smem, e1 + 0x00U, 0x00020000U);
        WriteLe32(smem, e1 + 0x04U, 0x00020000U);
        WriteLe32(smem, e1 + 0x08U, 0U);
        WriteLe16(smem, e1 + 0x0CU, 0U);
        WriteLe16(smem, e1 + 0x0EU, 2U);
        WriteLe32(smem, e1 + 0x10U, 64U);
    }

    /* Entry 2: WPSS partition (0, 13) or (13, 0) */
    {
        UINT32 e2 = tocOff + 32U + 2U * 48U;
        WriteLe32(smem, e2 + 0x00U, wpssOff);
        WriteLe32(smem, e2 + 0x04U, wpssSize);
        WriteLe32(smem, e2 + 0x08U, 0x1U);
        WriteLe16(smem, e2 + 0x0CU, h0);
        WriteLe16(smem, e2 + 0x0EU, h1);
        WriteLe32(smem, e2 + 0x10U, cacheline);
    }

    /* Uncached items growing upward from +0x20:
     *   - item 0x0009 (dummy filler, size 32)
     *   - item 0x01DE (GLINK_DESC, size 64, padData 8 -> dataSize 56)
     *   - item 0x0268 (SMP2P_OUT: outbound APPS->WPSS "master-kernel", size 344, padData 4 -> dataSize 340)
     */
    uPos = 0x20U;
    WriteLe16(smem, wpssOff + uPos + 0x00U, UKE_SMEM_ENTRY_CANARY);
    WriteLe16(smem, wpssOff + uPos + 0x02U, 0x0009U);
    WriteLe32(smem, wpssOff + uPos + 0x04U, 32U);
    WriteLe16(smem, wpssOff + uPos + 0x08U, 0U);
    WriteLe16(smem, wpssOff + uPos + 0x0AU, 0U);
    uPos += 16U + 32U;

    /* GLINK_DESC 0x01DE */
    WriteLe16(smem, wpssOff + uPos + 0x00U, UKE_SMEM_ENTRY_CANARY);
    WriteLe16(smem, wpssOff + uPos + 0x02U, UKE_SMEM_ITEM_GLINK_DESC);
    WriteLe32(smem, wpssOff + uPos + 0x04U, 64U);
    WriteLe16(smem, wpssOff + uPos + 0x08U, 8U);
    WriteLe16(smem, wpssOff + uPos + 0x0AU, 0U);
    uPos += 16U + 64U;

    /* SMP2P_OUT 0x0268 (outbound APPS->WPSS "master-kernel") */
    WriteLe16(smem, wpssOff + uPos + 0x00U, UKE_SMEM_ENTRY_CANARY);
    WriteLe16(smem, wpssOff + uPos + 0x02U, UKE_SMEM_ITEM_SMP2P_OUT);
    WriteLe32(smem, wpssOff + uPos + 0x04U, 344U);
    WriteLe16(smem, wpssOff + uPos + 0x08U, 4U);
    WriteLe16(smem, wpssOff + uPos + 0x0AU, 0U);
    uPos += 16U + 344U;

    /* Cached items growing downward from end of partition:
     *   - item 0x01DF (GLINK_FIFO, size 0x4000, padData 0 -> dataSize 0x4000)
     *   - item 0x0269 (SMP2P_IN: inbound WPSS->APPS "slave-kernel", size 352, padData 12 -> dataSize 340)
     */
    cPos = wpssSize - hdrSpan;
    WriteLe16(smem, wpssOff + cPos + 0x00U, UKE_SMEM_ENTRY_CANARY);
    WriteLe16(smem, wpssOff + cPos + 0x02U, UKE_SMEM_ITEM_GLINK_FIFO);
    WriteLe32(smem, wpssOff + cPos + 0x04U, 0x4000U);
    WriteLe16(smem, wpssOff + cPos + 0x08U, 0U);
    WriteLe16(smem, wpssOff + cPos + 0x0AU, (UINT16)(hdrSpan - 16U));
    cPos -= (0x4000U + hdrSpan);

    WriteLe16(smem, wpssOff + cPos + 0x00U, UKE_SMEM_ENTRY_CANARY);
    WriteLe16(smem, wpssOff + cPos + 0x02U, UKE_SMEM_ITEM_SMP2P_IN);
    WriteLe32(smem, wpssOff + cPos + 0x04U, 352U);
    WriteLe16(smem, wpssOff + cPos + 0x08U, 12U);
    WriteLe16(smem, wpssOff + cPos + 0x0AU, (UINT16)(hdrSpan - 16U));
    cPos -= 352U;

    /* $PRT partition header at wpssOff + 0x00 */
    WriteLe32(smem, wpssOff + 0x00U, UKE_SMEM_PART_MAGIC);
    WriteLe16(smem, wpssOff + 0x04U, h0);
    WriteLe16(smem, wpssOff + 0x06U, h1);
    WriteLe32(smem, wpssOff + 0x08U, wpssSize);
    WriteLe32(smem, wpssOff + 0x0CU, uPos);
    WriteLe32(smem, wpssOff + 0x10U, cPos);
}

static void BuildSyntheticCmdDb(UINT8 *buf, UINT32 size)
{
    /* Pad 7 ARC vlvl[] LUTs from Spec 01 Sec.1.3 */
    static const UINT16 kCxLut[9] = { 0x000U, 0x010U, 0x040U, 0x080U, 0x0C0U, 0x100U, 0x140U, 0x180U, 0x1A0U };
    static const UINT16 kMxLut[10] = { 0x000U, 0x010U, 0x040U, 0x080U, 0x0C0U, 0x0E0U, 0x100U, 0x140U, 0x180U, 0x1A0U };
    static const UINT16 kXoLut[4] = { 0x000U, 0x020U, 0x050U, 0x080U };
    UINT32 i;

    memset(buf, 0, size);

    /* Header (0x90 bytes) */
    WriteLe32(buf, 0x00U, UKE_CMDDB_VERSION);
    WriteLe32(buf, 0x04U, UKE_CMDDB_MAGIC);
    WriteLe32(buf, 0x88U, 0x12345678U); /* checksum */
    WriteLe32(buf, 0x8CU, 0U);          /* standalone = 0 */

    /* Slave 0: ARC (slv_id=3), 3 entries at +0x90+0x000, aux data at +0x90+0x200 */
    WriteLe16(buf, 0x08U + 0x00U, UKE_CMDDB_SLV_ARC);
    WriteLe16(buf, 0x08U + 0x02U, 0x0000U); /* header_offset */
    WriteLe16(buf, 0x08U + 0x04U, 0x0200U); /* data_offset */
    WriteLe16(buf, 0x08U + 0x06U, 3U);      /* cnt */
    WriteLe16(buf, 0x08U + 0x08U, 1U);      /* version */

    /* Slave 1: VRM (slv_id=4), 3 entries at +0x90+0x080, aux data at +0x90+0x300 */
    WriteLe16(buf, 0x18U + 0x00U, UKE_CMDDB_SLV_VRM);
    WriteLe16(buf, 0x18U + 0x02U, 0x0080U);
    WriteLe16(buf, 0x18U + 0x04U, 0x0300U);
    WriteLe16(buf, 0x18U + 0x06U, 3U);
    WriteLe16(buf, 0x18U + 0x08U, 1U);

    /* Slave 2: BCM (slv_id=5), 2 entries at +0x90+0x100, aux data at +0x90+0x340 */
    WriteLe16(buf, 0x28U + 0x00U, UKE_CMDDB_SLV_BCM);
    WriteLe16(buf, 0x28U + 0x02U, 0x0100U);
    WriteLe16(buf, 0x28U + 0x04U, 0x0340U);
    WriteLe16(buf, 0x28U + 0x06U, 2U);
    WriteLe16(buf, 0x28U + 0x08U, 1U);

    /* Slave 3: slv_id = 0 terminates scan */
    WriteLe16(buf, 0x38U + 0x00U, 0U);

    /* ARC entries */
    WriteCmdDbEntry(buf, 0x90U + 0x000U + 0U * 24U, "cx.lvl", 0x11U, 0x22U, 0x00030000U, 32U, 0x00U);
    WriteCmdDbEntry(buf, 0x90U + 0x000U + 1U * 24U, "mx.lvl", 0x33U, 0x44U, 0x00030010U, 32U, 0x20U);
    WriteCmdDbEntry(buf, 0x90U + 0x000U + 2U * 24U, "xo.lvl", 0x55U, 0x66U, 0x000300D0U,  8U, 0x40U);

    for (i = 0U; i < 9U; ++i) {
        WriteLe16(buf, 0x90U + 0x200U + 0x00U + i * 2U, kCxLut[i]);
    }
    for (i = 0U; i < 10U; ++i) {
        WriteLe16(buf, 0x90U + 0x200U + 0x20U + i * 2U, kMxLut[i]);
    }
    for (i = 0U; i < 4U; ++i) {
        WriteLe16(buf, 0x90U + 0x200U + 0x40U + i * 2U, kXoLut[i]);
    }

    /* VRM entries */
    WriteCmdDbEntry(buf, 0x90U + 0x080U + 0U * 24U, "smpb1", 1U, 0U, 0x00040100U, 0U, 0U);
    WriteCmdDbEntry(buf, 0x90U + 0x080U + 1U * 24U, "smpb2", 2U, 0U, 0x00040110U, 0U, 0U);
    WriteCmdDbEntry(buf, 0x90U + 0x080U + 2U * 24U, "smpb3", 3U, 0U, 0x00040120U, 0U, 0U);

    /* BCM entries (including one > 32B aux_data to verify safe clamp) */
    WriteCmdDbEntry(buf, 0x90U + 0x100U + 0U * 24U, "MC0",    0U, 0U, 0x00050000U, 4U,  0x00U);
    WriteCmdDbEntry(buf, 0x90U + 0x100U + 1U * 24U, "BIGAUX", 0U, 0U, 0x00050010U, 48U, 0x10U);
    buf[0x90U + 0x340U + 0U] = 0xAAU;
    buf[0x90U + 0x340U + 1U] = 0xBBU;
    buf[0x90U + 0x340U + 2U] = 0xCCU;
    buf[0x90U + 0x340U + 3U] = 0xDDU;
    for (i = 0U; i < 48U; ++i) {
        buf[0x90U + 0x340U + 0x10U + i] = (UINT8)(0x40U + i);
    }
}

/* Mock SMC64 invoker returning direct SMC64 results (no fallback) */
static int g_MockSmcCalls = 0;

static void MockSmc64AllSupported(
    UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 x5,
    UKE_SMC_RESULT *out
)
{
    (void)x3; (void)x4; (void)x5;
    g_MockSmcCalls++;
    CHECK(x1 == 0x1ULL, "SMC64 mock expects param_id == 0x1");

    out->R0 = 0ULL;
    out->R1 = 0ULL;
    out->R2 = 0x1122ULL;
    out->R3 = 0x3344ULL;
    out->Retries = 2U;
    out->Reserved = 0U;

    if (x0 == 0x42000601ULL && (x2 == 0x02000207ULL || x2 == 0x02000201ULL)) {
        out->R1 = 1ULL;
    } else if (x0 == 0x42000207ULL && (x2 == 6ULL || x2 == 1ULL)) {
        out->R1 = 1ULL;
    } else if (x0 == 0x42000207ULL && x2 == 18ULL) {
        out->R1 = 0ULL;
    } else {
        out->R0 = UKE_SMC_NOT_SUPPORTED;
    }
}

/* Mock invoker rejecting SMC64 with -1 and succeeding on SMC32 fallback */
static void MockSmcFallbackTo32(
    UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 x5,
    UKE_SMC_RESULT *out
)
{
    (void)x1; (void)x3; (void)x4; (void)x5;
    g_MockSmcCalls++;

    if ((x0 & 0x40000000ULL) != 0ULL) {
        out->R0 = UKE_SMC_NOT_SUPPORTED;
        out->R1 = 0ULL;
        out->R2 = 0ULL;
        out->R3 = 0ULL;
        out->Retries = 1U;
        out->Reserved = 0U;
        return;
    }

    CHECK((x0 & 0xFF000000ULL) == 0x02000000ULL, "Fallback must use SMC32 0x0200xxxx");
    out->R0 = 0ULL;
    out->R1 = (x2 == 1ULL || x2 == 6ULL || x2 == 18ULL || x2 == 0x02000207ULL || x2 == 0x02000201ULL) ? 1ULL : 0ULL;
    out->R2 = 0x55ULL;
    out->R3 = 0x66ULL;
    out->Retries = 3U;
    out->Reserved = 0U;
}

static void TestCmdDb(void)
{
    UINT8 *buf = (UINT8 *)malloc(0x2000U);
    UKE_WPSS_F2A_REPORT rep;
    UKE_CMDDB_ENTRY ent;
    UINT32 err;

    CHECK(buf != NULL, "malloc CmdDb test buffer");

    /* 1. Valid Pad 7-style CmdDb */
    BuildSyntheticCmdDb(buf, 0x2000U);
    memset(&rep, 0, sizeof(rep));
    err = UkeCmdDbParse(buf, 0x2000U, &rep);
    CHECK(err == UKE_CMDDB_ERR_NONE, "valid CmdDb parse returns ERR_NONE");
    CHECK(rep.CmdDbValid == 1U, "CmdDbValid == 1");
    CHECK(rep.CmdDbMagic == 0x0C0330DBU, "CmdDbMagic == 0x0C0330DB");
    CHECK(rep.CmdDbVersion == 1U, "CmdDbVersion == 1");
    CHECK(rep.CmdDbChecksum == 0x12345678U, "CmdDbChecksum propagated");
    CHECK(rep.CmdDbStandalone == 0U, "CmdDbStandalone == 0");
    CHECK(rep.CmdDbSlaveCount == 3U, "CmdDbSlaveCount == 3 (ARC+VRM+BCM)");
    CHECK(rep.CmdDbTotalEntries == 8U, "CmdDbTotalEntries == 8");
    CHECK(rep.CmdDbAllTargetsFound == 1U, "CmdDbAllTargetsFound == 1");
    CHECK((rep.Flags & UKE_F2A_FLAG_CMDDB_VALID) != 0U, "FLAG_CMDDB_VALID set");
    CHECK((rep.Flags & UKE_F2A_FLAG_CMDDB_ALL_TARGETS) != 0U, "FLAG_CMDDB_ALL_TARGETS set");

    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].Found == 1U, "cx.lvl found");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].SlvId == 3U, "cx.lvl slv_id == 3 (ARC)");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].Addr == 0x00030000U, "cx.lvl addr == 0x30000");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].AuxLen == 32U, "cx.lvl aux_len == 32");
    /* Verify hlvl 7 -> vlvl 0x0180 (LE bytes 0x80, 0x01 at AuxData[14..15]) */
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].AuxData[14] == 0x80U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].AuxData[15] == 0x01U, "cx.lvl hlvl[7] == 0x0180");

    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_MX_LVL].Found == 1U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_MX_LVL].Addr == 0x00030010U, "mx.lvl addr == 0x30010");
    /* Verify hlvl 8 -> vlvl 0x0180 (LE bytes 0x80, 0x01 at AuxData[16..17]) */
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_MX_LVL].AuxData[16] == 0x80U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_MX_LVL].AuxData[17] == 0x01U, "mx.lvl hlvl[8] == 0x0180");

    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].Found == 1U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].Addr == 0x000300D0U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].AuxLen == 8U, "xo.lvl addr == 0x300D0, len == 8");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].AuxData[6] == 0x80U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].AuxData[7] == 0x00U, "xo.lvl hlvl[3] == 0x0080");

    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB1].Found == 1U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB1].SlvId == 4U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB1].Addr == 0x00040100U, "smpb1 VRM found");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB2].Found == 1U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB2].SlvId == 4U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB2].Addr == 0x00040110U, "smpb2 VRM found");
    CHECK(rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB3].Found == 1U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB3].SlvId == 4U &&
          rep.CmdDbEntries[UKE_CMDDB_IDX_SMPB3].Addr == 0x00040120U, "smpb3 VRM found");

    /* 2. Arbitrary BCM lookup & 32-byte aux_data clamp */
    err = UkeCmdDbLookup(buf, 0x2000U, "MC0", &ent);
    CHECK(err == UKE_CMDDB_ERR_NONE && ent.Found == 1U && ent.SlvId == 5U &&
          ent.Addr == 0x00050000U && ent.AuxLen == 4U && ent.AuxData[0] == 0xAAU && ent.AuxData[3] == 0xDDU,
          "BCM MC0 lookup succeeds");

    err = UkeCmdDbLookup(buf, 0x2000U, "BIGAUX", &ent);
    CHECK(err == UKE_CMDDB_ERR_NONE && ent.Found == 1U && ent.AuxLen == 48U &&
          ent.AuxData[0] == 0x40U && ent.AuxData[31] == 0x5FU,
          "aux_data > 32B clamped safely to 32 bytes");

    err = UkeCmdDbLookup(buf, 0x2000U, "missing", &ent);
    CHECK(err == UKE_CMDDB_ERR_NONE && ent.Found == 0U, "missing key returns Found=0");

    /* 3. Error & bounds checks */
    err = UkeCmdDbParse(buf, 0x40U, &rep);
    CHECK(err == UKE_CMDDB_ERR_BAD_SIZE && rep.CmdDbValid == 0U, "reject truncated CmdDb < 0x90");

    BuildSyntheticCmdDb(buf, 0x2000U);
    WriteLe32(buf, 0x04U, 0xBAD0BEEFU);
    err = UkeCmdDbParse(buf, 0x2000U, &rep);
    CHECK(err == UKE_CMDDB_ERR_BAD_MAGIC && rep.CmdDbValid == 0U && rep.CmdDbMagic == 0xBAD0BEEFU,
          "reject bad CmdDb magic while preserving raw magic");

    BuildSyntheticCmdDb(buf, 0x2000U);
    WriteLe32(buf, 0x00U, 2U);
    err = UkeCmdDbParse(buf, 0x2000U, &rep);
    CHECK(err == UKE_CMDDB_ERR_BAD_VERSION && rep.CmdDbValid == 0U, "reject bad CmdDb version");

    BuildSyntheticCmdDb(buf, 0x2000U);
    WriteLe16(buf, 0x08U + 0x06U, 5000U); /* huge entry count beyond 0x2000 */
    err = UkeCmdDbParse(buf, 0x2000U, &rep);
    CHECK(err == UKE_CMDDB_ERR_BOUNDS && rep.CmdDbValid == 0U, "reject OOB CmdDb entry table");

    BuildSyntheticCmdDb(buf, 0x2000U);
    WriteLe16(buf, 0x90U + 0x000U + 0x16U, 0xFFE0U); /* OOB aux offset for cx.lvl */
    err = UkeCmdDbParse(buf, 0x2000U, &rep);
    CHECK(err == UKE_CMDDB_ERR_BOUNDS && rep.CmdDbAllTargetsFound == 0U, "reject OOB CmdDb aux data");

    free(buf);
}

static void TestRscAndQmp(void)
{
    UINT8 *rsc = (UINT8 *)malloc(0x2000U);
    UINT8 *qmp = (UINT8 *)malloc(0x1000U);
    UKE_WPSS_F2A_REPORT rep;

    CHECK(rsc != NULL && qmp != NULL, "malloc RSC/QMP test buffers");

    /* 1. RSC v3.0 (Pad 7 verified layout: +0x20/+0x24/+0x28/+0x2C) */
    memset(rsc, 0, 0x2000U);
    WriteLe32(rsc, UKE_RSC_REG_DRV_ID, 0x00030001U);           /* major=3, minor=0, step=1 */
    WriteLe32(rsc, UKE_RSC_REG_SOLVER_CONFIG, 0x00000001U);
    WriteLe32(rsc, UKE_RSC_REG_PRNT_CHLD_CONFIG, (16U << 27U) | (8U << 12U));
    WriteLe32(rsc, UKE_RSC_REG_IRQ_ENABLE, 0x00000018U);
    WriteLe32(rsc, UKE_RSC_REG_IRQ_STATUS, 0x00000000U);
    /* TCS 3: +0x0D00 + 3*0x2A0 = +0x14E0 */
    WriteLe32(rsc, 0x14E0U + 0x20U, 0x00000003U); /* WaitForCmpl */
    WriteLe32(rsc, 0x14E0U + 0x24U, 0x00010000U); /* Control */
    WriteLe32(rsc, 0x14E0U + 0x28U, 0x00000001U); /* Status (IDLE=1) */
    WriteLe32(rsc, 0x14E0U + 0x2CU, 0x00000000U); /* CmdEnable */
    /* TCS 4: +0x0D00 + 4*0x2A0 = +0x1780 */
    WriteLe32(rsc, 0x1780U + 0x20U, 0x00000000U);
    WriteLe32(rsc, 0x1780U + 0x24U, 0x00000000U);
    WriteLe32(rsc, 0x1780U + 0x28U, 0x00000001U);
    WriteLe32(rsc, 0x1780U + 0x2CU, 0x00000000U);

    memset(&rep, 0, sizeof(rep));
    UkeRscReadRo(rsc, 0x2000U, &rep);
    CHECK(rep.RscMajorVer == 3U && rep.RscMinorVer == 0U && rep.RscStepVer == 1U, "RSC v3.0 version decode");
    CHECK(rep.RscSolverConfig == 1U && rep.RscIrqEnable == 0x18U, "RSC global regs");
    CHECK(rep.RscTcs3.TcsIndex == 3U && rep.RscTcs3.TcsBaseOffset == 0x14E0U, "RSC TCS3 base");
    CHECK(rep.RscTcs3.WaitForCmpl == 3U && rep.RscTcs3.Control == 0x10000U && rep.RscTcs3.Status == 1U, "RSC v3.0 TCS3 regs");
    CHECK(rep.RscTcs4.TcsIndex == 4U && rep.RscTcs4.TcsBaseOffset == 0x1780U && rep.RscTcs4.Status == 1U, "RSC v3.0 TCS4 regs");

    /* 2. RSC v2.7 fallback offsets (+0x10/+0x14/+0x18/+0x1C) */
    memset(rsc, 0, 0x2000U);
    WriteLe32(rsc, UKE_RSC_REG_DRV_ID, 0x00020700U);
    WriteLe32(rsc, 0x14E0U + 0x14U, 0x00010000U);
    WriteLe32(rsc, 0x14E0U + 0x18U, 0x00000001U);
    memset(&rep, 0, sizeof(rep));
    UkeRscReadRo(rsc, 0x2000U, &rep);
    CHECK(rep.RscMajorVer == 2U && rep.RscMinorVer == 7U, "RSC v2.7 version decode");
    CHECK(rep.RscTcs3.Control == 0x10000U && rep.RscTcs3.Status == 1U, "RSC v2.7 TCS3 fallback offsets");

    /* 3. AOSS QMP valid & invalid */
    memset(qmp, 0, 0x1000U);
    WriteLe32(qmp, UKE_QMP_REG_MAGIC, UKE_QMP_DESC_MAGIC);
    WriteLe32(qmp, UKE_QMP_REG_VERSION, 1U);
    WriteLe32(qmp, UKE_QMP_REG_FEATURES, 0x00000000U);
    WriteLe32(qmp, UKE_QMP_REG_UCORE_LINK_STATE, 0x0000FFFFU);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_LINK_STATE, 0x0000FFFFU);
    WriteLe32(qmp, UKE_QMP_REG_UCORE_CH_STATE, 0x0000FFFFU);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_CH_STATE, 0x0000FFFFU);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_MBOX_SIZE, 0x00000060U);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_MBOX_OFFSET, 0x00000040U);

    memset(&rep, 0, sizeof(rep));
    UkeQmpReadRo(qmp, 0x1000U, &rep);
    CHECK(rep.QmpValid == 1U && (rep.Flags & UKE_F2A_FLAG_QMP_VALID) != 0U, "QMP valid");
    CHECK(rep.QmpMagic == 0x4D41494CU && rep.QmpVersion == 1U, "QMP MAIL v1");
    CHECK(rep.QmpUcoreLinkState == 0x0000FFFFU && rep.QmpMcoreMboxSize == 0x60U && rep.QmpMcoreMboxOffset == 0x40U,
          "QMP fields parsed");

    WriteLe32(qmp, UKE_QMP_REG_MAGIC, 0x00000000U);
    memset(&rep, 0, sizeof(rep));
    UkeQmpReadRo(qmp, 0x1000U, &rep);
    CHECK(rep.QmpValid == 0U && (rep.Flags & UKE_F2A_FLAG_QMP_VALID) == 0U, "invalid QMP magic rejected");

    free(rsc);
    free(qmp);
}

static void TestSmmuRo(void)
{
    UINT8 *mmio = (UINT8 *)malloc(UKE_WPSS_SMMU_RO_MAP_SPAN);
    UKE_WPSS_SMMU_RO_REPORT rep;
    UINT32 idr0;
    UINT32 idr1;
    UINT32 idr2;
    UINT32 idr7;
    UINT32 i;

    CHECK(mmio != NULL, "malloc 0x2000 SMMU GR0+GR1 test buffer");

    /* 1. Realistic Pad 7 SMMUv500 (4 KiB page size, NUMSMRG=128, NUMCB=96, 0x1C00 handoff) */
    memset(mmio, 0, UKE_WPSS_SMMU_RO_MAP_SPAN);
    idr0 = (1U << 30U) | (1U << 29U) | (1U << 28U) | (1U << 27U) | (1U << 8U) | 128U;
    idr1 = (0U << 31U) | (3U << 28U) | (4U << 16U) | 96U;
    idr2 = (2U << 8U) | (2U << 4U) | 2U;
    idr7 = (2U << 4U) | 1U;

    WriteLe32(mmio, UKE_SMMU_GR0_CR0,  0x00000000U); /* EXIDENABLE=0 */
    WriteLe32(mmio, UKE_SMMU_GR0_IDR0, idr0);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR1, idr1);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR2, idr2);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR7, idr7);

    /* SMR[0] = display handoff SID 0x1C00 mask 0x02 -> CB 0 */
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 0U * 4U, 0x80021C00U);
    WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + 0U * 4U, 0x00000000U); /* TYPE=0, CBNDX=0 */
    /* SMR[1] = another valid stream SID 0x0800 -> CB 2 */
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 1U * 4U, 0x80000800U);
    WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + 1U * 4U, 0x00000002U); /* TYPE=0, CBNDX=2 */
    /* CBAR[0], CBAR[1], CBAR[2] non-zero; CBAR[3] == 0 (free!) */
    WriteLe32(mmio, UKE_SMMU_GR1_CBAR_BASE + 0U * 4U, 0x00010000U);
    WriteLe32(mmio, UKE_SMMU_GR1_CBAR_BASE + 1U * 4U, 0x00010000U); /* occupied via CBAR even w/o S2CR */
    WriteLe32(mmio, UKE_SMMU_GR1_CBAR_BASE + 2U * 4U, 0x00010000U);

    memset(&rep, 0, sizeof(rep));
    UkeSmmuReadRo(mmio, UKE_WPSS_SMMU_RO_MAP_SPAN, &rep);

    CHECK(rep.SmmuValid == 1U && (rep.Flags & UKE_SMMU_RO_FLAG_VALID) != 0U, "SMMU valid");
    CHECK(rep.NumSmrg == 128U && rep.NumCb == 96U && rep.NumS2Cb == 4U, "IDR0/1 counts");
    CHECK(rep.PageSizeBytes == 4096U && rep.NumPageNdxb == 3U && rep.CbBaseOffset == 0x10000ULL, "4 KiB page & CB base");
    CHECK(rep.S1ts == 1U && rep.S2ts == 1U && rep.Nts == 1U && rep.Smsc == 1U && rep.Exids == 1U && rep.ExidEnabled == 0U,
          "IDR0 feature bits");
    CHECK(rep.Ias == 2U && rep.Oas == 2U && rep.Ubs == 2U && rep.Idr7Major == 2U && rep.Idr7Minor == 1U,
          "IDR2/7 decode");
    CHECK(rep.CbarReadable == 1U && (rep.Flags & UKE_SMMU_RO_FLAG_CBAR_READABLE) != 0U, "CBAR readable");
    CHECK(rep.ValidSmrCount == 2U && rep.NonZeroCbarCount == 3U, "active SMR & CBAR counts");
    CHECK(rep.DisplayHandoffFound == 1U && rep.DisplayHandoffSmrIdx == 0U && rep.DisplayHandoffCbIdx == 0U,
          "display handoff 0x1C00 detected");
    CHECK(rep.FirstFreeSmr == 2U, "FirstFreeSmr == 2");
    CHECK(rep.FirstFreeCb == 3U, "FirstFreeCb == 3 (skips CB0/CB2 S2CR and CB1 non-zero CBAR)");

    /* 2. EXIDENABLE == 1 mode (S2CR bit 10 = EXIDVALID) */
    WriteLe32(mmio, UKE_SMMU_GR0_CR0, (1U << 3U));
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 0U * 4U, 0x00021C00U); /* bit 31 is part of mask in EXID mode */
    WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + 0U * 4U, (1U << 10U) | 5U);
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 1U * 4U, 0x00000000U);
    WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + 1U * 4U, 0x00000000U);
    memset(&rep, 0, sizeof(rep));
    UkeSmmuReadRo(mmio, UKE_WPSS_SMMU_RO_MAP_SPAN, &rep);
    CHECK(rep.ExidEnabled == 1U && rep.DisplayHandoffFound == 1U && rep.DisplayHandoffCbIdx == 5U,
          "EXID mode detects 0x1C00 via S2CR.EXIDVALID");
    CHECK(rep.FirstFreeSmr == 1U && rep.FirstFreeCb == 3U, "EXID mode free slots");

    /* 3. 64 KiB page size -> CBAR NOT at +0x1000, so CbarReadable must be 0 and CB1 becomes free */
    WriteLe32(mmio, UKE_SMMU_GR0_CR0, 0x00000000U);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR1, (1U << 31U) | (2U << 28U) | 16U);
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 0U * 4U, 0x80021C00U);
    WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + 0U * 4U, 0x00000000U);
    WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + 1U * 4U, 0x00000000U);
    memset(&rep, 0, sizeof(rep));
    UkeSmmuReadRo(mmio, UKE_WPSS_SMMU_RO_MAP_SPAN, &rep);
    CHECK(rep.PageSizeBytes == 65536U && rep.CbarReadable == 0U && rep.CbBaseOffset == (8ULL * 65536ULL),
          "64 KiB page size disables GR1 CBAR read inside 0x2000 map");
    CHECK(rep.FirstFreeCb == 1U, "without CBAR, CB1 (unreferenced by S2CR) is selected");

    /* 4. Full SMR & CB tables -> INVALID_IDX */
    memset(mmio, 0, UKE_WPSS_SMMU_RO_MAP_SPAN);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR0, (1U << 30U) | (1U << 27U) | 4U);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR1, 4U);
    for (i = 0U; i < 4U; ++i) {
        WriteLe32(mmio, UKE_SMMU_GR0_SMR_BASE  + i * 4U, 0x80001000U + i);
        WriteLe32(mmio, UKE_SMMU_GR0_S2CR_BASE + i * 4U, i);
        WriteLe32(mmio, UKE_SMMU_GR1_CBAR_BASE + i * 4U, 0x00010000U);
    }
    memset(&rep, 0, sizeof(rep));
    UkeSmmuReadRo(mmio, UKE_WPSS_SMMU_RO_MAP_SPAN, &rep);
    CHECK(rep.FirstFreeSmr == UKE_SMMU_INVALID_IDX && rep.FirstFreeCb == UKE_SMMU_INVALID_IDX,
          "full SMR/CB returns UKE_SMMU_INVALID_IDX");
    CHECK(rep.DisplayHandoffFound == 0U, "no 0x1C00 handoff when absent");

    /* 5. All-ones / all-zeros invalid IDR rejection */
    WriteLe32(mmio, UKE_SMMU_GR0_IDR0, 0xFFFFFFFFU);
    WriteLe32(mmio, UKE_SMMU_GR0_IDR1, 0xFFFFFFFFU);
    memset(&rep, 0, sizeof(rep));
    UkeSmmuReadRo(mmio, UKE_WPSS_SMMU_RO_MAP_SPAN, &rep);
    CHECK(rep.SmmuValid == 0U, "0xFFFFFFFF IDR0/1 marked invalid");

    free(mmio);
}

/* =========================================================================
 * Gate F2b Unit Tests: Power (RSC/VRM/ARC/QMP), PIL (TCSR/SMEM/SMP2P/ELF/SMC),
 * IPC (GLINK/QRTR/QMI), SMMU (3-Level LPAE), and CE0..3 (SRNG/MSI/HTC_READY)
 * ========================================================================= */

typedef struct _MOCK_POWER_HW {
    UINT8 *Rsc;
    UINT8 *Qmp;
    UINT32 MboxOff;
    UINT64 TimeUs;
    UINT32 IpccKickCount;
    UINT32 LastIpccVal;
    char   LastJson[64];
    UINT32 JsonSendCount;
} MOCK_POWER_HW;

static UINT64 MockPowerGetTimeUs(void *userCtx)
{
    MOCK_POWER_HW *hw = (MOCK_POWER_HW *)userCtx;
    return hw->TimeUs;
}

static void MockPowerDelayUs(void *userCtx, UINT32 us)
{
    MOCK_POWER_HW *hw = (MOCK_POWER_HW *)userCtx;
    hw->TimeUs += (UINT64)us;
    /* Simulate RSC AMC completion: TCS3 control trigger clears and IRQ_STATUS bit 3 sets */
    if (hw->Rsc != NULL) {
        UINT32 tcs3 = UKE_RSC_TCS_BASE_OFFSET + 3U * UKE_RSC_TCS_STRIDE;
        UINT32 ctrl = ReadLe32(hw->Rsc, tcs3 + UKE_RSC_V3_TCS_CONTROL);
        if ((ctrl & UKE_RSC_AMC_MODE_TRIGGER) != 0U) {
            WriteLe32(hw->Rsc, tcs3 + UKE_RSC_V3_TCS_STATUS, UKE_RSC_STATUS_IDLE_BIT);
            WriteLe32(hw->Rsc, UKE_RSC_REG_IRQ_STATUS, (1U << 3U));
        }
    }
}

static void MockPowerIpccKick(void *userCtx, UINT16 clientId, UINT16 signalId)
{
    MOCK_POWER_HW *hw = (MOCK_POWER_HW *)userCtx;
    hw->IpccKickCount++;
    hw->LastIpccVal = ((UINT32)clientId << 16U) | (UINT32)signalId;
    if (clientId == UKE_QMP_IPCC_CLIENT_AOP && signalId == UKE_QMP_IPCC_SIG_AOP && hw->Qmp != NULL) {
        /* Simulate AOP accepting QMP link/channel handshake and consuming 64B mailbox TX */
        if (ReadLe32(hw->Qmp, UKE_QMP_REG_MCORE_CH_ACK) == UKE_QMP_STATE_CONNECTED) {
            WriteLe32(hw->Qmp, UKE_QMP_REG_UCORE_CH_ACK, UKE_QMP_STATE_CONNECTED);
        }
        if (ReadLe32(hw->Qmp, hw->MboxOff) == UKE_QMP_MSG_LEN_BYTES) {
            memcpy(hw->LastJson, hw->Qmp + hw->MboxOff + 4U, UKE_QMP_MSG_LEN_BYTES);
            hw->JsonSendCount++;
            WriteLe32(hw->Qmp, hw->MboxOff, 0U);
        }
    }
}

static void TestF2bPil(UKE_POWER_CTX *power);

static void TestF2bPowerAndPil(void)
{
    UINT8 *cmdDb = (UINT8 *)malloc(0x2000U);
    UINT8 *rsc   = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *qmp   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *ipcc  = (UINT8 *)calloc(1, 0x1000U);
    MOCK_POWER_HW hw;
    UKE_TEST_ARBITER arb;
    UKE_POWER_OPS ops;
    UKE_POWER_CTX pwr;
    UKE_RSC_CMD cmds[3];
    UINT32 cmdCnt = 0U;
    char cprBuf[UKE_QMP_MSG_LEN_BYTES];
    UINT32 effMv = 0U;
    UINT32 err;

    CHECK(cmdDb && rsc && qmp && ipcc, "alloc Power test buffers");
    BuildSyntheticCmdDb(cmdDb, 0x2000U);

    /* 1. VRM batch ordering: en=1 MUST be LAST on ON; en=0 MUST be FIRST on OFF */
    err = UkePowerBuildVrmBatch(0x00040100U, 1256U, 1U, 3U, 1U, cmds, &cmdCnt);
    CHECK(err == UKE_PWR_OK && cmdCnt == 3U, "VRM ON with mode builds 3 cmds");
    CHECK(cmds[0].Addr == 0x00040100U && cmds[0].Data == 1256U, "VRM ON cmd[0]=mv");
    CHECK(cmds[1].Addr == 0x00040108U && cmds[1].Data == 3U, "VRM ON cmd[1]=mode");
    CHECK(cmds[2].Addr == 0x00040104U && cmds[2].Data == 1U, "VRM ON cmd[2]=en(1) LAST");

    err = UkePowerBuildVrmBatch(0x00040100U, 1256U, 1U, 3U, 0U, cmds, &cmdCnt);
    CHECK(err == UKE_PWR_OK && cmdCnt >= 1U && cmds[0].Addr == 0x00040104U && cmds[0].Data == 0U,
          "VRM OFF cmd[0]=en(0) FIRST");

    /* 2. CPR JSON formatting & 950 mV floor */
    err = UkePowerFormatCprJson(900U, cprBuf, &effMv);
    CHECK(err == UKE_PWR_OK && effMv == 950U, "CPR floor clamps 900 -> 950 mV");
    CHECK(strcmp(cprBuf, "{class: wlan_pdc, res: s3b.v, upval: 950}") == 0, "CPR 950 mV JSON exact");

    err = UkePowerFormatCprJson(1012U, cprBuf, &effMv);
    CHECK(err == UKE_PWR_OK && effMv == 1012U &&
          strcmp(cprBuf, "{class: wlan_pdc, res: s3b.v, upval: 1012}") == 0,
          "CPR 1012 mV JSON exact");

    /* 3. Full UkePowerWpssOn -> handover + CPR -> UkePowerWpssOff on live Pad 7 QMP/RSC layout */
    WriteLe32(rsc, UKE_RSC_REG_DRV_ID, 0x00030200U); /* v3.2.0 */
    WriteLe32(rsc, UKE_RSC_TCS_BASE_OFFSET + 3U * UKE_RSC_TCS_STRIDE + UKE_RSC_V3_TCS_STATUS, 1U);
    WriteLe32(rsc, UKE_RSC_TCS_BASE_OFFSET + 4U * UKE_RSC_TCS_STRIDE + UKE_RSC_V3_TCS_STATUS, 1U);

    WriteLe32(qmp, UKE_QMP_REG_MAGIC, UKE_QMP_DESC_MAGIC);
    WriteLe32(qmp, UKE_QMP_REG_VERSION, 1U);
    WriteLe32(qmp, UKE_QMP_REG_UCORE_LINK_STATE, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_LINK_STATE, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_UCORE_CH_STATE, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_CH_STATE, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_LINK_ACK, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_UCORE_LINK_ACK, UKE_QMP_STATE_CONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_CH_ACK, UKE_QMP_STATE_DISCONNECTED); /* live Pad 7 initial value! */
    WriteLe32(qmp, UKE_QMP_REG_UCORE_CH_ACK, UKE_QMP_STATE_DISCONNECTED);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_MBOX_OFFSET, 0x128U);
    WriteLe32(qmp, UKE_QMP_REG_MCORE_MBOX_SIZE, 0x2D8U);

    memset(&hw, 0, sizeof(hw));
    hw.Rsc = rsc; hw.Qmp = qmp; hw.MboxOff = 0x128U;
    memset(&ops, 0, sizeof(ops));
    ops.DelayUs = MockPowerDelayUs;
    ops.GetTimeUs = MockPowerGetTimeUs;
    ops.IpccKick = MockPowerIpccKick;
    ops.UserCtx = &hw;

    UkePowerCtxInit(&pwr, cmdDb, 0x2000U, rsc, 0x2000U, qmp, 0x1000U, ipcc, 0x1000U, &ops);
    UkeTestAttachArbiter(&pwr, &arb);
    err = UkePowerWpssOn(&pwr);
    CHECK(err == UKE_PWR_OK, "UkePowerWpssOn succeeds");
    CHECK(pwr.CxTurboHlvl == 7U && pwr.MxTurboHlvl == 8U && pwr.XoOnHlvl == 3U, "ARC hlvls resolved dynamically");
    CHECK(pwr.VrmVotedMask == UKE_PWR_VRM_ALL, "all 3 VRM rails voted");
    CHECK(pwr.ProxyVotedMask == UKE_PWR_ARC_ALL && pwr.QmpOpened == 1U && pwr.QmpLoadStateOn == 1U, "QMP load_state=on & proxy ARC on");
    CHECK(strcmp(hw.LastJson, "{class: image, res: load_state, name: wpss, val: on}") == 0, "QMP load_state on JSON exact");

    CHECK(UkePowerProxyArcOff(&pwr) == UKE_PWR_OK && !pwr.ProxyVotedMask && arb.ReleaseCalls == 3U,
          "handover drops only the PAS proxies");
    err = UkePowerQmpUpdateCpr(&pwr, 984U, &effMv);
    CHECK(err == UKE_PWR_OK && effMv == 984U && pwr.VrmVotedMask == UKE_PWR_VRM_ALL &&
          arb.Agg.Vrm[2].Votes[arb.Client].VoltageMv == 968U,
          "CPR update preserves all three runtime WCN supplies");
    CHECK(strcmp(hw.LastJson, "{class: wlan_pdc, res: s3b.v, upval: 984}") == 0, "QMP CPR JSON exact");

    err = UkePowerWpssOff(&pwr);
    CHECK(err == UKE_PWR_OK && !UkePowerHasVotes(&pwr) && arb.ReleaseCalls == 6U,
          "UkePowerWpssOff cleans all votes");
    CHECK(strcmp(hw.LastJson, "{class: image, res: load_state, name: wpss, val: off}") == 0, "QMP load_state off JSON exact");

    UkeTestPowerLifecycle(&pwr);
    WriteLe16(cmdDb, 0x90U + 0x200U, 0x40U);
    CHECK(UkePowerWpssOn(&pwr) == UKE_PWR_ERR_ARC_VLVL_NOT_FOUND && !UkePowerHasVotes(&pwr),
          "invalid off level rejected before taking any votes");
    WriteLe16(cmdDb, 0x90U + 0x200U, 0U);

    TestF2bPil(&pwr);
    free(cmdDb); free(rsc); free(qmp); free(ipcc);
}

typedef struct _MOCK_PIL_ENV {
    UINT8 *Smem;
    UINT8 *PilRam;
    UINT8 *MetaBuf;
    UINT64 TimeUs;
    int    MetaPinned;
    int    PilRamMapped;
    int    DcCivacCalledBeforeAuth;
    int    UnmappedBeforeAuth;
    int    MetaPinnedAtAuth;
    int    HandoverCallbackRan;
    UINT32 SuppressHandover;
    UKE_POWER_CTX *Power;
    int    Seg11Opened;
    int    AuthEbusyLeft;
    int    SuppressStopAck;
    int    FailPasShutdown;
    UINT32 GateOwned;
    UINT32 GateBusy;
    UINT32 GateEntries;
    UINT32 RejectPasCommand;
    UINT32 WakeCommand;
    UINT32 WakeCount;
    UINT32 WakeAcks;
    UINT32 WakeRequests;
    UINT32 AckBusy;
    UINT32 AckRejected;
    UINT32 WaitSleep;
    UINT32 SignalQueue;
    UINT32 SignalFlags;
    UINT32 Resumed;
    UINT32 WatchdogFired;
    int    PasShutdownCount;
    UINT32 In269Offset;
    UINT32 Out268Offset;
    UINT32 Smp2pKicks;
    UINT32 DescOffset;
    UINT32 RestartDelayUs;
    int    CursorsReadyAtAuth;
} MOCK_PIL_ENV;

static MOCK_PIL_ENV *g_MockPilEnv = NULL;

static UINT64 MockPilGetTimeUs(void *ctx) { return ((MOCK_PIL_ENV *)ctx)->TimeUs; }
static void MockPilDelayUs(void *ctx, UINT32 us)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    e->TimeUs += (UINT64)us;
    if (e->RestartDelayUs != 0U) {
        e->RestartDelayUs = us < e->RestartDelayUs ? e->RestartDelayUs - us : 0U;
        if (e->RestartDelayUs == UKE_PIL_POLL_STEP_US) {
            WriteLe32(e->Smem, e->In269Offset + 0x24U,
                      UKE_SMP2P_IN_BIT_READY | UKE_SMP2P_IN_BIT_HANDOVER);
        }
        if (e->RestartDelayUs == 0U) {
            WriteLe32(e->Smem, e->DescOffset, 0U);
            WriteLe32(e->Smem, e->DescOffset + 0x0CU, 8U);
        }
    }
}

static void MockPilDcCivac(void *ctx, void *va, UINT64 len)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    if (va == e->PilRam && len == UKE_WPSS_PIL_MEM_SIZE) {
        e->DcCivacCalledBeforeAuth = 1;
    }
}

static UINT32 MockPilAllocMeta(void *ctx, UINT32 size, void **outVa, UINT64 *outPa)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    (void)size;
    e->MetaPinned = 1;
    *outVa = e->MetaBuf;
    *outPa = 0x88000000ULL;
    return 0U;
}

static void MockPilFreeMeta(void *ctx, void *va, UINT64 pa, UINT32 size)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    (void)va; (void)pa; (void)size;
    e->MetaPinned = 0;
}

static UINT32 MockPilMapRam(void *ctx, UINT64 pa, UINT32 size, volatile UINT8 **outVa)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    CHECK(pa == UKE_WPSS_PIL_MEM_PHYS && size == UKE_WPSS_PIL_MEM_SIZE, "MapPilRam exact 0x9BB00000/25MiB");
    e->PilRamMapped = 1;
    *outVa = e->PilRam;
    return 0U;
}

static void MockPilUnmapRam(void *ctx, volatile UINT8 *va, UINT32 size)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    (void)va; (void)size;
    e->PilRamMapped = 0;
}

static UINT32 MockPilReadSeg(void *ctx, UINT32 segIdx, UINT8 *dst, UINT32 expectedBytes)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    if (segIdx == 11U) {
        e->Seg11Opened = 1;
        return 1U;
    }
    memset(dst, (int)(0xA0U + segIdx), expectedBytes);
    return 0U;
}

static UINT32 MockPilOnHandover(void *ctx)
{
    MOCK_PIL_ENV *env = (MOCK_PIL_ENV *)ctx;
    CHECK(!env->GateOwned, "handover never blocks other PAS clients");
    CHECK(env->Power->VrmVotedMask == UKE_PWR_VRM_ALL && env->Power->QmpLoadStateOn,
          "WCN supplies and load state remain active at handover");
    ++env->HandoverCallbackRan;
    return UkePowerProxyArcOff(env->Power);
}

static UINT32 MockAcquirePas(void *user, UINT32 timeoutMs)
{
    MOCK_PIL_ENV *env = (MOCK_PIL_ENV *)user;
    CHECK(!env->GateOwned && timeoutMs && timeoutMs <= UKE_PIL_PAS_WAIT_MS, "bounded PAS exclusion");
    if (env->GateBusy) {
        return UKE_PIL_ERR_PAS_GATE;
    }
    ++env->GateEntries;
    env->GateOwned = 1U;
    return UKE_PIL_OK;
}

static void MockReleasePas(void *user)
{
    MOCK_PIL_ENV *env = (MOCK_PIL_ENV *)user;
    CHECK(env->GateOwned && !env->MetaPinned && !env->PilRamMapped, "release after metadata retirement");
    env->GateOwned = 0U;
}

static void MockPilSmcInvoker(
    UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 x5,
    UKE_SMC_RESULT *out
)
{
    MOCK_PIL_ENV *e = g_MockPilEnv;
    (void)x1; (void)x2; (void)x3; (void)x4; (void)x5;
    memset(out, 0, sizeof(*out));
    if (x0 == 0xC2002403ULL) {
        CHECK(!x1 && !x2 && !x3 && !x4 && !x5, "FAST wake query has no arguments");
        out->R1 = e->SignalQueue;
        out->R2 = e->SignalFlags;
        return;
    }
    if (x0 == 0x42002402ULL) {
        CHECK(x1 == 1U && x2 == 0x153U + e->WakeAcks && !x3 && !x4 && !x5,
              "resume uses the sleeping call context");
        ++e->Resumed;
        return;
    }
    if (x0 == 0x42002401ULL) {
        CHECK(x1 == 1U && x2 == 0x153U + e->WakeAcks && x3 == 0U && x4 == 0U && x5 == 0U,
              "WAITQ_ACK passes only the current SCM call context");
        if (e->AckBusy) {
            --e->AckBusy;
            out->R0 = (UINT64)(INT64)UKE_SCM_V2_EBUSY;
            return;
        }
        ++e->WakeAcks;
        if (e->AckRejected) {
            out->R1 = 7U;
            return;
        }
    } else if (e->WakeCommand && x0 == UkeSmcMakeFnId64(UKE_SCM_SVC_PIL, e->WakeCommand)) {
        ++e->WakeRequests;
    } else {
        goto normal;
    }
    if (e->WakeCount) {
        --e->WakeCount;
        out->R0 = e->WaitSleep ? 2U : 3U;
        out->R1 = 1U;
        out->R2 = 0x153U + e->WakeAcks;
        out->R3 = 1U;
    }
    return;

normal:
    if (e->RejectPasCommand != 0U &&
        x0 == UkeSmcMakeFnId64(UKE_SCM_SVC_PIL, e->RejectPasCommand)) {
        out->R1 = 9U;
        return;
    }
    if (x0 == UkeSmcMakeFnId64(UKE_SCM_SVC_PIL, UKE_SCM_PIL_PAS_SHUTDOWN)) {
        e->PasShutdownCount++;
        if (e->FailPasShutdown != 0) {
            out->R0 = (UINT64)(INT64)-1;
        }
        return;
    }
    if (x0 == UkeSmcMakeFnId64(UKE_SCM_SVC_PIL, UKE_SCM_PIL_PAS_AUTH_AND_RESET)) {
        if (e->AuthEbusyLeft > 0) {
            e->AuthEbusyLeft--;
            out->R0 = (UINT64)(INT64)UKE_SCM_V2_EBUSY;
            return;
        }
        e->UnmappedBeforeAuth = (e->PilRamMapped == 0) ? 1 : 0;
        e->MetaPinnedAtAuth   = (e->MetaPinned == 1) ? 1 : 0;
        if (e->RestartDelayUs != 0U) {
            e->CursorsReadyAtAuth =
                ReadLe32(e->Smem, e->DescOffset + 0x04U) == 0U &&
                ReadLe32(e->Smem, e->DescOffset + 0x08U) == 0U &&
                ReadLe32(e->Smem, e->DescOffset) == 0x300U &&
                ReadLe32(e->Smem, e->DescOffset + 0x0CU) == 0x800U;
            return;
        }
        /* Simulate WPSS publishing SMP2P 0x269 "slave-kernel" ready(bit1) + handover(bit2) */
        if (e->In269Offset != 0U) {
            WriteLe32(e->Smem, e->In269Offset + 0x00U, UKE_SMP2P_MAGIC);
            WriteLe32(e->Smem, e->In269Offset + 0x04U, UKE_SMP2P_VERSION | (UKE_SMP2P_FEATURE_SSR_ACK << 8U));
            WriteLe32(e->Smem, e->In269Offset + 0x08U, ((UINT32)UKE_SMEM_HOST_WPSS) | ((UINT32)UKE_SMEM_HOST_APPS << 16U));
            WriteLe32(e->Smem, e->In269Offset + 0x0CU, 16U | (1U << 16U));
            memset(e->Smem + e->In269Offset + 0x14U, 0, 16U);
            memcpy(e->Smem + e->In269Offset + 0x14U, "slave-kernel", 12U);
            WriteLe32(e->Smem, e->In269Offset + 0x24U, UKE_SMP2P_IN_BIT_READY |
                      (e->SuppressHandover ? 0U : UKE_SMP2P_IN_BIT_HANDOVER));
        }
    }
}

static void MockPilIpccKick(void *ctx, UINT16 client, UINT16 sig)
{
    MOCK_PIL_ENV *e = (MOCK_PIL_ENV *)ctx;
    if (client == UKE_IPCC_CLIENT_WPSS && sig == UKE_IPCC_SIG_WPSS_SMP2P && e->In269Offset != 0U) {
        e->Smp2pKicks++;
        if (e->Out268Offset == 0U ||
            (ReadLe32(e->Smem, e->Out268Offset + 0x24U) & UKE_SMP2P_OUT_BIT_STOP) == 0U) {
            return;
        }
        /* Only the master-kernel stop request can trigger a stop-ack. */
        UINT32 cur = ReadLe32(e->Smem, e->In269Offset + 0x24U);
        if ((cur & UKE_SMP2P_IN_BIT_READY) != 0U && e->SuppressStopAck == 0) {
            WriteLe32(e->Smem, e->In269Offset + 0x24U, cur | UKE_SMP2P_IN_BIT_STOP_ACK);
        }
    }
}

static void BuildSyntheticWpssMdt(UINT8 *mdt, UINT32 *outSize)
{
    /* ELF32 header (52 B) + 3 PHDRs: [0] PT_NULL PHDR, [1] PT_LOAD b01, [11 -> idx 2] PT_LOAD BSS */
    /* Use 13 PHDRs matching real Pad 7 wpss.mdt geometry (seg 1..10 filesz>0, seg 11 filesz=0 BSS, seg 12 HASH) */
    const UINT32 phoff = 52U;
    const UINT32 phnum = 13U;
    UINT32 total = phoff + phnum * 32U;
    UINT32 i;

    memset(mdt, 0, total);
    mdt[0] = 0x7FU; mdt[1] = 'E'; mdt[2] = 'L'; mdt[3] = 'F';
    mdt[4] = 1U; /* ELFCLASS32 */
    mdt[5] = 1U; /* ELFDATA2LSB */
    mdt[6] = 1U;
    WriteLe16(mdt, 16U, 2U);            /* ET_EXEC */
    WriteLe16(mdt, 18U, 0xA4U);         /* EM_QDSP6 */
    WriteLe32(mdt, 24U, 0x9BB00000U);   /* e_entry */
    WriteLe32(mdt, 28U, phoff);         /* e_phoff */
    WriteLe16(mdt, 40U, 52U);           /* e_ehsize */
    WriteLe16(mdt, 42U, 32U);           /* e_phentsize */
    WriteLe16(mdt, 44U, (UINT16)phnum); /* e_phnum */

    /* Seg 1: PT_LOAD @ 0x9BB00000, filesz=0x1000, memsz=0x2000 */
    {
        UINT32 p = phoff + 1U * 32U;
        WriteLe32(mdt, p + 0U, UKE_ELF_PT_LOAD);
        WriteLe32(mdt, p + 8U, 0xFE000000U);
        WriteLe32(mdt, p + 12U, 0x9BB00000U);
        WriteLe32(mdt, p + 16U, 0x1000U);
        WriteLe32(mdt, p + 20U, 0x2000U);
        WriteLe32(mdt, p + 24U, UKE_ELF_QCOM_RELOC_BIT | 5U);
    }
    /* Seg 11: PT_LOAD BSS @ 0x9D1DE000, filesz=0, memsz=0x222000 (hits 0x9D400000 exact 25 MiB!) */
    {
        UINT32 p = phoff + 11U * 32U;
        WriteLe32(mdt, p + 0U, UKE_ELF_PT_LOAD);
        WriteLe32(mdt, p + 8U, 0xFE100000U);
        WriteLe32(mdt, p + 12U, 0x9D1DE000U);
        WriteLe32(mdt, p + 16U, 0U);
        WriteLe32(mdt, p + 20U, 0x222000U);
        WriteLe32(mdt, p + 24U, UKE_ELF_QCOM_RELOC_BIT | 4U);
    }
    /* Seg 12: HASH segment (must be ignored by loader) */
    {
        UINT32 p = phoff + 12U * 32U;
        WriteLe32(mdt, p + 0U, 0U);
        WriteLe32(mdt, p + 16U, 0x1000U);
        WriteLe32(mdt, p + 20U, 0x1000U);
        WriteLe32(mdt, p + 24U, UKE_ELF_QCOM_TYPE_HASH);
    }
    for (i = 2U; i <= 10U; ++i) {
        UINT32 p = phoff + i * 32U;
        WriteLe32(mdt, p + 0U, 0U); /* unused in synthetic */
    }
    *outSize = total;
}

static UINT32 MockPilCheckWdog(void *context)
{
    return ((const MOCK_PIL_ENV *)context)->WatchdogFired;
}

static void TestF2bPil(UKE_POWER_CTX *power)
{
    UKE_TEST_ARBITER *arb = (UKE_TEST_ARBITER *)power->ArbSession;
    UINT8 *smem   = (UINT8 *)malloc(UKE_WPSS_SMEM_SPAN);
    UINT8 *tcsr   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *ipcc   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pilRam = (UINT8 *)malloc(UKE_WPSS_PIL_MEM_SIZE);
    UINT8 *meta   = (UINT8 *)calloc(1, 0x2000U);
    UINT8  mdt[1024];
    UINT32 mdtSz = 0U;
    UKE_PIL_ELF_PLAN plan;
    MOCK_PIL_ENV env;
    UKE_PIL_OPS ops;
    UKE_PIL_CTX pil;
    UINT32 inOff = 0U, inSz = 0U, existed = 0U;
    UINT32 err;

    CHECK(smem && tcsr && ipcc && pilRam && meta, "alloc PIL test buffers");
    BuildSyntheticSmemImage(smem, 1, 32U);
    /* Remove 0x268/0x269 so UkeSmemAllocUncached allocates fresh 0x268 like live Pad 7! */
    /* Reset uncached free pointer to right after GLINK 0x1DE (0x20 + 48 + 80 = 0xA0) and cached to end */
    WriteLe32(smem, 0x00100000U + 0x0CU, 0x20U + 48U + 80U);
    WriteLe32(smem, 0x00100000U + 0x10U, 0x00010000U);

    memset(&env, 0, sizeof(env));
    env.Power = power;
    env.Smem = smem;
    env.PilRam = pilRam;
    env.MetaBuf = meta;
    env.AuthEbusyLeft = 2; /* verify -12 EBUSY retry loop! */
    g_MockPilEnv = &env;

    memset(&ops, 0, sizeof(ops));
    ops.DelayUs       = MockPilDelayUs;
    ops.GetTimeUs     = MockPilGetTimeUs;
    ops.IpccKick      = MockPilIpccKick;
    ops.SmcInvoke     = MockPilSmcInvoker;
    ops.AcquirePas    = MockAcquirePas;
    ops.ReleasePas    = MockReleasePas;
    ops.DcCivacRange  = MockPilDcCivac;
    ops.AllocMetaBuf  = MockPilAllocMeta;
    ops.FreeMetaBuf   = MockPilFreeMeta;
    ops.MapPilRam     = MockPilMapRam;
    ops.UnmapPilRam   = MockPilUnmapRam;
    ops.ReadSegment   = MockPilReadSeg;
    ops.OnHandover    = MockPilOnHandover;
    ops.CheckWdogFired = MockPilCheckWdog;
    ops.UserCtx       = &env;

    /* Pre-allocate 0x269 slot in SMEM (left blank until MockPilSmcInvoker populates it on AUTH_AND_RESET) */
    err = UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_SMP2P_IN,
                               UKE_SMP2P_ITEM_SIZE, &ops, &inOff, &inSz, &existed);
    CHECK(err == UKE_PIL_OK && inOff != 0U && existed == 0U, "pre-reserve 0x269 SMEM slot for mock WPSS");
    env.In269Offset = inOff;

    BuildSyntheticWpssMdt(mdt, &mdtSz);
    err = UkePilParseMdt(mdt, mdtSz, &plan);
    CHECK(err == UKE_PIL_OK && plan.LoadableCount == 2U && plan.MinPa == 0x9BB00000U &&
          plan.RelocSize == UKE_WPSS_PIL_MEM_SIZE, "ELF32 MDT parse exact 25 MiB");
    CHECK(plan.Segments[1].Index == 11U && plan.Segments[1].NeedsFile == 0U, "seg 11 marked BSS no-file");

    UkePilCtxInit(&pil, smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, ipcc, 0x1000U, &ops);
    CHECK(UkePowerWpssOn(power) == UKE_PWR_OK && power->ProxyVotedMask == UKE_PWR_ARC_ALL,
          "cold PAS boot owns all proxies");
    env.GateBusy = 1U;
    CHECK(UkePilBoot(&pil, mdt, mdtSz) == UKE_PIL_ERR_PAS_GATE && !env.GateEntries &&
          !env.MetaPinned && env.AuthEbusyLeft == 2, "busy GPU prevents PAS and metadata allocation");
    CHECK(power->ProxyVotedMask == UKE_PWR_ARC_ALL, "busy gate cannot trigger handover");
    env.GateBusy = 0U;
    err = UkePilBoot(&pil, mdt, mdtSz);
    CHECK(!env.GateOwned && env.GateEntries == 1U, "one gate per firmware image");
    CHECK(err == UKE_PIL_OK && pil.FirmwareRunning == 1U, "successful PIL boot retains firmware ownership");
    CHECK(env.Seg11Opened == 0, "seg 11 never attempted file open");
    CHECK(env.DcCivacCalledBeforeAuth == 1, "DcCivacRange called before PAS_AUTH_AND_RESET");
    CHECK(env.UnmappedBeforeAuth == 1, "PIL RAM unmapped before PAS_AUTH_AND_RESET");
    CHECK(env.MetaPinnedAtAuth == 1 && env.MetaPinned == 0, "meta_pa pinned during auth and freed AFTER");
    CHECK(pil.Diag.SmcEbusyRetries == 2U, "SMC -12 EBUSY retried twice");
    CHECK(pil.Diag.ReadyReceived == 1U && pil.Diag.HandoverReceived == 1U && env.HandoverCallbackRan == 1,
          "SMP2P ready + handover + proxy drop callback ran");
    CHECK(!power->ProxyVotedMask && power->VrmVotedMask == UKE_PWR_VRM_ALL,
          "cold boot handover removed ARC proxies only");
    CHECK(pilRam[0] == 0xA1U && pilRam[0x1000] == 0x00U && pilRam[0x16DE000U] == 0x00U,
          "seg 1 copied & BSS tail + seg 11 zero-filled");

    env.Out268Offset = pil.Smp2pOutOffset;
    {
        UKE_SMP2P_IN_STATE state;
        UINT32 kicks = env.Smp2pKicks;
        UINT32 outFlags = env.Out268Offset + 0x10U;
        UINT32 inFlags = inOff + 0x10U;
        WriteLe32(smem, outFlags, 0x80U);
        WriteLe32(smem, inFlags, UKE_SMP2P_FLAGS_RESTART_DONE);
        CHECK(UkeSmp2pPollInbound(&pil, &state) == UKE_PIL_OK &&
              ReadLe32(smem, outFlags) == (0x80U | UKE_SMP2P_FLAGS_RESTART_ACK) &&
              env.Smp2pKicks == kicks + 1U, "acknowledge restart without changing other flags");
        CHECK(UkeSmp2pPollInbound(&pil, &state) == UKE_PIL_OK &&
              env.Smp2pKicks == kicks + 1U && state.StopAck == 0U, "no duplicate restart kick or false stop");
        WriteLe32(smem, inFlags, 0U);
        CHECK(UkeSmp2pPollInbound(&pil, &state) == UKE_PIL_OK &&
              ReadLe32(smem, outFlags) == 0x80U && env.Smp2pKicks == kicks + 2U,
              "acknowledge the falling restart toggle");
        pil.Smp2pFeatures = 0U;
        WriteLe32(smem, inFlags, UKE_SMP2P_FLAGS_RESTART_DONE);
        CHECK(UkeSmp2pPollInbound(&pil, &state) == UKE_PIL_OK &&
              ReadLe32(smem, outFlags) == 0x80U && env.Smp2pKicks == kicks + 2U,
              "no restart acknowledgement without negotiation");
        WriteLe32(smem, inFlags, 0U);
        pil.Smp2pFeatures = UKE_SMP2P_FEATURE_SSR_ACK;
    }
    err = UkePilShutdown(&pil);
    CHECK(err == UKE_PIL_OK && pil.Diag.StopAckReceived == 1U, "UkePilShutdown stop -> stop-ack -> PAS_SHUTDOWN");

    CHECK(pil.FirmwareRunning == 0U, "successful PAS shutdown releases firmware ownership");

    CHECK(UkePowerWpssOff(power) == UKE_PWR_OK && !UkePowerHasVotes(power),
          "D0 exit releases runtime votes after secure stop");
    CHECK(UkePowerWpssOn(power) == UKE_PWR_OK && power->ProxyVotedMask == UKE_PWR_ARC_ALL,
          "D0 entry re-arms each proxy for fresh firmware");

    /* Re-enumeration replaces the host context but retains SMEM, including
     * the previous READY, HANDOVER, STOP_ACK and both FIFO positions. */
    err = UkeSmemGetItem(smem, UKE_WPSS_SMEM_SPAN, UKE_SMEM_ITEM_GLINK_DESC,
                         0U, &env.DescOffset, &inSz, &existed);
    CHECK(err == UKE_PIL_OK && inSz >= UKE_GLINK_DESC_SIZE, "retained GLINK descriptor");
    WriteLe32(smem, env.DescOffset, 0x300U);
    WriteLe32(smem, env.DescOffset + 0x04U, 0x300U);
    WriteLe32(smem, env.DescOffset + 0x08U, 0x800U);
    WriteLe32(smem, env.DescOffset + 0x0CU, 0x800U);
    env.RestartDelayUs = 3U * UKE_PIL_POLL_STEP_US;
    env.HandoverCallbackRan = 0;
    UkePilCtxInit(&pil, smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, ipcc, 0x1000U, &ops);
    err = UkePilBoot(&pil, mdt, mdtSz);
    CHECK(err == UKE_PIL_OK && env.RestartDelayUs == 0U && env.HandoverCallbackRan == 1,
          "warm boot must wait for fresh WPSS state before dropping proxy votes");
    CHECK(env.CursorsReadyAtAuth, "only APSS FIFO cursors reset before AUTH_AND_RESET");
    CHECK(pil.Diag.RestartWaitPolls == 3U && pil.Diag.PreviousTxTail == 0x300U &&
          pil.Diag.PreviousRxHead == 0x800U, "peer TX tail must reset even after STOP_ACK clears");
    CHECK(!power->ProxyVotedMask, "warm firmware handover released the new proxies");
    CHECK(UkePilShutdown(&pil) == UKE_PIL_OK, "warm boot can stop again");
    CHECK(UkePowerWpssOff(power) == UKE_PWR_OK && UkePowerWpssOn(power) == UKE_PWR_OK,
          "recovery re-arms votes after stop");

    env.HandoverCallbackRan = 0;
    env.SuppressHandover = 1U;
    CHECK(UkePilBoot(&pil, mdt, mdtSz) == UKE_PIL_OK && pil.Diag.ReadyReceived &&
          !pil.HandoverDelivered && !env.HandoverCallbackRan &&
          power->ProxyVotedMask == UKE_PWR_ARC_ALL, "READY alone retains PAS votes");
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_OK && !env.HandoverCallbackRan,
          "no release on missing handover");
    WriteLe32(smem, inOff + 0x24U, UKE_SMP2P_IN_BIT_HANDOVER | UKE_SMP2P_IN_BIT_STOP_ACK);
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_OK && !env.HandoverCallbackRan,
          "no late handover on stale stop acknowledgement");
    WriteLe32(smem, inOff + 0x24U, UKE_SMP2P_IN_BIT_READY | UKE_SMP2P_IN_BIT_HANDOVER);
    memcpy(smem + inOff + 0x14U, "slave-kernelxxxx", 16U);
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_OK && !env.HandoverCallbackRan &&
          power->ProxyVotedMask == UKE_PWR_ARC_ALL, "unterminated name cannot grant handover");
    memset(smem + inOff + 0x14U + 12U, 0, 4U);
    arb->FailAddress = power->MxAddr;
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_ERR_HANDOVER && pil.Diag.HandoverReceived &&
          !pil.HandoverDelivered && env.HandoverCallbackRan == 1, "late release failure stays pending");
    CHECK(power->ProxyVotedMask == UKE_PWR_ARC_MX, "only MX awaits late retry");
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_OK && pil.HandoverDelivered &&
          !power->ProxyVotedMask && env.HandoverCallbackRan == 2, "retry completes late handover");
    CHECK(UkePilPollHandover(&pil) == UKE_PIL_OK && env.HandoverCallbackRan == 2,
          "no duplicate late callback");
    CHECK(UkePilShutdown(&pil) == UKE_PIL_OK, "late handover permits clean shutdown");

    CHECK(UkePowerWpssOff(power) == UKE_PWR_OK && UkePowerWpssOn(power) == UKE_PWR_OK,
          "new boot after delayed handover");
    env.SuppressHandover = 0U;
    arb->FailAddress = power->MxAddr;
    CHECK(UkePilBoot(&pil, mdt, mdtSz) == UKE_PIL_ERR_HANDOVER &&
          pil.FirmwareRunning && !pil.HandoverDelivered, "handover error requires cooperative rollback");
    CHECK(UkePilShutdown(&pil) == UKE_PIL_OK, "failed handover can stop safely");
    CHECK(power->ProxyVotedMask == UKE_PWR_ARC_MX && UkePowerWpssOff(power) == UKE_PWR_OK &&
          !UkePowerHasVotes(power), "rollback retires outstanding MX after secure stop");
    CHECK(UkePowerWpssOn(power) == UKE_PWR_OK, "restart after partial release");

    env.WatchdogFired = 1U;
    err = UkePilBoot(&pil, mdt, mdtSz);
    CHECK(err == UKE_PIL_ERR_WDOG_FIRED && pil.FirmwareRunning == 1U,
          "an IRQ after AUTH_AND_RESET fails the boot and retains firmware ownership");
    env.WatchdogFired = 0U;

    /* Stop-ack timeout: the PAS_SHUTDOWN SMC can block inside EL3, so it must
     * be skipped entirely and the error reported to the caller. */
    env.SuppressStopAck = 1;
    env.PasShutdownCount = 0;
    {
        UINT64 beforeUs = env.TimeUs;

        /* Clear the stop-ack latched by the previous successful shutdown. */
        WriteLe32(env.Smem, env.In269Offset + 0x24U,
                  ReadLe32(env.Smem, env.In269Offset + 0x24U) & ~UKE_SMP2P_IN_BIT_STOP_ACK);

        err = UkePilShutdown(&pil);
        CHECK(err == UKE_PIL_ERR_STOP_TIMEOUT, "UkePilShutdown reports stop-ack timeout");
        CHECK(pil.Diag.StopAckReceived == 0U, "stop-ack not latched on timeout");
        CHECK(pil.FirmwareRunning == 1U, "stop timeout keeps firmware ownership for a later attempt");
        CHECK(pil.Diag.LastStep == 32U && pil.Diag.LastError == UKE_PIL_ERR_STOP_TIMEOUT,
              "stop-ack timeout records LastStep=32 / LastError=STOP_TIMEOUT");
        CHECK(env.PasShutdownCount == 0, "PAS_SHUTDOWN skipped when stop-ack timed out");
        CHECK(env.TimeUs >= beforeUs + ((UINT64)UKE_PIL_STOP_TIMEOUT_MS * 1000ULL),
              "stop-ack wait bounded by 5000 ms before giving up");
    }
    err = UkePilPasShutdown(&pil);
    CHECK(err == UKE_PIL_ERR_STOP_TIMEOUT && env.PasShutdownCount == 0,
          "UkePilPasShutdown refuses to issue PAS_SHUTDOWN without stop-ack");
    env.SuppressStopAck = 0;

    /* VISIBILITY: if inbound 0x269 is not visible before the request, the
     * pre-state is UNKNOWN, not 0. The first 1 the mock would publish later
     * must never be accepted as a 0->1 edge, and no PAS_SHUTDOWN may run. */
    {
        UINT64 beforeUs = env.TimeUs;
        UINT32 savedMagic = ReadLe32(env.Smem, env.In269Offset + 0x00U);

        WriteLe32(env.Smem, env.In269Offset + 0x24U,
                  ReadLe32(env.Smem, env.In269Offset + 0x24U) & ~UKE_SMP2P_IN_BIT_STOP_ACK);
        WriteLe32(env.Smem, env.In269Offset + 0x00U, 0U); /* "not yet created by WPSS" */
        env.SuppressStopAck = 0; /* a later publication would raise the bit */
        env.PasShutdownCount = 0;

        err = UkePilShutdown(&pil);
        CHECK(err == UKE_PIL_ERR_STOP_ACK_UNKNOWN, "invisible 0x269 pre-sample fails as STOP_ACK_UNKNOWN");
        CHECK(pil.Diag.StopAckReceived == 0U && pil.Diag.StopAckStale == 0U,
              "unknown pre-state never sets StopAckReceived or StopAckStale");
        CHECK(pil.Diag.LastStep == 35U && pil.Diag.LastError == UKE_PIL_ERR_STOP_ACK_UNKNOWN,
              "unknown pre-state records LastStep=35 / LastError=STOP_ACK_UNKNOWN");
        CHECK(env.PasShutdownCount == 0, "PAS_SHUTDOWN skipped when 0x269 was never visible");
        CHECK(pil.FirmwareRunning == 1U, "invisible StopAck keeps firmware ownership");
        CHECK(env.TimeUs == beforeUs, "unknown pre-state fails without waiting for an edge");

        WriteLe32(env.Smem, env.In269Offset + 0x00U, savedMagic);
    }

    /* Stale: a visible stop-ack bit that is already 1 BEFORE the stop request
     * cannot acknowledge this request. Only a visible 0 before the request
     * followed by a visible 1 after it is an edge, so this fails immediately
     * (no fall->rise wait) and never reaches PAS_SHUTDOWN. */
    env.SuppressStopAck = 1; /* mock must not manufacture a rising edge */
    WriteLe32(env.Smem, env.In269Offset + 0x24U,
              ReadLe32(env.Smem, env.In269Offset + 0x24U) | UKE_SMP2P_IN_BIT_STOP_ACK);
    env.PasShutdownCount = 0;
    {
        UINT64 beforeUs = env.TimeUs;

        err = UkePilShutdown(&pil);
        CHECK(err == UKE_PIL_ERR_STOP_ACK_STALE, "latched stop-ack is rejected as stale");
        CHECK(pil.Diag.StopAckReceived == 0U && pil.Diag.StopAckStale == 1U,
              "stale stop-ack never sets StopAckReceived");
        CHECK(pil.Diag.LastStep == 34U && pil.Diag.LastError == UKE_PIL_ERR_STOP_ACK_STALE,
              "stale stop-ack records LastStep=34 / LastError=STOP_ACK_STALE");
        CHECK(env.PasShutdownCount == 0, "PAS_SHUTDOWN skipped for stale stop-ack");
        CHECK(pil.FirmwareRunning == 1U, "stale StopAck keeps firmware ownership");
        CHECK(env.TimeUs == beforeUs,
              "stale pre-state fails without a 5 s fall->rise wait");
    }

    WriteLe32(env.Smem, env.In269Offset + 0x24U,
              ReadLe32(env.Smem, env.In269Offset + 0x24U) & ~UKE_SMP2P_IN_BIT_STOP_ACK);
    env.SuppressStopAck = 0;
    env.FailPasShutdown = 1;
    err = UkePilShutdown(&pil);
    CHECK(err == UKE_PIL_ERR_SMC_SHUTDOWN && pil.FirmwareRunning == 1U,
          "PAS failure after a valid StopAck keeps firmware ownership");
    env.FailPasShutdown = 0;

    env.GateBusy = 1U;
    pil.Diag.StopAckReceived = 1U;
    CHECK(UkePilPasShutdown(&pil) == UKE_PIL_ERR_PAS_GATE && pil.FirmwareRunning &&
          !env.GateOwned, "busy gate keeps PAS ownership after stop ack");
    env.GateBusy = 0U;
    env.RejectPasCommand = UKE_SCM_PIL_PAS_SHUTDOWN;
    pil.Diag.StopAckReceived = 1U;
    CHECK(UkePilPasShutdown(&pil) == UKE_PIL_ERR_SMC_SHUTDOWN &&
          pil.Diag.LastSmcResult.R1 == 9U && pil.FirmwareRunning != 0U,
          "successful transport does not release DMA if PAS rejects shutdown");
    env.RejectPasCommand = 0U;
    pil.Diag.StopAckReceived = 0U;

    /* A genuine visible 0 -> visible 1 edge after the request is accepted. */
    WriteLe32(env.Smem, env.In269Offset + 0x24U,
              ReadLe32(env.Smem, env.In269Offset + 0x24U) & ~UKE_SMP2P_IN_BIT_STOP_ACK);
    env.SuppressStopAck = 0;
    env.PasShutdownCount = 0;
    err = UkePilShutdown(&pil);
    CHECK(err == UKE_PIL_OK && pil.Diag.StopAckReceived == 1U && pil.Diag.StopAckStale == 0U,
          "visible 0->1 stop-ack edge accepted after the stale bit cleared");
    CHECK(env.PasShutdownCount == 1, "PAS_SHUTDOWN issued exactly once for a valid edge");
    CHECK(pil.FirmwareRunning == 0U, "a confirmed retry releases firmware ownership");

    CHECK(power->ProxyVotedMask == UKE_PWR_ARC_ALL && power->VrmVotedMask == UKE_PWR_VRM_ALL,
          "watchdog before handover retained all votes through stop retries");
    CHECK(UkePowerWpssOff(power) == UKE_PWR_OK && !UkePowerHasVotes(power),
          "confirmed shutdown can retire watchdog boot votes");

    /* PIL auth/reset failure: NO PAS_SHUTDOWN on the failure path (it would be
     * an SMC issued under the caller's ctx->Lock). The caller marks the PIL
     * state not-booted and uses the QMP/VRM power-off path instead. */
    env.AuthEbusyLeft = 100; /* exhaust all -12 retries -> PAS_AUTH_AND_RESET fails */
    env.PasShutdownCount = 0;
    err = UkePilBoot(&pil, mdt, mdtSz);
    CHECK(err == UKE_PIL_ERR_SMC_AUTH_RESET, "auth/reset EBUSY exhaustion fails the PIL boot");
    CHECK(pil.Diag.LastStep == 18U && pil.Diag.LastError == UKE_PIL_ERR_SMC_AUTH_RESET,
          "auth/reset failure records LastStep=18 / LastError=SMC_AUTH_RESET");
    CHECK(env.PasShutdownCount == 0, "auth/reset failure issues NO PAS_SHUTDOWN cleanup SMC");
    env.AuthEbusyLeft = 0;

    env.RejectPasCommand = UKE_SCM_PIL_PAS_AUTH_AND_RESET;
    CHECK(UkePilBoot(&pil, mdt, mdtSz) == UKE_PIL_ERR_SMC_AUTH_RESET &&
          pil.Diag.LastSmcResult.R0 == 0U && pil.Diag.LastSmcResult.R1 == 9U &&
          !pil.FirmwareRunning && !env.MetaPinned && !env.PilRamMapped &&
          env.PasShutdownCount == 0, "PAS service rejection cannot publish a running target");
    env.RejectPasCommand = 0U;

    {
        UKE_SMC_RESULT result;
        env.WakeCommand = UKE_SCM_PIL_PAS_AUTH_AND_RESET;
        env.WakeCount = 2U;
        env.AckBusy = 1U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(err == UKE_PIL_OK && !result.R0 && !result.R1 &&
              env.WakeRequests == 1U && env.WakeAcks == 2U && !env.AckBusy && !pil.Diag.SmcPending,
              "WAITQ_WAKE chain with busy ACK does not replay PAS");
        env.WakeCount = 1U;
        env.AckRejected = 1U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(err != UKE_PIL_OK && result.R1 == 7U && env.WakeRequests == 2U &&
              env.WakeAcks == 3U, "ACK carries final PAS result");
        env.AckRejected = 0U;
        env.WaitSleep = 1U;
        env.WakeCount = 1U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(err != UKE_PIL_OK && result.R0 == 2U && pil.Diag.SmcPending && env.WakeAcks == 3U,
              "unsignalled WAITQ_SLEEP never acknowledged as a wake");
        env.SignalQueue = 2U;
        env.SignalFlags = 1U;
        env.WakeCount = 1U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(err != UKE_PIL_OK && pil.Diag.SmcPending && !env.Resumed, "foreign wake ignored");
        env.SignalQueue = 1U;
        env.WakeCount = 1U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(!err && !pil.Diag.SmcPending && env.Resumed == 1U && env.WakeAcks == 3U &&
              env.WakeRequests == 5U, "matching wake resumes exactly once without new PAS");
        env.WaitSleep = 0U;
        env.WakeCount = 100U;
        err = UkePilSmcCall(&pil, env.WakeCommand, 1U, UKE_PAS_ID_WPSS, 0U, 0U, &result);
        CHECK(err != UKE_PIL_OK && result.R0 == 3U && env.WakeCount > 0U &&
              env.WakeRequests == 6U && env.WakeAcks > 3U, "bounded wake continuation chain");
        env.WakeCommand = 0U;
    }

    /* A peer that never clears STOP_ACK cannot release boot votes, even
     * when its GLINK cursors are already at zero. */
    env.RestartDelayUs = 10U * UKE_PIL_POLL_STEP_US;
    env.HandoverCallbackRan = 0;
    pil.BootTimeoutMs = 3U;
    err = UkePilBoot(&pil, mdt, mdtSz);
    CHECK(err == UKE_PIL_ERR_BOOT_TIMEOUT && pil.Diag.RestartWaitPolls == 4U,
          "retained stop acknowledgement cannot satisfy the boot deadline");
    CHECK(pil.FirmwareRunning == 1U && env.HandoverCallbackRan == 0 &&
          pil.Diag.ReadyReceived == 0U && pil.Diag.HandoverReceived == 0U,
          "timeout retains ownership without accepting stale readiness");
    WriteLe32(smem, env.DescOffset + 0x04U, 8U);
    CHECK(UkePilBoot(&pil, mdt, mdtSz) == UKE_PIL_ERR_INVALID_PARAM &&
          ReadLe32(smem, env.DescOffset + 0x04U) == 8U,
          "a live firmware owner prevents resetting the host cursor");

    g_MockPilEnv = NULL;
    free(smem); free(tcsr); free(ipcc); free(pilRam); free(meta);
}

static void TestF2bQmiAndQrtr(void)
{
    UINT8 wire[128];
    UINT32 wireLen = 0U;
    UKE_QRTR_HDR hdr, decHdr;
    const UINT8 *decPay = NULL;
    UINT32 decLen = 0U;
    UINT8 payload[7] = { 0x00U, 0x01U, 0x00U, 0x24U, 0x00U, 0x00U, 0x00U };
    UINT8 tlvBuf[1200];
    UINT32 tlvLen = 0U;
    UKE_QMI_WLAN_CFG_PARAMS wlanCfg;
    UKE_QMI_CAP_INFO cap;
    UKE_QMI_DEVICE_INFO dev;
    UINT32 err;

    /* 1. QRTR v1 encode/decode with 4-byte wire padding */
    memset(&hdr, 0, sizeof(hdr));
    hdr.Version   = UKE_QRTR_PROTO_VER_1;
    hdr.Type      = UKE_QRTR_TYPE_DATA;
    hdr.SrcNodeId = UKE_QRTR_LOCAL_NODE_ID;
    hdr.SrcPortId = UKE_QRTR_LOCAL_PORT_WLFW;
    hdr.DstNodeId = 13U;
    hdr.DstPortId = 0x100U;
    err = UkeQrtrEncodeV1(&hdr, payload, sizeof(payload), wire, sizeof(wire), &wireLen);
    CHECK(err == UKE_QMI_OK && wireLen == 40U, "QRTR v1 pads 7B QMI payload to 32+8=40 B");
    err = UkeQrtrDecode(wire, wireLen, &decHdr, &decPay, &decLen);
    CHECK(err == UKE_QMI_OK && decLen == 7U && decHdr.SrcPortId == UKE_QRTR_LOCAL_PORT_WLFW &&
          decPay[3] == 0x24U, "QRTR v1 decode exact");

    /* 2. QMI WLFW TLV encoders: IND_REGISTER, HOST_CAP (TLV 0x1F), BDF_DOWNLOAD, WLAN_CFG, WLAN_MODE */
    err = UkeQmiEncodeIndRegisterReq(tlvBuf, sizeof(tlvBuf), &tlvLen);
    CHECK(err == UKE_QMI_OK && tlvLen > 20U, "WLFW_IND_REGISTER TLV encode ok");

    err = UkeQmiEncodeHostCapReq(
        UKE_QMI_DEFAULT_IOVA_START, UKE_QMI_DEFAULT_IOVA_SIZE,
        UKE_QMI_DEFAULT_MSA_START, UKE_QMI_DEFAULT_MSA_SIZE,
        tlvBuf, sizeof(tlvBuf), &tlvLen
    );
    CHECK(err == UKE_QMI_OK && tlvLen >= 67U &&
          tlvBuf[tlvLen - 7U] == 0x2CU && tlvBuf[tlvLen - 6U] == 0x04U && tlvBuf[tlvLen - 5U] == 0x00U &&
          ReadLe32(tlvBuf, tlvLen - 4U) == 8U,
          "WLFW_HOST_CAP TLV encode with 0x1F host_ddr_range and 0x2C ddr_type=8 ok");

    {
        UKE_QMI_TLV_ITER capIt;
        UKE_QMI_TLV_VIEW capV;
        UINT32 found0 = 0U, found1 = 0U;
        UINT8 cal0 = 0xFFU, cal1 = 0xFFU;
        UkeQmiTlvIterInit(&capIt, tlvBuf, tlvLen);
        while (UkeQmiTlvIterNext(&capIt, &capV) != 0) {
            if (capV.Tag == 0x1AU && capV.Len == 1U) {
                found0 = 1U;
                cal0 = capV.Value[0];
            }
        }
        err = UkeQmiEncodeHostCapReqEx(
            UKE_QMI_DEFAULT_IOVA_START, UKE_QMI_DEFAULT_IOVA_SIZE,
            UKE_QMI_DEFAULT_MSA_START, UKE_QMI_DEFAULT_MSA_SIZE,
            1U, tlvBuf, sizeof(tlvBuf), &tlvLen
        );
        CHECK(err == UKE_QMI_OK, "UkeQmiEncodeHostCapReqEx(calDone=1) ok");
        UkeQmiTlvIterInit(&capIt, tlvBuf, tlvLen);
        while (UkeQmiTlvIterNext(&capIt, &capV) != 0) {
            if (capV.Tag == 0x1AU && capV.Len == 1U) {
                found1 = 1U;
                cal1 = capV.Value[0];
            }
        }
        CHECK(found0 == 1U && cal0 == 0U && found1 == 1U && cal1 == 1U,
              "HOST_CAP TLV 0x1A encodes cal_done=0 and cal_done=1 accurately");
    }

    UkeQmiGetDefaultWlanCfgQca6750(&wlanCfg);
    CHECK(wlanCfg.TgtCfgCount == 9U && wlanCfg.SvcCfgCount == 17U && wlanCfg.ShadowRegV2Count == 29U,
          "QCA6750 default WLAN_CFG has 9 CE, 17 SVC, 29 shadow_v2");
    err = UkeQmiEncodeWlanCfgReq(&wlanCfg, tlvBuf, sizeof(tlvBuf), &tlvLen);
    CHECK(err == UKE_QMI_OK && tlvLen <= 0x456U && tlvLen > 400U, "WLFW_WLAN_CFG wire len within 0x456 max");

    err = UkeQmiEncodeWlanModeReq(UKE_QMI_WLAN_MODE_MISSION, 0U, tlvBuf, sizeof(tlvBuf), &tlvLen);
    CHECK(err == UKE_QMI_OK && tlvLen == 11U, "WLFW_WLAN_MODE MISSION TLV encode == 11 B");
    err = UkeQmiEncodeWlanModeReq(UKE_QMI_WLAN_MODE_CALIBRATION, 0U, tlvBuf, sizeof(tlvBuf), &tlvLen);
    CHECK(err == UKE_QMI_OK && tlvLen == 11U &&
          tlvBuf[0] == 0x01U && tlvBuf[1] == 0x04U && tlvBuf[2] == 0x00U &&
          ReadLe32(tlvBuf, 3U) == UKE_QMI_WLAN_MODE_CALIBRATION,
          "WLFW_WLAN_MODE CALIBRATION(7) TLV encode == 11 B");

    /* 3. Decode CAP (TLV 0x16 CPR voltage) & DEVICE_INFO (bar_addr / bar_size) */
    {
        UKE_QMI_TLV_WRITER w;
        UkeQmiTlvWriterInit(&w, tlvBuf, sizeof(tlvBuf));
        UkeQmiTlvPutU32(&w, 0x11U, 0x000000FFU); /* board_id = 0xFF */
        UkeQmiTlvPutU32(&w, 0x16U, 984U);        /* cpr_info.voltage = 984 mV */
        UkeQmiDecodeCapResp(tlvBuf, w.Pos, &cap);
        CHECK(cap.BoardId == 0xFFU && cap.CprVoltageMv == 984U, "WLFW_CAP decode board_id & CPR mV");

        UkeQmiTlvWriterInit(&w, tlvBuf, sizeof(tlvBuf));
        UkeQmiTlvPutU64(&w, 0x10U, 0x0C000000ULL);
        UkeQmiTlvPutU32(&w, 0x11U, 0x00200000U);
        UkeQmiDecodeDeviceInfoResp(tlvBuf, w.Pos, &dev);
        CHECK(dev.BarAddr == 0x0C000000ULL && dev.BarSize == 0x00200000U, "WLFW_DEVICE_INFO decode bar_addr & bar_size");
    }

    /* 4. Live GLINK SMEM FIFO (0x1DE/0x1DF/0x1E0) loopback: TX write + wrap + RX avail/poll */
    {
        UINT8 *smem = (UINT8 *)malloc(UKE_WPSS_SMEM_SPAN);
        UINT8 *tcsr = (UINT8 *)calloc(1, 0x1000U);
        UINT8 *ipcc = (UINT8 *)calloc(1, 0x1000U);
        UKE_QMI_CTX *qmi = (UKE_QMI_CTX *)calloc(1, sizeof(UKE_QMI_CTX));
        UKE_PIL_OPS pilOps;
        UKE_GLINK_OPS gOps;
        UINT32 rxFifoOff = 0U, rxFifoSz = 0U, existed = 0U;
        UINT32 descOff = 0U, txOff = 0U;

        CHECK(smem && tcsr && ipcc && qmi, "alloc GLINK/QMI loopback buffers");
        BuildSyntheticSmemImage(smem, 1, 32U);
        /* Reset WPSS partition uncached heap to hold 0x1DE (32B) + 0x1DF (16384B) + 0x1E0 (16384B) */
        WriteLe32(smem, 0x00100000U + 0x0CU, 0x20U);
        WriteLe32(smem, 0x00100000U + 0x10U, 0x00010000U);

        memset(&pilOps, 0, sizeof(pilOps));
        CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_DESC, 32U, &pilOps, &descOff, &rxFifoSz, &existed) == UKE_PIL_OK, "alloc 0x1DE");
        CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_FIFO, 0x4000U, &pilOps, &txOff, &rxFifoSz, &existed) == UKE_PIL_OK, "alloc 0x1DF");
        CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_RX_FIFO, 0x4000U, &pilOps, &rxFifoOff, &rxFifoSz, &existed) == UKE_PIL_OK, "alloc 0x1E0");

        /* Dirty tx_head/rx_tail before UkeQmiInit to verify reset to 0 */
        WriteLe32(smem, descOff + 0x04U, 0x1234U);
        WriteLe32(smem, descOff + 0x08U, 0x5678U);

        memset(&gOps, 0, sizeof(gOps));
        CHECK(UkeQmiInit(qmi, smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, ipcc, 0x1000U, &gOps) == UKE_QMI_OK, "UkeQmiInit ok");
        CHECK(ReadLe32(smem, descOff + 0x04U) == 8U && ReadLe32(smem, descOff + 0x08U) == 0U,
              "UkeGlinkInit resets tx_head/rx_tail=0 then sends 8B CMD_VERSION");
        CHECK(UkeGlinkTxAvail(&qmi->Glink) == (0x4000U - 8U - UKE_GLINK_FIFO_FULL_RESERVE),
              "GLINK TX avail accounts for 8B CMD_VERSION and 16B full guard");

        /* Inject WPSS CMD_VERSION(1, 0x9) + CMD_VERSION_ACK(1, 0x9) + CMD_OPEN(rcid=2, "IPCRTR") + CMD_OPEN_ACK(1) + CMD_RX_INTENT into 0x1E0 */
        {
            UINT32 pos = 0U;
            /* CMD_VERSION (0) */
            WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_VERSION);
            WriteLe16(smem, rxFifoOff + pos + 2U, UKE_GLINK_VERSION_1);
            WriteLe32(smem, rxFifoOff + pos + 4U, UKE_GLINK_LOCAL_FEATURES);
            pos += 8U;
            /* CMD_VERSION_ACK (1) */
            WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_VERSION_ACK);
            WriteLe16(smem, rxFifoOff + pos + 2U, UKE_GLINK_VERSION_1);
            WriteLe32(smem, rxFifoOff + pos + 4U, UKE_GLINK_LOCAL_FEATURES);
            pos += 8U;
            /* CMD_OPEN (2) rcid=2, "IPCRTR\0" (name_len=7, wire=16B) */
            WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_OPEN);
            WriteLe16(smem, rxFifoOff + pos + 2U, 2U);
            WriteLe32(smem, rxFifoOff + pos + 4U, 7U);
            memcpy(smem + rxFifoOff + pos + 8U, "IPCRTR\0", 7U);
            pos += 16U;
            /* CMD_OPEN_ACK (4) lcid=1 */
            WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_OPEN_ACK);
            WriteLe16(smem, rxFifoOff + pos + 2U, UKE_GLINK_LOCAL_IPCRTR_CID);
            WriteLe32(smem, rxFifoOff + pos + 4U, 0U);
            pos += 8U;
            /* CMD_RX_INTENT (5) rcid=2, count=1, {size=0x2000, riid=7} */
            WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_RX_INTENT);
            WriteLe16(smem, rxFifoOff + pos + 2U, 2U);
            WriteLe32(smem, rxFifoOff + pos + 4U, 1U);
            WriteLe32(smem, rxFifoOff + pos + 8U, 0x2000U);
            WriteLe32(smem, rxFifoOff + pos + 12U, 7U);
            pos += 16U;
            WriteLe32(smem, descOff + 0x0CU, pos); /* rx_head */

            WriteLe32(smem, descOff + 0x0CU, 24U);
            CHECK(UkeGlinkPollRx(&qmi->Glink) == UKE_QMI_OK &&
                  ReadLe32(smem, descOff + 0x08U) == 16U, "partial OPEN remains at RX tail");
            WriteLe32(smem, descOff + 0x0CU, pos);
            CHECK(UkeGlinkOpenIpcrtr(&qmi->Glink, 500U) == UKE_QMI_OK, "GLINK IPCRTR open + 10 reusable intents posted");
            CHECK(qmi->Glink.RemoteIpcrtrOpen == 1U && qmi->Glink.LocalIpcrtrAcked == 1U &&
                  qmi->Glink.IntentsPosted == 1U && qmi->Glink.RemoteIntents[0].Riid == 7U,
                  "GLINK bidirectional IPCRTR open + remote intent captured");

            /* Inject QRTR HELLO + NEW_SERVER(svc=0x45, inst=0x0301, node=13, port=0x123) via GLINK CMD_TX_DATA */
            {
                UINT8 ctrl[UKE_QRTR_CTRL_PKT_SIZE];
                UINT8 qWire[UKE_QRTR_CTRL_WIRE_SIZE];
                UINT32 qWireLen = 0U;
                UKE_QRTR_HDR qh;

                memset(ctrl, 0, sizeof(ctrl));
                WriteLe32(ctrl, 0U, UKE_QRTR_TYPE_NEW_SERVER);
                WriteLe32(ctrl, 4U, UKE_QMI_SVC_WLFW);
                WriteLe32(ctrl, 8U, UKE_QMI_WLFW_QRTR_INSTANCE); /* 0x0301! */
                WriteLe32(ctrl, 12U, 13U);
                WriteLe32(ctrl, 16U, 0x0123U);

                memset(&qh, 0, sizeof(qh));
                qh.Version   = UKE_QRTR_PROTO_VER_1;
                qh.Type      = UKE_QRTR_TYPE_NEW_SERVER;
                qh.SrcNodeId = 13U;
                qh.SrcPortId = UKE_QRTR_PORT_CTRL;
                qh.DstNodeId = UKE_QRTR_LOCAL_NODE_ID;
                qh.DstPortId = UKE_QRTR_PORT_CTRL;
                CHECK(UkeQrtrEncodeV1(&qh, ctrl, sizeof(ctrl), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK, "encode NEW_SERVER");

                /* Wrap in GLINK CMD_TX_DATA (16B hdr + 52B payload = 68B -> aligned 72B) */
                WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_TX_DATA);
                WriteLe16(smem, rxFifoOff + pos + 2U, 2U);
                WriteLe32(smem, rxFifoOff + pos + 4U, 1U); /* liid = 1 */
                WriteLe32(smem, rxFifoOff + pos + 8U, qWireLen);
                WriteLe32(smem, rxFifoOff + pos + 12U, 0U);
                memcpy(smem + rxFifoOff + pos + 16U, qWire, qWireLen);
                pos += (16U + qWireLen + 7U) & ~7U;
                WriteLe32(smem, descOff + 0x0CU, pos);

                CHECK(UkeQrtrWaitForWlfw(&qmi->Qrtr, 500U) == UKE_QMI_OK, "QRTR discovers WLFW(0x45, 0x0301)");
                CHECK(qmi->Qrtr.WlfwFound == 1U && qmi->Qrtr.WlfwNode == 13U && qmi->Qrtr.WlfwPort == 0x0123U,
                      "QRTR captured WLFW node=13 port=0x123");

                {
                    UINT8 ready[] = { UKE_QMI_TYPE_INDICATION, 0, 0, UKE_QMI_WLFW_FW_READY_IND, 0, 0, 0 };
                    qh.Type = UKE_QRTR_TYPE_DATA;
                    qh.SrcPortId = 0x122U;
                    qh.DstPortId = UKE_QRTR_LOCAL_PORT_WLFW;
                    CHECK(UkeQrtrEncodeV1(&qh, ready, sizeof(ready), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK,
                          "encode retired WLFW endpoint");
                    qmi->Glink.OnRxPacket(qmi->Glink.OnRxCtx, qWire, qWireLen);
                    CHECK(qmi->Diag.FwReadyReceived == 0U, "retired endpoint cannot publish FW_READY");
                    qh.SrcPortId = 0x123U;
                    qh.DstPortId++;
                    qmi->Qrtr.OnData(qmi->Qrtr.OnDataCtx, &qh, ready, sizeof(ready));
                    CHECK(qmi->Diag.FwReadyReceived == 0U, "wrong local port cannot publish FW_READY");
                    CHECK(qmi->RejectedEndpoints == 2U, "record rejected endpoints");
                    qh.DstPortId = UKE_QRTR_LOCAL_PORT_WLFW;
                    ready[0] = UKE_QMI_TYPE_RESPONSE;
                    ready[1] = 1U;
                    ready[3] = 0x20U;
                    qmi->PendingTxnId = 1U;
                    qmi->PendingMsgId = 0x20U;
                    qh.SrcPortId = 0x122U;
                    qmi->Qrtr.OnData(qmi->Qrtr.OnDataCtx, &qh, ready, sizeof(ready));
                    CHECK(!qmi->RespReceived, "same transaction from stale port is rejected");
                    qh.SrcPortId = 0x123U;
                    qmi->Qrtr.OnData(qmi->Qrtr.OnDataCtx, &qh, ready, sizeof(ready));
                    CHECK(qmi->RespReceived, "live endpoint completes pending transaction");
                    qmi->PendingTxnId = 0U;
                    qmi->RespReceived = 0U;
                    qmi->Qrtr.OnData(qmi->Qrtr.OnDataCtx, &qh, ready, sizeof(ready));
                    CHECK(!qmi->RespReceived, "late reply cannot finish a retired transaction");
                    qh.Type = UKE_QRTR_TYPE_DEL_SERVER;
                    qh.SrcPortId = UKE_QRTR_PORT_CTRL;
                    qh.DstPortId = UKE_QRTR_PORT_CTRL;
                    WriteLe32(ctrl, 0U, qh.Type);
                    WriteLe32(ctrl, 16U, 0x122U);
                    CHECK(UkeQrtrEncodeV1(&qh, ctrl, sizeof(ctrl), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK,
                          "encode stale DEL_SERVER");
                    qmi->Glink.OnRxPacket(qmi->Glink.OnRxCtx, qWire, qWireLen);
                    CHECK(qmi->Qrtr.WlfwFound == 1U, "stale DEL_SERVER cannot invalidate live WLFW");
                }

                /* Verify QRTR RESUME_TX addresses remote=hdr.SrcNodeId(13) with client.node=hdr.DstNodeId(1) & client.port=hdr.DstPortId(0x4001) */
                {
                    static const UINT8 kDummyQmi[4] = { 0x02U, 0x01U, 0x00U, 0x20U };
                    UINT8 dataWire[UKE_QRTR_HDR_V1_SIZE + 4U];
                    UINT32 dataWireLen = 0U;
                    UINT32 txHeadBefore = ReadLe32(smem, descOff + 0x04U);
                    UINT32 txHeadAfter;
                    UINT32 scanPos;
                    UINT32 resumeFound = 0U;

                    memset(&qh, 0, sizeof(qh));
                    qh.Version   = UKE_QRTR_PROTO_VER_1;
                    qh.Type      = UKE_QRTR_TYPE_DATA;
                    qh.SrcNodeId = 13U;
                    qh.SrcPortId = 8U;
                    qh.ConfirmRx = 1U;
                    qh.DstNodeId = 1U;
                    qh.DstPortId = 0x4001U;
                    CHECK(UkeQrtrEncodeV1(&qh, kDummyQmi, sizeof(kDummyQmi), dataWire, sizeof(dataWire), &dataWireLen) == UKE_QMI_OK,
                          "encode DATA with confirm_rx=1");

                    WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_TX_DATA);
                    WriteLe16(smem, rxFifoOff + pos + 2U, 2U);
                    WriteLe32(smem, rxFifoOff + pos + 4U, 2U); /* liid = 2 */
                    WriteLe32(smem, rxFifoOff + pos + 8U, dataWireLen);
                    WriteLe32(smem, rxFifoOff + pos + 12U, 0U);
                    memcpy(smem + rxFifoOff + pos + 16U, dataWire, dataWireLen);
                    pos += (16U + dataWireLen + 7U) & ~7U;
                    WriteLe32(smem, descOff + 0x0CU, pos);

                    CHECK(UkeQrtrPoll(&qmi->Qrtr) == UKE_QMI_OK, "UkeQrtrPoll handles confirm_rx DATA");
                    CHECK(qmi->Qrtr.ResumeTxSentCount == 1U && qmi->Qrtr.PendingResumeCount == 0U,
                          "QRTR sent exactly 1 RESUME_TX immediately");

                    txHeadAfter = ReadLe32(smem, descOff + 0x04U);
                    scanPos = txHeadBefore;
                    while (scanPos < txHeadAfter) {
                        UINT32 glCmd = ReadLe32(smem, txOff + scanPos + 0U) & 0xFFFFU;
                        if (glCmd == UKE_GLINK_CMD_TX_DATA || glCmd == UKE_GLINK_CMD_TX_DATA_CONT) {
                            UINT32 chunkLen = ReadLe32(smem, txOff + scanPos + 8U);
                            UKE_QRTR_HDR resHdr;
                            const UINT8 *resBody = 0;
                            UINT32 resBodyLen = 0U;
                            if (UkeQrtrDecode(smem + txOff + scanPos + 16U, chunkLen, &resHdr, &resBody, &resBodyLen) == UKE_QMI_OK &&
                                resHdr.Type == UKE_QRTR_TYPE_RESUME_TX &&
                                resBodyLen >= UKE_QRTR_CTRL_PKT_SIZE &&
                                ReadLe32(resBody, 0U) == UKE_QRTR_TYPE_RESUME_TX) {
                                CHECK(resHdr.SrcNodeId == 1U &&
                                      resHdr.DstNodeId == 13U &&
                                      resHdr.DstPortId == UKE_QRTR_PORT_CTRL &&
                                      ReadLe32(resBody, 4U) == 1U &&
                                      ReadLe32(resBody, 8U) == 0x4001U,
                                      "RESUME_TX targets remote=13 with client.node=1 & client.port=0x4001");
                                resumeFound = 1U;
                            }
                            scanPos += (16U + chunkLen + 7U) & ~7U;
                        } else if (glCmd == UKE_GLINK_CMD_RX_INTENT) {
                            UINT32 cnt = ReadLe32(smem, txOff + scanPos + 4U);
                            scanPos += 8U + (cnt * 8U);
                        } else {
                            scanPos += 8U;
                        }
                    }
                    CHECK(resumeFound == 1U, "decoded RESUME_TX control packet in GLINK TX FIFO");
                }

                /* Verify WLFW_CAL_DONE_IND (0x003E) and WLFW_FW_READY_IND (0x0021) indication dispatch */
                {
                    UINT16 indIds[2] = { UKE_QMI_WLFW_CAL_DONE_IND, UKE_QMI_WLFW_FW_READY_IND };
                    UINT32 k;
                    for (k = 0U; k < 2U; ++k) {
                        UINT8 qmiInd[UKE_QMI_HDR_SIZE];
                        UINT8 dataWire[UKE_QRTR_HDR_V1_SIZE + UKE_QMI_HDR_SIZE + 4U];
                        UINT32 dataWireLen = 0U;

                        memset(qmiInd, 0, sizeof(qmiInd));
                        qmiInd[0] = UKE_QMI_TYPE_INDICATION;
                        WriteLe16(qmiInd, 3U, indIds[k]);

                        memset(&qh, 0, sizeof(qh));
                        qh.Version   = UKE_QRTR_PROTO_VER_1;
                        qh.Type      = UKE_QRTR_TYPE_DATA;
                        qh.SrcNodeId = 13U;
                        qh.SrcPortId = 0x123U;
                        qh.DstNodeId = 1U;
                        qh.DstPortId = 0x4001U;
                        CHECK(UkeQrtrEncodeV1(&qh, qmiInd, sizeof(qmiInd), dataWire, sizeof(dataWire), &dataWireLen) == UKE_QMI_OK,
                              "encode QMI indication");

                        WriteLe16(smem, rxFifoOff + pos + 0U, UKE_GLINK_CMD_TX_DATA);
                        WriteLe16(smem, rxFifoOff + pos + 2U, 2U);
                        WriteLe32(smem, rxFifoOff + pos + 4U, (k == 0U) ? 3U : 4U);
                        WriteLe32(smem, rxFifoOff + pos + 8U, dataWireLen);
                        WriteLe32(smem, rxFifoOff + pos + 12U, 0U);
                        memcpy(smem + rxFifoOff + pos + 16U, dataWire, dataWireLen);
                        pos += (16U + dataWireLen + 7U) & ~7U;
                        WriteLe32(smem, descOff + 0x0CU, pos);
                    }
                    CHECK(UkeQrtrPoll(&qmi->Qrtr) == UKE_QMI_OK, "UkeQrtrPoll processes CAL_DONE + FW_READY inds");
                    CHECK(qmi->Diag.CalDoneReceived == 1U && qmi->Diag.FwReadyReceived == 1U,
                          "QMI Diag records CalDoneReceived=1 & FwReadyReceived=1");
                    CHECK(sizeof(UKE_WPSS_F2B_MISSION_REPORT) == 328U,
                          "UKE_WPSS_F2B_MISSION_REPORT ABI size unchanged (328 B)");
                    qmi->Glink.VersionAcked = 0U;
                    CHECK(UkeGlinkOpenIpcrtr(&qmi->Glink, 1U) == UKE_QMI_ERR_GLINK_TIMEOUT,
                          "old channel without current version acknowledgement cannot open");
                    qmi->Glink.VersionAcked = 1U;
                    qh.Type = UKE_QRTR_TYPE_BYE;
                    qh.SrcPortId = UKE_QRTR_PORT_CTRL;
                    qh.DstPortId = UKE_QRTR_PORT_CTRL;
                    WriteLe32(ctrl, 0U, qh.Type);
                    CHECK(UkeQrtrEncodeV1(&qh, ctrl, sizeof(ctrl), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK,
                          "encode remote BYE");
                    qmi->Glink.OnRxPacket(qmi->Glink.OnRxCtx, qWire, qWireLen);
                    CHECK(!qmi->Qrtr.WlfwFound && UkeQmiShutdownMission(qmi) == UKE_QMI_OK, "no OFF required before mission");
                    qmi->Diag.MissionModeActive = 1U;
                    CHECK(UkeQmiShutdownMission(qmi) == UKE_QMI_ERR_REMOTE_BYE && qmi->Diag.MissionModeActive,
                          "missing WLFW cannot acknowledge OFF");
                }
            }
        }

        free(smem); free(tcsr); free(ipcc); free(qmi);
    }
}

typedef struct _MOCK_QMI_BRINGUP {
    UINT8  *Smem;
    UINT32  DescOff;
    UINT32  TxOff;
    UINT32  RxOff;
    UINT32  TxScan;
    UINT32  RxHead;
    UINT32  Liid;
    UINT64  NowUs;
    UINT32  FirstStepUs;
    UINT32  MaxStepUs;
    UINT32  HostCapCalDone;
    UINT32  SawCalMode;
    UINT32  SawMissionMode;
    UINT32  EmitWarmReady;
    UINT32  RejectMissionOnce;
    UINT32  EmitReadyOnCalMode;
    UINT32  PhaseCount;
    UINT32  Phases[8];
} MOCK_QMI_BRINGUP;

static void MockQmiOnBootPhase(void *ctx, UINT32 phase)
{
    MOCK_QMI_BRINGUP *m = (MOCK_QMI_BRINGUP *)ctx;
    if (m->PhaseCount < 8U) {
        m->Phases[m->PhaseCount] = phase;
    }
    m->PhaseCount++;
}

static UINT64 MockQmiNowUs(void *ctx)
{
    return ((MOCK_QMI_BRINGUP *)ctx)->NowUs;
}

static void MockQmiDelayUs(void *ctx, UINT32 us)
{
    MOCK_QMI_BRINGUP *m = (MOCK_QMI_BRINGUP *)ctx;
    if (m->FirstStepUs == 0U) {
        m->FirstStepUs = us;
    }
    if (us > m->MaxStepUs) {
        m->MaxStepUs = us;
    }
    m->NowUs += (UINT64)us;
}

static void MockQmiPushRx(MOCK_QMI_BRINGUP *m, const UINT8 *qWire, UINT32 qWireLen)
{
    UINT32 liid = (m->Liid % 10U) + 1U;
    m->Liid++;
    WriteLe16(m->Smem, m->RxOff + m->RxHead + 0U, UKE_GLINK_CMD_TX_DATA);
    WriteLe16(m->Smem, m->RxOff + m->RxHead + 2U, 2U);
    WriteLe32(m->Smem, m->RxOff + m->RxHead + 4U, liid);
    WriteLe32(m->Smem, m->RxOff + m->RxHead + 8U, qWireLen);
    WriteLe32(m->Smem, m->RxOff + m->RxHead + 12U, 0U);
    memcpy(m->Smem + m->RxOff + m->RxHead + 16U, qWire, qWireLen);
    m->RxHead += (16U + qWireLen + 7U) & ~7U;
    WriteLe32(m->Smem, m->DescOff + 0x0CU, m->RxHead);
}

static void MockQmiRespond(MOCK_QMI_BRINGUP *m, UINT16 msgId, UINT16 txnId, const UINT8 *extraTlv, UINT32 extraLen)
{
    UINT8 qmiMsg[256];
    UINT8 qWire[320];
    UINT32 qWireLen = 0U;
    UINT32 tlvLen = 0U;
    UKE_QRTR_HDR qh;

    memset(qmiMsg, 0, sizeof(qmiMsg));
    qmiMsg[0] = UKE_QMI_TYPE_RESPONSE;
    WriteLe16(qmiMsg, 1U, txnId);
    WriteLe16(qmiMsg, 3U, msgId);
    /* Mandatory result TLV 0x02: len=4, result=0, error=0 */
    qmiMsg[UKE_QMI_HDR_SIZE + 0U] = 0x02U;
    WriteLe16(qmiMsg, UKE_QMI_HDR_SIZE + 1U, 4U);
    tlvLen = 7U;
    if (extraTlv != NULL && extraLen > 0U) {
        memcpy(qmiMsg + UKE_QMI_HDR_SIZE + tlvLen, extraTlv, extraLen);
        tlvLen += extraLen;
    }
    WriteLe16(qmiMsg, 5U, (UINT16)tlvLen);

    memset(&qh, 0, sizeof(qh));
    qh.Version   = UKE_QRTR_PROTO_VER_1;
    qh.Type      = UKE_QRTR_TYPE_DATA;
    qh.SrcNodeId = 13U;
    qh.SrcPortId = 0x123U;
    qh.DstNodeId = UKE_QRTR_LOCAL_NODE_ID;
    qh.DstPortId = UKE_QRTR_LOCAL_PORT_WLFW;
    if (UkeQrtrEncodeV1(&qh, qmiMsg, UKE_QMI_HDR_SIZE + tlvLen, qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK) {
        MockQmiPushRx(m, qWire, qWireLen);
    }
}

static void MockQmiPushInd(MOCK_QMI_BRINGUP *m, UINT16 msgId)
{
    UINT8 qmiInd[UKE_QMI_HDR_SIZE];
    UINT8 qWire[UKE_QRTR_HDR_V1_SIZE + UKE_QMI_HDR_SIZE + 4U];
    UINT32 qWireLen = 0U;
    UKE_QRTR_HDR qh;

    memset(qmiInd, 0, sizeof(qmiInd));
    qmiInd[0] = UKE_QMI_TYPE_INDICATION;
    WriteLe16(qmiInd, 3U, msgId);

    memset(&qh, 0, sizeof(qh));
    qh.Version   = UKE_QRTR_PROTO_VER_1;
    qh.Type      = UKE_QRTR_TYPE_DATA;
    qh.SrcNodeId = 13U;
    qh.SrcPortId = 0x123U;
    qh.DstNodeId = UKE_QRTR_LOCAL_NODE_ID;
    qh.DstPortId = UKE_QRTR_LOCAL_PORT_WLFW;
    if (UkeQrtrEncodeV1(&qh, qmiInd, sizeof(qmiInd), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK) {
        MockQmiPushRx(m, qWire, qWireLen);
    }
}

static void MockQmiPushRxDoneReuse(MOCK_QMI_BRINGUP *m, UINT32 riid)
{
    WriteLe16(m->Smem, m->RxOff + m->RxHead + 0U, UKE_GLINK_CMD_RX_DONE_W_REUSE);
    WriteLe16(m->Smem, m->RxOff + m->RxHead + 2U, 2U);
    WriteLe32(m->Smem, m->RxOff + m->RxHead + 4U, riid);
    m->RxHead += 8U;
    WriteLe32(m->Smem, m->DescOff + 0x0CU, m->RxHead);
}

static void MockQmiPumpTx(void *ctx, UINT16 clientId, UINT16 signalId)
{
    MOCK_QMI_BRINGUP *m = (MOCK_QMI_BRINGUP *)ctx;
    UINT32 txHead = ReadLe32(m->Smem, m->DescOff + 0x04U);
    (void)clientId;
    (void)signalId;

    while (m->TxScan < txHead) {
        UINT16 cmd = (UINT16)(ReadLe32(m->Smem, m->TxOff + m->TxScan + 0U) & 0xFFFFU);
        if (cmd == UKE_GLINK_CMD_TX_DATA || cmd == UKE_GLINK_CMD_TX_DATA_CONT) {
            UINT32 riid = ReadLe32(m->Smem, m->TxOff + m->TxScan + 4U);
            UINT32 len = ReadLe32(m->Smem, m->TxOff + m->TxScan + 8U);
            UKE_QRTR_HDR hdr;
            const UINT8 *body = NULL;
            UINT32 bodyLen = 0U;
            MockQmiPushRxDoneReuse(m, riid);
            if (UkeQrtrDecode(m->Smem + m->TxOff + m->TxScan + 16U, len, &hdr, &body, &bodyLen) == UKE_QMI_OK &&
                hdr.Type == UKE_QRTR_TYPE_DATA && bodyLen >= UKE_QMI_HDR_SIZE && body[0] == UKE_QMI_TYPE_REQUEST) {
                UINT16 txnId = (UINT16)((UINT16)body[1] | ((UINT16)body[2] << 8U));
                UINT16 msgId = (UINT16)((UINT16)body[3] | ((UINT16)body[4] << 8U));
                UINT16 tlvLen = (UINT16)((UINT16)body[5] | ((UINT16)body[6] << 8U));
                const UINT8 *tlvs = body + UKE_QMI_HDR_SIZE;

                if (msgId == UKE_QMI_WLFW_HOST_CAP && tlvLen <= (bodyLen - UKE_QMI_HDR_SIZE)) {
                    UKE_QMI_TLV_ITER it;
                    UKE_QMI_TLV_VIEW v;
                    UkeQmiTlvIterInit(&it, tlvs, tlvLen);
                    while (UkeQmiTlvIterNext(&it, &v) != 0) {
                        if (v.Tag == 0x1AU && v.Len == 1U) {
                            m->HostCapCalDone = v.Value[0];
                        }
                    }
                    MockQmiRespond(m, msgId, txnId, NULL, 0U);
                } else if (msgId == UKE_QMI_WLFW_CAP) {
                    UINT8 extra[14];
                    UKE_QMI_TLV_WRITER w;
                    UkeQmiTlvWriterInit(&w, extra, sizeof(extra));
                    UkeQmiTlvPutU32(&w, 0x11U, 0xFFU);
                    UkeQmiTlvPutU32(&w, 0x16U, 984U);
                    MockQmiRespond(m, msgId, txnId, extra, w.Pos);
                } else if (msgId == UKE_QMI_WLFW_DEVICE_INFO) {
                    UINT8 extra[24];
                    UKE_QMI_TLV_WRITER w;
                    UkeQmiTlvWriterInit(&w, extra, sizeof(extra));
                    UkeQmiTlvPutU64(&w, 0x10U, 0x0C000000ULL);
                    UkeQmiTlvPutU32(&w, 0x11U, 0x00200000U);
                    MockQmiRespond(m, msgId, txnId, extra, w.Pos);
                } else if (msgId == UKE_QMI_WLFW_BDF_DOWNLOAD) {
                    MockQmiRespond(m, msgId, txnId, NULL, 0U);
                    MockQmiPushInd(m, UKE_QMI_WLFW_FW_INIT_DONE_IND);
                    if (m->EmitWarmReady != 0U) {
                        MockQmiPushInd(m, UKE_QMI_WLFW_FW_READY_IND);
                    }
                } else if (msgId == UKE_QMI_WLFW_WLAN_MODE && tlvLen >= 7U) {
                    UINT32 mode = ReadLe32(tlvs, 3U);
                    if (mode == UKE_QMI_WLAN_MODE_CALIBRATION) {
                        MockQmiRespond(m, msgId, txnId, NULL, 0U);
                        m->SawCalMode = 1U;
                        if (m->EmitReadyOnCalMode != 0U) {
                            MockQmiPushInd(m, UKE_QMI_WLFW_CAL_DONE_IND);
                            MockQmiPushInd(m, UKE_QMI_WLFW_FW_READY_IND);
                        }
                    } else if (mode == UKE_QMI_WLAN_MODE_MISSION) {
                        if (m->RejectMissionOnce != 0U) {
                            UINT8 failTlv[7];
                            UINT8 qmiMsg[64];
                            UINT8 qWire[128];
                            UINT32 qWireLen = 0U;
                            UKE_QRTR_HDR qh;
                            m->RejectMissionOnce = 0U;
                            failTlv[0] = 0x02U;
                            WriteLe16(failTlv, 1U, 4U);
                            WriteLe16(failTlv, 3U, 1U); /* QMI_RESULT_FAILURE */
                            WriteLe16(failTlv, 5U, 1U);
                            memset(qmiMsg, 0, sizeof(qmiMsg));
                            qmiMsg[0] = UKE_QMI_TYPE_RESPONSE;
                            WriteLe16(qmiMsg, 1U, txnId);
                            WriteLe16(qmiMsg, 3U, msgId);
                            WriteLe16(qmiMsg, 5U, sizeof(failTlv));
                            memcpy(qmiMsg + UKE_QMI_HDR_SIZE, failTlv, sizeof(failTlv));
                            memset(&qh, 0, sizeof(qh));
                            qh.Version = UKE_QRTR_PROTO_VER_1;
                            qh.Type = UKE_QRTR_TYPE_DATA;
                            qh.SrcNodeId = 13U;
                            qh.SrcPortId = 0x123U;
                            qh.DstNodeId = UKE_QRTR_LOCAL_NODE_ID;
                            qh.DstPortId = UKE_QRTR_LOCAL_PORT_WLFW;
                            if (UkeQrtrEncodeV1(&qh, qmiMsg, UKE_QMI_HDR_SIZE + sizeof(failTlv), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK) {
                                MockQmiPushRx(m, qWire, qWireLen);
                            }
                        } else {
                            MockQmiRespond(m, msgId, txnId, NULL, 0U);
                            m->SawMissionMode = 1U;
                        }
                    } else {
                        MockQmiRespond(m, msgId, txnId, NULL, 0U);
                    }
                } else {
                    MockQmiRespond(m, msgId, txnId, NULL, 0U);
                }
            }
            m->TxScan += (16U + len + 7U) & ~7U;
        } else if (cmd == UKE_GLINK_CMD_OPEN) {
            UINT32 nameLen = ReadLe32(m->Smem, m->TxOff + m->TxScan + 4U);
            m->TxScan += 8U + ((nameLen + 7U) & ~7U);
        } else if (cmd == UKE_GLINK_CMD_RX_INTENT) {
            UINT32 cnt = ReadLe32(m->Smem, m->TxOff + m->TxScan + 4U);
            m->TxScan += 8U + (cnt * 8U);
        } else {
            m->TxScan += 8U;
        }
    }
}

static void TestQmiSkipCalAndBackoff(UINT32 emitWarmReady)
{
    UINT8 *smem = (UINT8 *)malloc(UKE_WPSS_SMEM_SPAN);
    UINT8 *tcsr = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *ipcc = (UINT8 *)calloc(1, 0x1000U);
    UKE_QMI_CTX *qmi = (UKE_QMI_CTX *)calloc(1, sizeof(UKE_QMI_CTX));
    MOCK_QMI_BRINGUP m;
    UKE_PIL_OPS pilOps;
    UKE_GLINK_OPS gOps;
    UKE_QMI_MISSION_PARAMS params;
    UKE_QMI_MISSION_HOOKS hooks;
    UINT32 descOff = 0U, txOff = 0U, rxOff = 0U, sz = 0U, existed = 0U;
    static const UINT8 kDummyBdf[4] = { 1, 2, 3, 4 };
    UINT32 err;

    memset(&m, 0, sizeof(m));
    CHECK(smem && tcsr && ipcc && qmi, "alloc skip-cal mock buffers");
    BuildSyntheticSmemImage(smem, 1, 32U);
    WriteLe32(smem, 0x00100000U + 0x0CU, 0x20U);
    WriteLe32(smem, 0x00100000U + 0x10U, 0x00010000U);
    memset(&pilOps, 0, sizeof(pilOps));
    CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_DESC, 32U, &pilOps, &descOff, &sz, &existed) == UKE_PIL_OK, "skip-cal alloc 0x1DE");
    CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_FIFO, 0x4000U, &pilOps, &txOff, &sz, &existed) == UKE_PIL_OK, "skip-cal alloc 0x1DF");
    CHECK(UkeSmemAllocUncached(smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, UKE_SMEM_ITEM_GLINK_RX_FIFO, 0x4000U, &pilOps, &rxOff, &sz, &existed) == UKE_PIL_OK, "skip-cal alloc 0x1E0");

    m.Smem = smem;
    m.DescOff = descOff;
    m.TxOff = txOff;
    m.RxOff = rxOff;
    m.HostCapCalDone = 0xFFU;
    m.EmitWarmReady = emitWarmReady;
    m.RejectMissionOnce = (emitWarmReady == 0U) ? 1U : 0U;
    m.EmitReadyOnCalMode = 1U;

    memset(&gOps, 0, sizeof(gOps));
    gOps.UserCtx = &m;
    gOps.GetTimeUs = MockQmiNowUs;
    gOps.DelayUs = MockQmiDelayUs;
    gOps.IpccKick = MockQmiPumpTx;

    CHECK(UkeQmiInit(qmi, smem, UKE_WPSS_SMEM_SPAN, tcsr, 0x1000U, ipcc, 0x1000U, &gOps) == UKE_QMI_OK, "skip-cal UkeQmiInit");

    /* Seed GLINK handshake + remote intent + QRTR NEW_SERVER */
    {
        UINT32 pos = 0U;
        UINT8 ctrl[UKE_QRTR_CTRL_PKT_SIZE];
        UINT8 qWire[UKE_QRTR_CTRL_WIRE_SIZE];
        UINT32 qWireLen = 0U;
        UKE_QRTR_HDR qh;

        WriteLe16(smem, rxOff + pos + 0U, UKE_GLINK_CMD_VERSION);
        WriteLe16(smem, rxOff + pos + 2U, UKE_GLINK_VERSION_1);
        WriteLe32(smem, rxOff + pos + 4U, UKE_GLINK_LOCAL_FEATURES);
        pos += 8U;
        WriteLe16(smem, rxOff + pos + 0U, UKE_GLINK_CMD_VERSION_ACK);
        WriteLe16(smem, rxOff + pos + 2U, UKE_GLINK_VERSION_1);
        WriteLe32(smem, rxOff + pos + 4U, UKE_GLINK_LOCAL_FEATURES);
        pos += 8U;
        WriteLe16(smem, rxOff + pos + 0U, UKE_GLINK_CMD_OPEN);
        WriteLe16(smem, rxOff + pos + 2U, 2U);
        WriteLe32(smem, rxOff + pos + 4U, 7U);
        memcpy(smem + rxOff + pos + 8U, "IPCRTR\0", 7U);
        pos += 16U;
        WriteLe16(smem, rxOff + pos + 0U, UKE_GLINK_CMD_OPEN_ACK);
        WriteLe16(smem, rxOff + pos + 2U, UKE_GLINK_LOCAL_IPCRTR_CID);
        WriteLe32(smem, rxOff + pos + 4U, 0U);
        pos += 8U;
        WriteLe16(smem, rxOff + pos + 0U, UKE_GLINK_CMD_RX_INTENT);
        WriteLe16(smem, rxOff + pos + 2U, 2U);
        WriteLe32(smem, rxOff + pos + 4U, 1U);
        WriteLe32(smem, rxOff + pos + 8U, 0x2000U);
        WriteLe32(smem, rxOff + pos + 12U, 7U);
        pos += 16U;
        m.RxHead = pos;
        WriteLe32(smem, descOff + 0x0CU, m.RxHead);

        memset(ctrl, 0, sizeof(ctrl));
        WriteLe32(ctrl, 0U, UKE_QRTR_TYPE_NEW_SERVER);
        WriteLe32(ctrl, 4U, UKE_QMI_SVC_WLFW);
        WriteLe32(ctrl, 8U, UKE_QMI_WLFW_QRTR_INSTANCE);
        WriteLe32(ctrl, 12U, 13U);
        WriteLe32(ctrl, 16U, 0x0123U);
        memset(&qh, 0, sizeof(qh));
        qh.Version   = UKE_QRTR_PROTO_VER_1;
        qh.Type      = UKE_QRTR_TYPE_NEW_SERVER;
        qh.SrcNodeId = 13U;
        qh.SrcPortId = UKE_QRTR_PORT_CTRL;
        qh.DstNodeId = UKE_QRTR_LOCAL_NODE_ID;
        qh.DstPortId = UKE_QRTR_PORT_CTRL;
        CHECK(UkeQrtrEncodeV1(&qh, ctrl, sizeof(ctrl), qWire, sizeof(qWire), &qWireLen) == UKE_QMI_OK, "encode NEW_SERVER for skip-cal");
        MockQmiPushRx(&m, qWire, qWireLen);
    }

    memset(&params, 0, sizeof(params));
    params.HostIovaStart   = UKE_QMI_DEFAULT_IOVA_START;
    params.HostIovaSize    = UKE_QMI_DEFAULT_IOVA_SIZE;
    params.MsaStart        = UKE_QMI_DEFAULT_MSA_START;
    params.MsaSize         = UKE_QMI_DEFAULT_MSA_SIZE;
    params.BdfData         = kDummyBdf;
    params.BdfSize         = sizeof(kDummyBdf);
    params.SkipColdBootCal = 1U;
    params.CalDone         = 1U;

    memset(&hooks, 0, sizeof(hooks));
    hooks.OnBootPhase = MockQmiOnBootPhase;
    hooks.HookCtx = &m;

    err = UkeQmiRunMissionBringup(qmi, &params, &hooks);
    if (err != UKE_QMI_OK) {
        fprintf(stderr, "skip-cal diag: emitWarmReady=%u err=%u step=%u msg=0x%x res=%u qerr=%u\n",
                emitWarmReady, err, qmi->Diag.LastStep, qmi->Diag.LastMsgId,
                qmi->Diag.LastQmiResult, qmi->Diag.LastQmiError);
    }
    CHECK(err == UKE_QMI_OK, "UkeQmiRunMissionBringup skip-cal succeeded");
    CHECK(m.HostCapCalDone == 1U, "UkeQmiRunMissionBringup sent HOST_CAP TLV 0x1A cal_done=1");
    CHECK(m.SawMissionMode == 1U, "UkeQmiRunMissionBringup reached MISSION mode");
    CHECK(UKE_QMI_WARM_READY_TIMEOUT_MS == 500U,
          "warm-ready timeout bounded to 500ms so fallback stays under 10s watchdog");

    if (emitWarmReady != 0U) {
        CHECK(m.SawCalMode == 0U && qmi->Diag.ColdCalFallbackUsed == 0U,
              "direct MISSION skips MODE(CALIBRATION) with no fallback");
        CHECK(m.PhaseCount == 3U &&
              m.Phases[0] == UKE_QMI_BOOT_PHASE_HOST_CAP_CALDONE &&
              m.Phases[1] == UKE_QMI_BOOT_PHASE_WARM_READY_OK &&
              m.Phases[2] == UKE_QMI_BOOT_PHASE_MISSION_OK,
              "direct MISSION phase breadcrumbs exact");
    } else {
        CHECK(m.SawCalMode == 1U && qmi->Diag.ColdCalFallbackUsed == 1U,
              "rejected direct MISSION triggers in-place cold-cal fallback and retries");
        CHECK(m.PhaseCount == 5U &&
              m.Phases[0] == UKE_QMI_BOOT_PHASE_HOST_CAP_CALDONE &&
              m.Phases[1] == UKE_QMI_BOOT_PHASE_WARM_READY_OK &&
              m.Phases[2] == UKE_QMI_BOOT_PHASE_FALLBACK_COLD &&
              m.Phases[3] == UKE_QMI_BOOT_PHASE_COLD_CAL_DONE &&
              m.Phases[4] == UKE_QMI_BOOT_PHASE_MISSION_OK,
              "direct MISSION fallback phase breadcrumbs exact");
    }

    free(smem); free(tcsr); free(ipcc); free(qmi);
}

static void TestF2bSmmuLpae(void)
{
    UINT8 *gr = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *cb = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pt = (UINT8 *)calloc(1, UKE_SMMU_PT_POOL_DEFAULT_BYTES);
    UKE_SMMU_STATE st;
    UKE_SMMU_FAULT_INFO fault;
    UINT64 outPa = 0ULL, outDesc = 0ULL;
    UINT32 rc;

    CHECK(gr && cb && pt, "alloc SMMU LPAE buffers");

    /* Exact live Gate F2a silicon registers from Pad 7 */
    WriteLe32(gr, UKE_SMMU_GR0_CR0,  0x002A0406U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR0, 0x4C017E6EU); /* num_smrg=110 */
    WriteLe32(gr, UKE_SMMU_GR0_IDR1, 0x60000047U); /* num_cb=71, pg=4096, ndxb=6 -> 0x80000 */
    WriteLe32(gr, UKE_SMMU_GR0_IDR2, 0x00005111U); /* 36-bit IAS/OAS/UBS */
    WriteLe32(gr, UKE_SMMU_GR0_IDR7, 0x00000024U);
    WriteLe32(gr, UKE_SMMU_GR0_SMR_BASE  + 0U * 4U, 0x80000800U);
    WriteLe32(gr, UKE_SMMU_GR0_S2CR_BASE + 0U * 4U, 0U);
    WriteLe32(gr, UKE_SMMU_GR0_SMR_BASE  + 1U * 4U, 0x80000801U);
    WriteLe32(gr, UKE_SMMU_GR0_S2CR_BASE + 1U * 4U, 1U);
    WriteLe32(gr, UKE_SMMU_GR0_SMR_BASE  + 2U * 4U, 0x80021C00U); /* display handoff */
    WriteLe32(gr, UKE_SMMU_GR0_S2CR_BASE + 2U * 4U, 2U);
    WriteLe32(gr, UKE_SMMU_GR0_SMR_BASE  + 3U * 4U, 0x80000803U);
    WriteLe32(gr, UKE_SMMU_GR0_S2CR_BASE + 3U * 4U, 3U);
    WriteLe32(gr, UKE_SMMU_GR1_CBAR_BASE + 0U * 4U, 0x00010000U);
    WriteLe32(gr, UKE_SMMU_GR1_CBAR_BASE + 1U * 4U, 0x00010000U);
    WriteLe32(gr, UKE_SMMU_GR1_CBAR_BASE + 2U * 4U, 0x00010000U);
    WriteLe32(gr, UKE_SMMU_GR1_CBAR_BASE + 3U * 4U, 0x00010000U);
    WriteLe32(gr, UKE_SMMU_GR1_CBAR_BASE + 4U * 4U, 0x000100FFU);

    rc = UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, 0x00080000U, &st);
    CHECK(rc == UKE_SMMU_ERR_CB_OUT_OF_WINDOW, "rev46 512 KiB SMMU window rejects CB[5] at +0x85000");

    rc = UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, UKE_WPSS_SMMU_FULL_SPAN, &st);
    CHECK(rc == UKE_SMMU_OK && st.SmrIdx == 4U && st.CbIdx == 5U && st.CbPhysAddr == 0x15085000ULL,
          "dynamic discovery finds SMR[4] & CB[5] @ 0x15085000");

    rc = UkeSmmuProgram(
        &st, cb, 0x1000U,
        pt, 0x120000000ULL, UKE_SMMU_PT_POOL_DEFAULT_BYTES,
        0x140000000ULL, UKE_CE_DMA_POOL_MIN_SIZE,
        UKE_SMMU_MSI_DOORBELL_PA
    );
    CHECK(rc == UKE_SMMU_OK && st.MsiDoorbellIova == 0xC0000040ULL, "SMMU program ok, MSI IOVA == 0xC0000040");
    CHECK(ReadLe32(gr, UKE_SMMU_GR1_CBA2R_BASE + 5U * 4U) == 1U, "CBA2R[5] == 1");
    CHECK(ReadLe32(gr, UKE_SMMU_GR1_CBAR_BASE  + 5U * 4U) == 0x00010000U, "CBAR[5] == 0x00010000");
    CHECK(ReadLe32(gr, UKE_SMMU_GR0_SMR_BASE   + 4U * 4U) == 0x80011400U, "SMR[4] == 0x80011400");
    CHECK(ReadLe32(gr, UKE_SMMU_GR0_S2CR_BASE  + 4U * 4U) == 5U, "S2CR[4] == 5 (TYPE=0, NEVER TYPE=1)");
    CHECK(ReadLe32(cb, UKE_SMMU_CB_TCR) == 0x0080351CU && ReadLe32(cb, UKE_SMMU_CB_MAIR0) == UKE_SMMU_MAIR0_DEFAULT &&
          ReadLe32(cb, UKE_SMMU_CB_SCTLR) == 0x00000161U, "CB[5] TCR/MAIR0/SCTLR exact");

    rc = UkeSmmuPtWalk(&st.PtPool, 0xC0000040ULL, &outPa, &outDesc);
    CHECK(rc == UKE_SMMU_OK && outPa == 0x17110040ULL && ((outDesc >> 2U) & 7ULL) == 0ULL,
          "LPAE walk 0xC0000040 -> PA 0x17110040 Device-nGnRnE");
    rc = UkeSmmuPtWalk(&st.PtPool, 0xB0012345ULL, &outPa, &outDesc);
    CHECK(rc == UKE_SMMU_OK && outPa == 0x140012345ULL && ((outDesc >> 2U) & 7ULL) == 1ULL,
          "LPAE walk 0xB0012345 -> PA 0x140012345 Normal WBWA");
    CHECK(UkeSmmuPtWalk(&st.PtPool, 0xB0100000ULL, &outPa, &outDesc) == UKE_SMMU_ERR_NOT_MAPPED,
          "unmapped IOVA faults cleanly");

    WriteLe32(cb, UKE_SMMU_CB_FSR, 0x00000400U);
    CHECK(UkeSmmuReadFsr(&st, &fault) == UKE_SMMU_OK &&
          (fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) == 0U,
          "CBn_FSR FORMAT=2 (0x400) has zero fault bits");

    WriteLe32(cb, UKE_SMMU_CB_FSR, 0x00000402U);
    CHECK(UkeSmmuReadFsr(&st, &fault) == UKE_SMMU_OK &&
          (fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) != 0U,
          "CBn_FSR FORMAT=2|TF (0x402) flags translation fault");

    WriteLe32(cb, UKE_SMMU_CB_FSR, 0x40000002U);
    CHECK(UkeSmmuReadFsr(&st, &fault) == UKE_SMMU_OK && fault.Fsr == 0x40000002U &&
          (fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) != 0U, "UkeSmmuReadFsr works");

    WriteLe32(cb, UKE_SMMU_CB_TLBSTATUS, UKE_SMMU_TLBSTATUS_SACTIVE);
    CHECK(UkeSmmuTeardown(&st) == UKE_SMMU_ERR_TLB_TIMEOUT && st.Initialized &&
          st.TlbSyncTimedOut && ReadLe32(gr, UKE_SMMU_GR0_SMR_BASE + 4U * 4U) != 0U,
          "failed TLB sync preserves stream ownership");
    WriteLe32(cb, UKE_SMMU_CB_TLBSTATUS, 0U);
    CHECK(UkeSmmuTeardown(&st) == UKE_SMMU_OK && !st.Initialized, "retry can finish detach");
    CHECK(ReadLe32(gr, UKE_SMMU_GR0_SMR_BASE + 4U * 4U) == 0U &&
          ReadLe32(gr, UKE_SMMU_GR0_S2CR_BASE + 4U * 4U) == UKE_SMMU_S2CR_TYPE_FAULT &&
          ReadLe32(gr, UKE_SMMU_GR0_SMR_BASE + 2U * 4U) == 0x80021C00U,
          "teardown clears ONLY SMR[4]/S2CR[4]/CB[5] and preserves display handoff SMR[2]");

    free(gr); free(cb); free(pt);
}

static void TestF2bCeSrng(void)
{
    UINT8 *bar  = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *pool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UKE_CE_STATE ce;
    UINT32 barOff = 0U;
    UINT32 rc;

    CHECK(bar && pool, "alloc CE SRNG buffers");

    CHECK(UkeCeMapRegOffset(0x01B80000U, &barOff) == 1 && barOff == 0x100000U, "win 0x37 CE0 SRC");
    CHECK(UkeCeMapRegOffset(0x00A00000U, &barOff) == 1 && barOff == 0x080000U, "win 0x14 UMAC");
    CHECK(UkeCeMapRegOffset(0x00100000U, &barOff) == 1 && barOff == 0x180000U, "win 0x02 CMEM");
    CHECK(UkeCeMapRegOffset(0x00E00000U, &barOff) == 0, "invalid BAR window rejected");

    rc = UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, pool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL);
    CHECK(rc == UKE_CE_OK && ce.Initialized == 1U, "UkeCeInit succeeds");
    CHECK(ReadLe32(bar, 0x105058U + UKE_SRNG_REG_MSI1_BASE_LSB) == 0xC0000040U &&
          ReadLe32(bar, 0x105058U + UKE_SRNG_REG_MSI1_BASE_MSB) == 0x00000100U &&
          ReadLe32(bar, 0x105058U + UKE_SRNG_REG_MSI1_DATA)     == 802U,
          "CE2 MSI1 configured for 0xC0000040 / enable / GSI 802");
    CHECK((ReadLe32(bar, 0x105000U + UKE_SRNG_CE_DST_MAX_BUF_LEN) & 0xFFFFU) == 3520U, "CE2 max_buf_len == 3520");
    CHECK((ReadLe32(bar, 0x103000U + UKE_SRNG_CE_DST_MAX_BUF_LEN) & 0xFFFFU) == 2048U, "CE1 max_buf_len == 2048");
    CHECK(ReadLe32(bar, 0x105400U + UKE_SRNG_REG1_HP) == 62U, "CE2 DST pre-posted 31 buffers (62 dwords)");

    /* Simulate firmware HTC_MSG_READY_EX on CE2 */
    {
        UINT8 *slot0 = ce.Pipes[2].BufPoolVa;
        UKE_HTC_READY_INFO ready;
        UINT8 raw[64];
        UINT32 rawLen = 0U;

        memset(slot0, 0, 20U);
        slot0[0] = 0U; slot0[2] = 12U;
        slot0[8] = 0x01U; slot0[10] = 0x20U; slot0[12] = 0x00U; slot0[13] = 0x06U;
        slot0[14] = 0x09U; slot0[16] = 0x02U; slot0[17] = 0x10U;

        ce.Pipes[2].StatusRing.RingVa[0] = (20U << 16U);
        ce.Pipes[2].StatusRing.RingVa[1] = 0x0001U;
        *ce.Pipes[2].StatusRing.WbPtrVa  = 4U;

        rc = UkeCePollCe2ForHtcReady(&ce, &ready, raw, (UINT32)sizeof(raw), &rawLen);
        CHECK(rc == UKE_CE_OK && ready.Valid == 1U && ready.IsExtended == 1U &&
              ready.MessageId == 1U && ready.CreditCount == 32U && ready.CreditSize == 1536U &&
              ready.MaxEndpoints == 9U && ready.HtcVersion == 2U && ready.MaxMsgsPerBundle == 16U,
              "CE2 RX decoded HTC_MSG_READY_EX");
        CHECK(ReadLe32(bar, 0x105408U + UKE_SRNG_REG1_TP) == 4U, "CE2 DST_STATUS TP updated to 4");
    }

    /* Also verify HTC_MSG_READY_EXT_ID (0x0006) standalone decode */
    {
        UINT8 extPkt[20];
        UKE_HTC_READY_INFO ready;
        memset(extPkt, 0, sizeof(extPkt));
        extPkt[0] = 0U; extPkt[2] = 12U;
        extPkt[8] = 0x06U; extPkt[10] = 0x10U; extPkt[12] = 0x80U; extPkt[13] = 0x06U; extPkt[14] = 0x08U;
        CHECK(UkeCeDecodeHtcReady(extPkt, sizeof(extPkt), &ready) == 1 &&
              ready.MessageId == UKE_HTC_MSG_READY_EXT_ID && ready.CreditCount == 16U,
              "HTC_MSG_READY_EXT_ID (0x0006) decoded");
    }

    CHECK(UKE_WMI_SCAN_CTRL_PASSIVE == 0x0001002DU && UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS == 15000U,
          "strict passive scan flags 0x0001002D & 15000 ms timeout");

    UkeCeTeardown(&ce);
    CHECK(ce.Initialized == 0U && ReadLe32(bar, 0x105058U + UKE_SRNG_REG_MISC) == 0U, "CE teardown disables rings");

    free(bar); free(pool);
}

/* =========================================================================
 * Gate F3 Unit Tests: Dynamic SMMU Map, CE7 Defensive Ring, HTC Credits &
 * Trailers, and Full WMI TLV Boot + Active Scan ("Xiaomi_F29F") Loopback
 * ========================================================================= */

static void TestF3SmmuDynamicAndCe7(void)
{
    UINT8 *gr   = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *cb   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pt   = (UINT8 *)calloc(1, UKE_SMMU_PT_POOL_DEFAULT_BYTES);
    UINT8 *bar  = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *pool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UKE_SMMU_STATE smmu;
    UKE_CE_STATE ce;
    UINT64 outPa = 0ULL;
    UINT64 outDesc = 0ULL;
    UINT32 rc;

    CHECK(gr && cb && pt && bar && pool, "alloc F3 SMMU/CE7 test buffers");
    CHECK(UKE_SMMU_PT_POOL_DEFAULT_PAGES == 64U && UKE_SMMU_PT_POOL_DEFAULT_BYTES == 262144U,
          "SMMU PT pool expanded to 64 pages (256 KiB)");
    CHECK(UKE_CE_MAX_PIPES == 8U, "UKE_CE_MAX_PIPES == 8");

    /* Program live Pad 7 SMMU geometry */
    WriteLe32(gr, UKE_SMMU_GR0_CR0,  0x002A0406U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR0, 0x4C017E6EU);
    WriteLe32(gr, UKE_SMMU_GR0_IDR1, 0x60000047U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR2, 0x00005111U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR7, 0x00000024U);
    CHECK(UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, UKE_WPSS_SMMU_FULL_SPAN, &smmu) == UKE_SMMU_OK,
          "F3 SMMU discover");
    CHECK(UkeSmmuProgram(&smmu, cb, 0x1000U, pt, 0x120000000ULL, UKE_SMMU_PT_POOL_DEFAULT_BYTES,
                         0x140000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, UKE_SMMU_MSI_DOORBELL_PA) == UKE_SMMU_OK,
          "F3 SMMU program");

    /* Reject overlaps with 0xB0000000..0xB01FFFFF CE pool & 0xC0000000 MSI page */
    CHECK(UkeSmmuMapDynamicRegion(&smmu, 0xB0000000ULL, 0x150000000ULL, 0x10000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA)
          == UKE_SMMU_ERR_IOVA_RANGE, "dynamic map rejects CE pool base 0xB0000000");
    CHECK(UkeSmmuMapDynamicRegion(&smmu, 0xB01FF000ULL, 0x150000000ULL, 0x1000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA)
          == UKE_SMMU_ERR_IOVA_RANGE, "dynamic map rejects guard below 0xB0200000");
    CHECK(UkeSmmuMapDynamicRegion(&smmu, 0xC0000000ULL, 0x150000000ULL, 0x1000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA)
          == UKE_SMMU_ERR_IOVA_RANGE, "dynamic map rejects MSI page 0xC0000000");
    CHECK(UkeSmmuMapDynamicRegion(&smmu, 0xBFFFF000ULL, 0x150000000ULL, 0x2000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA)
          == UKE_SMMU_ERR_IOVA_RANGE, "dynamic map rejects crossing into 0xC0000000");
    CHECK(UkeSmmuMapDynamicRegion(&smmu, 0xB0200100ULL, 0x150000000ULL, 0x1000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA)
          == UKE_SMMU_ERR_UNALIGNED, "dynamic map rejects unaligned IOVA");

    /* Valid dynamic mappings at 0xB0200000+ */
    rc = UkeSmmuMapDynamicRegion(&smmu, 0xB0200000ULL, 0x150000000ULL, 0x40000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
    CHECK(rc == UKE_SMMU_OK, "dynamic map 256 KiB @ 0xB0200000 succeeds");
    rc = UkeSmmuMapDynamicRegion(&smmu, 0xB0240000ULL, 0x160000000ULL, 0x80000U, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
    CHECK(rc == UKE_SMMU_OK, "dynamic map 512 KiB @ 0xB0240000 succeeds");

    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xB023F123ULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x15003F123ULL && ((outDesc >> 2U) & 7ULL) == 1ULL,
          "dynamic chunk 0 LPAE walk resolves PA + WBWA");
    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xB02B0ABCULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x160070ABCULL && ((outDesc >> 2U) & 7ULL) == 1ULL,
          "dynamic chunk 1 LPAE walk resolves PA + WBWA");
    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xB0000000ULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x140000000ULL, "original CE DMA pool mapping untouched");
    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xC0000040ULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x17110040ULL, "original MSI doorbell mapping untouched");

    /* CE0..CE4 + defensive CE7 initialization inside 1 MiB DMA pool */
    rc = UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, pool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL);
    CHECK(rc == UKE_CE_OK && ce.DmaPoolUsed <= UKE_CE_DMA_POOL_MIN_SIZE,
          "UkeCeInit CE0..4 + CE7 fits inside 1 MiB DMA pool");
    CHECK(ce.Pipes[4].PrimaryRing.NumEntries == UKE_CE4_ENTRIES &&
          ce.Pipes[4].IsRx == 0U &&
          ce.Pipes[4].PipeFlags == UKE_CE_FLAG_DISABLE_INTR &&
          ce.Pipes[4].MaxBufSize == UKE_CE4_BUF_SIZE &&
          ce.Pipes[4].PrimaryRing.RingId == UKE_CE4_RING_ID &&
          ce.Pipes[4].PrimaryRing.Reg0BarOff == 0x108000U &&
          ce.Pipes[4].PrimaryRing.Reg1BarOff == 0x108400U &&
          ce.Pipes[4].PrimaryRing.MsiEnabled == 0U,
          "CE4 TX initialized (256 x 256 B, polled flags=0x8, ring_id=0x44, bar+0x108000/+0x108400)");
    CHECK(ReadLe32(bar, 0x108000U + UKE_SRNG_REG_MSI1_BASE_LSB) == 0U &&
          ReadLe32(bar, 0x108000U + UKE_SRNG_REG_MSI1_BASE_MSB) == 0U &&
          ReadLe32(bar, 0x108000U + UKE_SRNG_REG_MSI1_DATA) == 0U &&
          ReadLe32(bar, 0x108000U + UKE_SRNG_SRC_INT_SETUP) == 0U &&
          ReadLe32(bar, 0x108000U + UKE_SRNG_REG_MISC) == UKE_SRNG_MISC_SRC_ENABLE,
          "CE4 MSI1/intr disabled and SRC ring enabled");
    CHECK(ce.Pipes[1].PrimaryRing.NumEntries == UKE_CE1_ENTRIES &&
          ce.Pipes[1].IsRx == 1U && ce.Pipes[1].MaxBufSize == UKE_CE1_BUF_SIZE &&
          ReadLe32(bar, 0x103058U + UKE_SRNG_REG_MSI1_DATA) == 801U,
          "CE1 DST+STATUS initialized (64 x 2048 B, GSI 801)");
    CHECK(ce.Pipes[7].PrimaryRing.NumEntries == UKE_CE7_ENTRIES &&
          ce.Pipes[7].IsRx == 1U && ce.Pipes[7].MaxBufSize == UKE_CE7_BUF_SIZE,
          "CE7 DST+STATUS initialized (32 x 2048 B)");
    CHECK(ReadLe32(bar, 0x10F058U + UKE_SRNG_REG_MSI1_DATA) == 807U &&
          (ReadLe32(bar, 0x10F000U + UKE_SRNG_CE_DST_MAX_BUF_LEN) & 0xFFFFU) == 2048U,
          "CE7 MSI1 GSI 807 and max_buf_len == 2048 programmed");
    CHECK(ce.Pipes[5].PrimaryRing.NumEntries == 0U &&
          ce.Pipes[6].PrimaryRing.NumEntries == 0U,
          "CE5..CE6 remain uninitialized");
    {
        UINT8 dummy[16] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
        UINT32 nbytes = 0U;
        UINT16 meta = 0U;
        CHECK(UkeCe4Send(&ce, dummy, 12U, 1U) == UKE_CE_OK &&
              ce.Ce4TxCount == 1U &&
              ReadLe32(bar, 0x108400U + UKE_SRNG_REG1_HP) == 4U &&
              ((ce.Pipes[4].PrimaryRing.RingVa[1] >> 16U) & 0xFFFFU) == 12U &&
              ce.Pipes[4].PrimaryRing.RingVa[2] == 1U,
              "UkeCe4Send enqueues descriptor and rings bar+0x108400 HP=4");
        CHECK(UkeCeSend(&ce, 6U, dummy, 8U, 0U) == UKE_CE_ERR_BAD_CE_ID, "CE6 send rejected cleanly");
        CHECK(UkeCePollRx(&ce, 5U, dummy, 16U, &nbytes, NULL) == UKE_CE_ERR_BAD_CE_ID, "CE5 poll rejected cleanly");
        /* Simulate one RX packet on CE1 */
        ce.Pipes[1].BufPoolVa[0] = 0xA5U;
        ce.Pipes[1].StatusRing.RingVa[0] = (12U << 16U);
        ce.Pipes[1].StatusRing.RingVa[1] = 0x0001U;
        *ce.Pipes[1].StatusRing.WbPtrVa  = 4U;
        CHECK(UkeCe1PollRx(&ce, dummy, 16U, &nbytes, &meta) == UKE_CE_OK &&
              nbytes == 12U && meta == 1U && dummy[0] == 0xA5U && ce.Ce1RxCount == 1U,
              "UkeCe1PollRx & Ce1RxCount increment work");
        /* Simulate one RX packet on CE7 */
        ce.Pipes[7].BufPoolVa[0] = 0x5AU;
        ce.Pipes[7].StatusRing.RingVa[0] = (12U << 16U);
        ce.Pipes[7].StatusRing.RingVa[1] = 0x0003U;
        *ce.Pipes[7].StatusRing.WbPtrVa  = 4U;
        CHECK(UkeCePollRx(&ce, 7U, dummy, 16U, &nbytes, NULL) == UKE_CE_OK &&
              nbytes == 12U && dummy[0] == 0x5AU && ce.Ce7RxCount == 1U,
              "CE7 RX poll & Ce7RxCount increment work");
    }

    CHECK(UKE_WMI_SCAN_CTRL_PASSIVE == 0x0001002DU && UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS == 15000U,
          "strict passive scan flags 0x0001002D & 15000 ms timeout");

    UkeCeTeardown(&ce);
    CHECK((ReadLe32(bar, 0x108000U + UKE_SRNG_REG_MISC) & UKE_SRNG_MISC_RING_ENABLE) == 0U,
          "CE4 disabled on teardown");
    CHECK((ReadLe32(bar, 0x10F058U + UKE_SRNG_REG_MISC) & UKE_SRNG_MISC_RING_ENABLE) == 0U,
          "CE7 disabled on teardown");
    UkeSmmuTeardown(&smmu);

    free(gr); free(cb); free(pt); free(bar); free(pool);
}

typedef struct _MOCK_FW_LOOPBACK {
    UKE_CE_STATE   *Ce;
    UKE_SMMU_STATE *Smmu;
    UINT64          TimeUs;
    UINT64          NextDynIova;
    UINT64          NextDynPa;
    UINT32          Ce0ConsumedIdx;
    UINT32          Ce3ConsumedIdx;
    UINT32          Ce2InjectSlot;
    UINT32          Ce7InjectSlot;
    UINT32          ConnHttSeen;
    UINT32          ConnWmiSeen;
    UINT32          ConnWmacSeen;
    UINT32          SetupCompleteSeen;
    UINT32          WmiInitSeen;
    UINT32          WmiVdevCreateSeen;
    UINT32          WmiStartScanSeen;
    UINT32          HoldScanCompletion;
    UINT64          ScanQuiesceAtUs;
    UINT32          AbortScanTask;
    UINT32          WmiRegdomainSeen;
    UINT32          WmiStopScanSeen;
    UINT32          WmiPdevParamSeen;
    UINT32          WmiPdevParamMask;
    UINT32          ScanChanListCmdCount;
    UINT32          AllocChunkCalls;
    UINT32          ForceZeroReadyMac;
} MOCK_FW_LOOPBACK;

static void MockFwInjectRx(UKE_CE_STATE *ce, UINT32 ceId, UINT32 *slotCounter, const UINT8 *pkt, UINT32 len, UINT16 meta)
{
    UKE_CE_PIPE *pipe = &ce->Pipes[ceId];
    UKE_SRNG_RING *st = &pipe->StatusRing;
    UINT32 slot = (*slotCounter) % pipe->NumEntries;
    UINT32 hpDw = (*slotCounter % pipe->NumEntries) * st->EntrySizeDwords;
    UINT32 nextHpDw = hpDw + st->EntrySizeDwords;
    if (nextHpDw >= st->RingSizeDwords) {
        nextHpDw = 0U;
    }

    memcpy(pipe->BufPoolVa + ((UINT64)slot * (UINT64)pipe->BufStride), pkt, len);
    st->RingVa[hpDw + 0U] = (len << 16U);
    st->RingVa[hpDw + 1U] = (UINT32)meta;
    *st->WbPtrVa = nextHpDw;
    (*slotCounter)++;
}

static void MockFwInjectHtc(
    MOCK_FW_LOOPBACK *fw,
    UINT8 epId,
    UINT8 flags,
    const UINT8 *upper,
    UINT32 upperLen,
    const UINT8 *trailer,
    UINT8 trailerLen
)
{
    UINT8 pkt[UKE_WMI_MAX_PKT_BYTES];
    UINT16 payLen = (UINT16)(upperLen + (UINT32)trailerLen);
    memset(pkt, 0, UKE_HTC_HDR_BYTES);
    pkt[0] = epId;
    pkt[1] = flags;
    WriteLe16(pkt, 2U, payLen);
    pkt[4] = trailerLen;
    if (upperLen > 0U && upper != NULL) {
        memcpy(pkt + UKE_HTC_HDR_BYTES, upper, upperLen);
    }
    if (trailerLen > 0U && trailer != NULL) {
        memcpy(pkt + UKE_HTC_HDR_BYTES + upperLen, trailer, trailerLen);
    }
    MockFwInjectRx(fw->Ce, 2U, &fw->Ce2InjectSlot, pkt, UKE_HTC_HDR_BYTES + (UINT32)payLen, (UINT16)epId);
}

static void MockFwInjectCreditOnly(MOCK_FW_LOOPBACK *fw, UINT8 epId, UINT8 credits)
{
    /* Include both an unhandled record (0x02, len=4 -> 8B) and HTC_RECORD_CREDITS (0x01, len=4 -> 8B) */
    UINT8 tr[16];
    memset(tr, 0, sizeof(tr));
    tr[0] = 0x02U; tr[1] = 4U; /* Unhandled record -> must be skipped cleanly */
    tr[8] = UKE_HTC_RECORD_CREDITS; tr[9] = 4U;
    tr[12] = epId; tr[13] = credits;
    MockFwInjectHtc(fw, 0U, UKE_HTC_FLAG_RECV_TRAILER, NULL, 0U, tr, (UINT8)sizeof(tr));
}

static UINT32 BuildMockBeaconFrame(
    UINT8 *out,
    UINT8 fc0,
    const UINT8 bssid[6],
    UINT16 cap,
    const char *ssid,
    int addWpa2Psk,
    int addWpa3Sae,
    UINT8 dsChan
)
{
    UINT32 pos = 0U;
    size_t ssidLen = strlen(ssid);
    memset(out, 0, 160U);
    out[0] = fc0; /* 0x80 Beacon or 0x50 ProbeResp */
    memset(out + 4U, 0xFF, 6U);   /* DA = broadcast */
    memcpy(out + 10U, bssid, 6U); /* SA = BSSID */
    memcpy(out + 16U, bssid, 6U); /* BSSID (addr3) */
    WriteLe16(out, 32U, 100U);    /* Beacon interval */
    WriteLe16(out, 34U, cap);     /* Capability */
    pos = 36U;

    /* IE 0: SSID */
    out[pos++] = 0U;
    out[pos++] = (UINT8)ssidLen;
    memcpy(out + pos, ssid, ssidLen);
    pos += (UINT32)ssidLen;

    /* IE 3: DS Parameter Set */
    if (dsChan != 0U) {
        out[pos++] = 3U;
        out[pos++] = 1U;
        out[pos++] = dsChan;
    }

    /* IE 48: RSN */
    if (addWpa2Psk || addWpa3Sae) {
        UINT16 akmCount = (UINT16)((addWpa2Psk ? 1U : 0U) + (addWpa3Sae ? 1U : 0U));
        UINT8 rsnLen = (UINT8)(12U + 2U + (akmCount * 4U) + 2U);
        out[pos++] = 48U;
        out[pos++] = rsnLen;
        WriteLe16(out, pos, 1U); pos += 2U;                                 /* Version 1 */
        out[pos++] = 0x00U; out[pos++] = 0x0FU; out[pos++] = 0xACU; out[pos++] = 0x04U; /* Group CCMP */
        WriteLe16(out, pos, 1U); pos += 2U;                                 /* Pairwise count = 1 */
        out[pos++] = 0x00U; out[pos++] = 0x0FU; out[pos++] = 0xACU; out[pos++] = 0x04U; /* Pairwise CCMP */
        WriteLe16(out, pos, akmCount); pos += 2U;
        if (addWpa2Psk) {
            out[pos++] = 0x00U; out[pos++] = 0x0FU; out[pos++] = 0xACU; out[pos++] = 0x02U; /* PSK */
        }
        if (addWpa3Sae) {
            out[pos++] = 0x00U; out[pos++] = 0x0FU; out[pos++] = 0xACU; out[pos++] = 0x08U; /* SAE */
        }
        WriteLe16(out, pos, 0x000CU); pos += 2U;                            /* RSN Caps */
    }
    return pos;
}

static void MockFwInjectMgmtRx(
    MOCK_FW_LOOPBACK *fw,
    UINT32 chan,
    UINT32 snr,
    UINT32 status,
    INT32 rssi,
    UINT32 chanFreq,
    const UINT8 *frame,
    UINT32 frameLen
)
{
    UINT8 wmi[512];
    UINT32 padded = (frameLen + 3U) & ~3U;
    UINT32 totalLen = 4U + 72U + 4U + padded;
    memset(wmi, 0, totalLen);
    WriteLe32(wmi, 0U, UKE_WMI_MGMT_RX_EVENTID);
    /* TLV [0]: wmi_mgmt_rx_hdr (72 B, 0x002c0044) */
    WriteLe32(wmi, 4U + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_MGMT_RX_HDR, 68U));
    WriteLe32(wmi, 4U + 4U,  chan);
    WriteLe32(wmi, 4U + 8U,  snr);
    WriteLe32(wmi, 4U + 20U, frameLen);
    WriteLe32(wmi, 4U + 24U, status);
    WriteLe32(wmi, 4U + 48U, (UINT32)rssi);
    WriteLe32(wmi, 4U + 64U, 0U); /* pdev_id = 0 */
    WriteLe32(wmi, 4U + 68U, chanFreq);
    /* TLV [1]: raw 802.11 frame (0x0011) at payload + 76 */
    WriteLe32(wmi, 4U + 72U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, frameLen));
    memcpy(wmi + 4U + 76U, frame, frameLen);
    MockFwInjectHtc(fw, 2U, 0U, wmi, totalLen, NULL, 0U);
}

static void MockFwProcessTxRings(MOCK_FW_LOOPBACK *fw)
{
    /* Process CE0 (EP0 control) */
    {
        UKE_CE_PIPE *ce0 = &fw->Ce->Pipes[0];
        UKE_SRNG_RING *src = &ce0->PrimaryRing;
        while ((fw->Ce0ConsumedIdx * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
            UINT32 slot = fw->Ce0ConsumedIdx % ce0->NumEntries;
            UINT32 descOff = slot * src->EntrySizeDwords;
            UINT32 nbytes = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
            UINT32 tid = src->RingVa[descOff + 2U];
            const UINT8 *pkt = ce0->BufPoolVa + ((UINT64)slot * (UINT64)ce0->BufStride);
            UINT16 msgId;

            CHECK(tid == 0U && nbytes >= 16U && pkt[0] == 0U, "CE0 TX is valid EP0 frame");
            msgId = (UINT16)((UINT16)pkt[8] | ((UINT16)pkt[9] << 8U));
            if (msgId == UKE_HTC_MSG_CONNECT_SERVICE_ID) {
                UINT16 svcId = (UINT16)((UINT16)pkt[10] | ((UINT16)pkt[11] << 8U));
                UINT16 flags = (UINT16)((UINT16)pkt[12] | ((UINT16)pkt[13] << 8U));
                UINT8 resp[12];
                memset(resp, 0, sizeof(resp));
                WriteLe16(resp, 0U, UKE_HTC_MSG_CONNECT_SERVICE_RESP_ID);
                WriteLe16(resp, 2U, svcId);
                resp[4] = 0U; /* HTC_SERVICE_SUCCESS */
                WriteLe16(resp, 6U, 2048U);
                if (svcId == UKE_HTC_SVC_HTT_DATA_MSG) {
                    CHECK(flags == 0x0008U, "HTT_DATA_MSG_SVC ConnectionFlags == 0x0008");
                    resp[5] = 1U;
                    fw->ConnHttSeen++;
                } else if (svcId == UKE_HTC_SVC_WMI_CONTROL) {
                    CHECK(flags == 0x0200U, "WMI_CONTROL_SVC ConnectionFlags == 0x0200");
                    resp[5] = 2U;
                    fw->ConnWmiSeen++;
                } else if (svcId == UKE_HTC_SVC_WMI_CONTROL_WMAC) {
                    CHECK(flags == 0x0000U, "WMI_CONTROL_SVC_WMAC ConnectionFlags == 0x0000");
                    resp[5] = 3U;
                    fw->ConnWmacSeen++;
                }
                MockFwInjectHtc(fw, 0U, 0U, resp, sizeof(resp), NULL, 0U);
            } else if (msgId == UKE_HTC_MSG_SETUP_COMPLETE_EX_ID) {
                UINT8 sr[512];
                UINT32 p = 0U;
                CHECK(nbytes == 20U && ReadLe32(pkt, 12U) == 0U && pkt[16] == 0U,
                      "SETUP_COMPLETE_EX SetupFlags=0 MaxMsgsPerBundledRecv=0");
                fw->SetupCompleteSeen++;

                /* Inject WMI_SERVICE_READY_EVENTID (0x0001) */
                memset(sr, 0, sizeof(sr));
                WriteLe32(sr, p, UKE_WMI_SERVICE_READY_EVENTID); p += 4U;
                /* [0] 132 B fixed_param (0x00200080) */
                WriteLe32(sr, p + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SVC_READY_FIXED, 128U));
                WriteLe32(sr, p + 4U,  0x300E0282U);
                WriteLe32(sr, p + 8U,  0x01000000U);
                WriteLe32(sr, p + 12U, 0x000005D2U);
                WriteLe32(sr, p + 16U, 0x5F414351U);
                WriteLe32(sr, p + 20U, 0x00004C4DU);
                WriteLe32(sr, p + 76U, 3U); /* 3 mem reqs */
                p += 132U;
                /* [1] 60 B HAL_REG_CAPABILITIES (0x00210038) */
                WriteLe32(sr, p + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_HAL_REG_CAP, 56U));
                WriteLe32(sr, p + 24U, 2412U);
                WriteLe32(sr, p + 28U, 2472U);
                WriteLe32(sr, p + 32U, 5180U);
                WriteLe32(sr, p + 36U, 5825U);
                p += 60U;
                /* [2] wmi_service_bitmap[32] (4 bits/dword): wire svc 77 (bm[19] |= 2) & wire svc 117 (bm[29] |= 2) */
                WriteLe32(sr, p, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_UINT32, 128U)); p += 4U;
                WriteLe32(sr, p + (19U * 4U), 0x02U); /* svc 77 -> EXT */
                WriteLe32(sr, p + (29U * 4U), 0x02U); /* svc 117 -> REGDB offload */
                p += 128U;
                /* [3] wlan_host_mem_req[3] (20 B each = 60 B) */
                WriteLe32(sr, p, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 60U)); p += 4U;
                /* req 0: req_id=5 non-contig NUM_UNITS_IS_NUM_PEERS (39 * 4096 = 156 KiB -> 1 chunk) */
                WriteLe32(sr, p + 0U,  UKE_WMITLV_SET_HDR(0x0030U, 16U));
                WriteLe32(sr, p + 4U,  5U);
                WriteLe32(sr, p + 8U,  4096U);
                WriteLe32(sr, p + 12U, UKE_WMI_MEM_INFO_NUM_PEERS);
                WriteLe32(sr, p + 16U, 1U);
                p += 20U;
                /* req 1: req_id=2 CONTIGUOUS (8 * 4096 = 32 KiB -> Pass 0 puts this chunk FIRST!) */
                WriteLe32(sr, p + 0U,  UKE_WMITLV_SET_HDR(0x0030U, 16U));
                WriteLe32(sr, p + 4U,  2U);
                WriteLe32(sr, p + 8U,  4096U);
                WriteLe32(sr, p + 12U, UKE_WMI_MEM_INFO_CONTIGUOUS);
                WriteLe32(sr, p + 16U, 8U);
                p += 20U;
                /* req 2: req_id=7 non-contig 80 * 4096 = 320 KiB -> splits into 2 x 160 KiB chunks (<= 256 KiB) */
                WriteLe32(sr, p + 0U,  UKE_WMITLV_SET_HDR(0x0030U, 16U));
                WriteLe32(sr, p + 4U,  7U);
                WriteLe32(sr, p + 8U,  4096U);
                WriteLe32(sr, p + 12U, 0U);
                WriteLe32(sr, p + 16U, 80U);
                p += 20U;
                /* [4] wmi_service_ext[4] (32 bits/dword): svc 179 (ext[1]|=1<<19) & svc 220 (ext[2]|=1<<28) */
                WriteLe32(sr, p, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_UINT32, 16U)); p += 4U;
                WriteLe32(sr, p + 4U, 1U << 19U); /* svc 179 */
                WriteLe32(sr, p + 8U, 1U << 28U); /* svc 220 -> EXT2 */
                p += 16U;
                MockFwInjectHtc(fw, 2U, 0U, sr, p, NULL, 0U);

                /* Inject WMI_SERVICE_READY_EXT_EVENTID (0x4009) */
                {
                    UINT8 ext[128];
                    UINT32 ep = 0U;
                    memset(ext, 0, sizeof(ext));
                    WriteLe32(ext, ep, UKE_WMI_SERVICE_READY_EXT_EVENTID); ep += 4U;
                    WriteLe32(ext, ep, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SVC_READY_EXT_FIXED, 76U)); ep += 80U;
                    WriteLe32(ext, ep, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SOC_HW_MODE_CAPS, 8U));
                    WriteLe32(ext, ep + 4U, 1U); /* num_hw_modes = 1 */
                    ep += 12U;
                    WriteLe32(ext, ep, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 16U)); ep += 4U;
                    WriteLe32(ext, ep, UKE_WMITLV_SET_HDR(0x0213U, 12U));
                    WriteLe32(ext, ep + 4U, 0U); /* hw_mode_id = 0 */
                    ep += 16U;
                    MockFwInjectHtc(fw, 2U, 0U, ext, ep, NULL, 0U);
                }

                /* Inject WMI_SERVICE_READY_EXT2_EVENTID (0x4022) */
                {
                    UINT8 ext2[84];
                    memset(ext2, 0, sizeof(ext2));
                    WriteLe32(ext2, 0U, UKE_WMI_SERVICE_READY_EXT2_EVENTID);
                    WriteLe32(ext2, 4U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SVC_READY_EXT2_FIXED, 76U));
                    MockFwInjectHtc(fw, 2U, 0U, ext2, sizeof(ext2), NULL, 0U);
                }
            }

            fw->Ce0ConsumedIdx++;
            *src->WbPtrVa = (fw->Ce0ConsumedIdx % ce0->NumEntries) * src->EntrySizeDwords;
        }
    }

    /* Process CE3 (WMI TX) */
    {
        UKE_CE_PIPE *ce3 = &fw->Ce->Pipes[3];
        UKE_SRNG_RING *src = &ce3->PrimaryRing;
        while ((fw->Ce3ConsumedIdx * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
            UINT32 slot = fw->Ce3ConsumedIdx % ce3->NumEntries;
            UINT32 descOff = slot * src->EntrySizeDwords;
            UINT32 nbytes = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
            UINT32 tid = src->RingVa[descOff + 2U];
            const UINT8 *pkt = ce3->BufPoolVa + ((UINT64)slot * (UINT64)ce3->BufStride);
            UINT32 cmdId;
            const UINT8 *body;
            UINT32 bodyLen;

            CHECK(tid == 2U && pkt[0] == 2U && nbytes >= 12U, "CE3 TX targets WMI EP 2");
            CHECK((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U,
                  "HTC NEED_CREDIT_UPDATE (0x01) set when credits <= 1");

            cmdId   = ReadLe32(pkt, 8U) & 0x00FFFFFFU;
            body    = pkt + 12U;
            bodyLen = nbytes - 12U;

            if (cmdId == UKE_WMI_INIT_CMDID) {
                UINT32 expectedLen = 32U + 336U + (4U + 4U * 20U) + 16U + 20U;
                UINT32 cOff = 32U + 336U + 4U;
                UINT32 bOff = cOff + 4U * 20U;
                UINT32 k;
                fw->WmiInitSeen++;
                CHECK(bodyLen == expectedLen, "WMI_INIT exact 5-TLV byte length");
                /* TLV [0] */
                CHECK(ReadLe32(body, 0U) == 0x004A001CU && ReadLe32(body, 28U) == 4U,
                      "WMI_INIT TLV[0] 0x004a001c & 4 host mem chunks");
                /* TLV [1]: wmi_resource_config */
                CHECK(ReadLe32(body, 32U + 0U) == 0x004B014CU &&
                      ReadLe32(body, 32U + 176U) == 0x40000600U &&
                      ReadLe32(body, 32U + 256U) == 0U &&
                      ReadLe32(body, 32U + 276U) == 0x00000022U &&
                      ReadLe32(body, 32U + 280U) == 16U,
                      "WMI_INIT TLV[1] wmi_resource_config exact stock QCA6750 fields");
                /* TLV [2]: Pass 0 contiguous req_id=2 FIRST, then req_id=5, then req_id=7 x2 */
                CHECK(ReadLe32(body, 32U + 336U) == UKE_WMITLV_SET_HDR(0x0012U, 80U), "WMI_INIT TLV[2] array hdr");
                CHECK(ReadLe32(body, cOff + 4U) == 2U && ReadLe32(body, cOff + 12U) == (8U * 4096U),
                      "WMI_INIT chunk[0] is Pass-0 contiguous req_id=2 (32 KiB)");
                CHECK(ReadLe32(body, cOff + 20U + 4U) == 5U && ReadLe32(body, cOff + 20U + 12U) == (39U * 4096U),
                      "WMI_INIT chunk[1] is req_id=5 NUM_PEERS+1 (156 KiB)");
                CHECK(ReadLe32(body, cOff + 40U + 4U) == 7U && ReadLe32(body, cOff + 40U + 12U) == (40U * 4096U),
                      "WMI_INIT chunk[2] is req_id=7 split part 1 (160 KiB <= 256 KiB)");
                CHECK(ReadLe32(body, cOff + 60U + 4U) == 7U && ReadLe32(body, cOff + 60U + 12U) == (40U * 4096U),
                      "WMI_INIT chunk[3] is req_id=7 split part 2 (160 KiB <= 256 KiB)");
                for (k = 0U; k < 4U; ++k) {
                    UINT64 iova = (UINT64)ReadLe32(body, cOff + k * 20U + 8U);
                    UINT64 walkPa = 0ULL;
                    CHECK(ReadLe32(body, cOff + k * 20U) == 0x004C0010U, "chunk elem hdr 0x004c0010");
                    CHECK(iova >= UKE_SMMU_IOVA_DYNAMIC_BASE && iova < UKE_SMMU_IOVA_DMA_END,
                          "chunk IOVA inside [0xB0200000..0xC0000000)");
                    CHECK(UkeSmmuPtWalk(&fw->Smmu->PtPool, iova, &walkPa, NULL) == UKE_SMMU_OK,
                          "chunk IOVA live-mapped in SMMU page table");
                }
                /* TLV [3] & [4]: hw_mode + band_to_mac (pdev_id=0) */
                CHECK(ReadLe32(body, bOff + 0U) == 0x0203000CU &&
                      ReadLe32(body, bOff + 8U) == 0U &&
                      ReadLe32(body, bOff + 12U) == 1U,
                      "WMI_INIT TLV[3] hw_mode_id=0 num_band_to_mac=1");
                CHECK(ReadLe32(body, bOff + 16U) == 0x00120010U &&
                      ReadLe32(body, bOff + 20U) == 0x024B000CU &&
                      ReadLe32(body, bOff + 24U) == 0U &&
                      ReadLe32(body, bOff + 28U) == 2412U &&
                      ReadLe32(body, bOff + 32U) == 5825U,
                      "WMI_INIT TLV[4] band_to_mac pdev_id=0 2412..5825");

                /* Return +1 credit via 0-upper-len credit-only frame */
                MockFwInjectCreditOnly(fw, 2U, 1U);

                /* Inject WMI_READY_EVENTID (0x0002) with MAC AA:BB:CC:11:22:33 & status=0 */
                {
                    UINT8 rdy[84];
                    memset(rdy, 0, sizeof(rdy));
                    WriteLe32(rdy, 0U, UKE_WMI_READY_EVENTID);
                    WriteLe32(rdy, 4U + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_READY_FIXED, 72U));
                    WriteLe32(rdy, 4U + 4U, 0x300E0282U);
                    if (fw->ForceZeroReadyMac == 0U) {
                        rdy[4U + 28U] = 0xAAU; rdy[4U + 29U] = 0xBBU; rdy[4U + 30U] = 0xCCU;
                        rdy[4U + 31U] = 0x11U; rdy[4U + 32U] = 0x22U; rdy[4U + 33U] = 0x33U;
                    }
                    WriteLe32(rdy, 4U + 36U, 0U); /* WMI_FW_STATUS_SUCCESS */
                    MockFwInjectHtc(fw, 2U, 0U, rdy, 80U, NULL, 0U);
                }
                /* Also inject an async regulatory event & a CE7 diag frame */
                {
                    UINT8 regEvt[12];
                    WriteLe32(regEvt, 0U, 0x0003A001U);
                    WriteLe32(regEvt, 4U, 0U);
                    WriteLe32(regEvt, 8U, 0U);
                    MockFwInjectHtc(fw, 2U, 0U, regEvt, sizeof(regEvt), NULL, 0U);
                    MockFwInjectRx(fw->Ce, 7U, &fw->Ce7InjectSlot, regEvt, sizeof(regEvt), 3U);
                }
            } else if (cmdId == UKE_WMI_VDEV_CREATE_CMDID) {
                UINT32 expMacLo = (fw->ForceZeroReadyMac != 0U) ? 0x50670002U : 0x11CCBBAAU;
                UINT32 expMacHi = (fw->ForceZeroReadyMac != 0U) ? 0x00000100U : 0x00003322U;
                fw->WmiVdevCreateSeen++;
                CHECK(bodyLen == 88U, "WMI_VDEV_CREATE exact 88 B TLV body");
                CHECK(ReadLe32(body, 0U) == 0x0056002CU &&
                      ReadLe32(body, 4U) == 0U &&
                      ReadLe32(body, 8U) == UKE_WMI_VDEV_TYPE_STA &&
                      ReadLe32(body, 12U) == 0U &&
                      ReadLe32(body, 16U) == expMacLo &&
                      ReadLe32(body, 20U) == expMacHi &&
                      ReadLe32(body, 24U) == 2U &&
                      ReadLe32(body, 28U) == 0U,
                      "WMI_VDEV_CREATE TLV[0] STA vdev=0 pdev=0 FW/fallback MAC exact");
                CHECK(ReadLe32(body, 48U) == 0x00120020U &&
                      ReadLe32(body, 52U) == 0x019B000CU && ReadLe32(body, 56U) == 0U &&
                      ReadLe32(body, 60U) == 2U && ReadLe32(body, 64U) == 2U &&
                      ReadLe32(body, 68U) == 0x019B000CU && ReadLe32(body, 72U) == 1U &&
                      ReadLe32(body, 76U) == 2U && ReadLe32(body, 80U) == 2U &&
                      ReadLe32(body, 84U) == 0x00120000U,
                      "WMI_VDEV_CREATE TLV[1] 2G/5G NSS=2 & TLV[2] empty exact");
                MockFwInjectCreditOnly(fw, 2U, 1U);
            } else if (cmdId == UKE_WMI_PEER_CREATE_CMDID) {
                UINT32 expMacLo = (fw->ForceZeroReadyMac != 0U) ? 0x50670002U : 0x11CCBBAAU;
                UINT32 expMacHi = (fw->ForceZeroReadyMac != 0U) ? 0x00000100U : 0x00003322U;
                CHECK(bodyLen == 24U &&
                      ReadLe32(body, 0U) == 0x00610010U &&
                      ReadLe32(body, 4U) == 0U &&
                      ReadLe32(body, 8U) == expMacLo &&
                      ReadLe32(body, 12U) == expMacHi &&
                      ReadLe32(body, 16U) == UKE_WMI_PEER_TYPE_SELF &&
                      ReadLe32(body, 20U) == 0x00120000U,
                      "WMI_PEER_CREATE self-peer 24 B exact");
                MockFwInjectCreditOnly(fw, 2U, 1U);
            } else if (cmdId == UKE_WMI_START_SCAN_CMDID) {
                UINT32 numCh = ReadLe32(body, 68U);
                UINT32 afterCh = 172U + 4U + (numCh * 4U);
                UINT8 bcn[160];
                UINT32 bcnLen;
                static const UINT8 kBssidXiaomi[6] = { 0x50U, 0x64U, 0x2BU, 0xAAU, 0xBBU, 0xCCU };
                static const UINT8 kBssidGuest[6]  = { 0x02U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U };
                static const UINT8 kBssidOffice[6] = { 0x66U, 0x77U, 0x88U, 0x99U, 0xAAU, 0xBBU };

                fw->WmiStartScanSeen++;
                CHECK(ReadLe32(body, 0U) == 0x004D00A8U &&
                      ReadLe32(body, 12U) == 0U &&
                      ReadLe32(body, 20U) == 0x000001FFU &&
                      ReadLe32(body, 60U) == UKE_WMI_SCAN_CTRL_ACTIVE_BCAST &&
                      numCh == UKE_WMI_DEFAULT_SCAN_CHAN_COUNT,
                      "WMI_START_SCAN TLV[0] 172 B active broadcast 29 channels");
                CHECK(ReadLe32(body, 172U) == UKE_WMITLV_SET_HDR(0x0010U, numCh * 4U) &&
                      ReadLe32(body, 176U) == 2412U &&
                      ReadLe32(body, 176U + ((numCh - 1U) * 4U)) == 5825U,
                      "WMI_START_SCAN TLV[1] 2412..5825 MHz channel array");
                CHECK(bodyLen == (afterCh + 40U) &&
                      ReadLe32(body, afterCh + 0U)  == 0x00130000U &&
                      ReadLe32(body, afterCh + 4U)  == 0x00130000U &&
                      ReadLe32(body, afterCh + 8U)  == 0x0011000CU &&
                      ReadLe32(body, afterCh + 12U) == 0xFD8C08DDU &&
                      ReadLe32(body, afterCh + 16U) == 0x020901F0U &&
                      (ReadLe32(body, afterCh + 20U) & 0xFFFFU) == 0x0303U &&
                      (ReadLe32(body, afterCh + 20U) >> 16U) == 0U &&
                      ReadLe32(body, afterCh + 24U) == 0x00120000U &&
                      ReadLe32(body, afterCh + 28U) == 0x00110000U &&
                      ReadLe32(body, afterCh + 32U) == 0x00130000U &&
                      ReadLe32(body, afterCh + 36U) == 0x00130000U,
                      "WMI_START_SCAN trailing TLVs [2..8] + QCN IE exact wire order");

                /* 1. SCAN_STARTED with piggybacked +1 HTC credit trailer */
                {
                    UINT8 se[40];
                    UINT8 tr[8] = { UKE_HTC_RECORD_CREDITS, 4U, 0U, 0U, 2U, 1U, 0U, 0U };
                    memset(se, 0, sizeof(se));
                    WriteLe32(se, 0U, UKE_WMI_SCAN_EVENTID);
                    WriteLe32(se, 4U + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SCAN_EVENT, 32U));
                    WriteLe32(se, 4U + 4U,  UKE_WMI_SCAN_EVT_STARTED);
                    WriteLe32(se, 4U + 8U,  0xFFU);
                    WriteLe32(se, 4U + 12U, 2412U);
                    MockFwInjectHtc(fw, 2U, UKE_HTC_FLAG_RECV_TRAILER, se, sizeof(se), tr, (UINT8)sizeof(tr));
                }
                /* 2. Xiaomi_F29F Beacon (WPA2/WPA3, 5180 MHz, -46 dBm) */
                bcnLen = BuildMockBeaconFrame(bcn, 0x80U, kBssidXiaomi, 0x0011U, "Xiaomi_F29F", 1, 1, 0U);
                MockFwInjectMgmtRx(fw, 36U, 50U, 0U, -46, 5180U, bcn, bcnLen);
                /* 3. Duplicate Xiaomi_F29F ProbeResp (stronger -42 dBm -> deduplicate & update RSSI!) */
                bcnLen = BuildMockBeaconFrame(bcn, 0x50U, kBssidXiaomi, 0x0011U, "Xiaomi_F29F", 1, 1, 0U);
                MockFwInjectMgmtRx(fw, 36U, 54U, 0U, -42, 5180U, bcn, bcnLen);
                /* 4. Open 2.4 GHz AP using channel fallback (chan_freq=0 -> ch 6 = 2437) & snr fallback (36-96=-60) */
                bcnLen = BuildMockBeaconFrame(bcn, 0x80U, kBssidGuest, 0x0001U, "GuestWiFi", 0, 0, 6U);
                MockFwInjectMgmtRx(fw, 6U, 36U, 0U, 0, 0U, bcn, bcnLen);
                /* 5. WPA2-PSK 5 GHz AP */
                bcnLen = BuildMockBeaconFrame(bcn, 0x80U, kBssidOffice, 0x0011U, "Office_5G", 1, 0, 0U);
                MockFwInjectMgmtRx(fw, 149U, 40U, 0U, -56, 5745U, bcn, bcnLen);
                /* 6. Decrypt-error frame (status=0x08 -> must be discarded!) */
                bcnLen = BuildMockBeaconFrame(bcn, 0x80U, kBssidOffice, 0x0011U, "CorruptAP", 0, 0, 0U);
                MockFwInjectMgmtRx(fw, 149U, 40U, 0x08U, -50, 5745U, bcn, bcnLen);
                /* 7. SCAN_COMPLETED */
                if (fw->HoldScanCompletion == 0U) {
                    UINT8 se[40];
                    memset(se, 0, sizeof(se));
                    WriteLe32(se, 0U, UKE_WMI_SCAN_EVENTID);
                    WriteLe32(se, 4U + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SCAN_EVENT, 32U));
                    WriteLe32(se, 4U + 4U,  UKE_WMI_SCAN_EVT_COMPLETED);
                    WriteLe32(se, 4U + 8U,  0U);
                    WriteLe32(se, 4U + 12U, 5825U);
                    MockFwInjectHtc(fw, 2U, 0U, se, sizeof(se), NULL, 0U);
                }
            } else if (cmdId == UKE_WMI_SCAN_CHAN_LIST_CMDID) {
                UINT32 numCh = ReadLe32(body, 4U);
                UINT32 flags = ReadLe32(body, 8U);
                UINT32 pdevId = ReadLe32(body, 12U);
                UINT32 expectedLen = 16U + 4U + (numCh * 28U);
                fw->ScanChanListCmdCount++;
                CHECK(ReadLe32(body, 0U) == 0x004F000CU &&
                      numCh > 0U && numCh <= UKE_WMI_SCAN_CHAN_LIST_MAX_PER_CMD &&
                      flags == 0x00000002U &&
                      pdevId == 0U &&
                      bodyLen == expectedLen,
                      "WMI_SCAN_CHAN_LIST TLV[0] 0x004f000c flags=0x2 pdev_id=0");
                CHECK(ReadLe32(body, 16U) == UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, numCh * 28U) &&
                      ReadLe32(body, 20U + 0U) == 0x00500018U &&
                      ReadLe32(body, 20U + 4U) == 2412U &&
                      ReadLe32(body, 20U + 8U) == 2412U &&
                      ReadLe32(body, 20U + 12U) == 0U &&
                      ReadLe32(body, 20U + 16U) == 0x00021801U &&
                      ReadLe32(body, 20U + 20U) == 0x00140000U &&
                      ReadLe32(body, 20U + 24U) == 0x00011400U,
                      "WMI_SCAN_CHAN_LIST ch[0] 2412 MHz exact wmi_channel wire format");
                if (numCh > 17U) {
                    UINT32 off17 = 20U + (17U * 28U);
                    CHECK(ReadLe32(body, off17 + 0U) == 0x00500018U &&
                          ReadLe32(body, off17 + 4U) == 5260U &&
                          ReadLe32(body, off17 + 8U) == 5260U &&
                          ReadLe32(body, off17 + 16U) == 0x00021C80U &&
                          ReadLe32(body, off17 + 20U) == 0x00170000U &&
                          ReadLe32(body, off17 + 24U) == 0x00011700U,
                          "WMI_SCAN_CHAN_LIST ch[17] 5260 MHz DFS exact wmi_channel wire format");
                }
                if ((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U) {
                    MockFwInjectCreditOnly(fw, 2U, 1U);
                }
            } else if (cmdId == UKE_WMI_PDEV_SET_REGDOMAIN_CMDID) {
                fw->WmiRegdomainSeen++;
                CHECK(bodyLen == 224U && ReadLe32(body, 0U) == 0x005100DCU &&
                      ReadLe32(body, 4U) == 0U && ReadLe32(body, 8U) == 0x0074U,
                      "WMI_PDEV_SET_REGDOMAIN 224 B pdev_id=0 CN 0x0074");
                MockFwInjectCreditOnly(fw, 2U, 1U);
            } else if (cmdId == UKE_WMI_PDEV_SET_PARAM_CMDID) {
                UINT32 pid  = ReadLe32(body, 8U);
                UINT32 pval = ReadLe32(body, 12U);
                fw->WmiPdevParamSeen++;
                CHECK(bodyLen == 16U &&
                      ReadLe32(body, 0U) == 0x0052000CU &&
                      ReadLe32(body, 4U) == 0U,
                      "WMI_PDEV_SET_PARAM 16 B TLV 0x0052000C pdev_id=0");
                if (pid == UKE_WMI_PDEV_PARAM_TX_CHAIN_MASK && pval == 3U) {
                    fw->WmiPdevParamMask |= (1U << 0);
                } else if (pid == UKE_WMI_PDEV_PARAM_RX_CHAIN_MASK && pval == 3U) {
                    fw->WmiPdevParamMask |= (1U << 1);
                } else if (pid == UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT2G && pval == 0x3FU) {
                    fw->WmiPdevParamMask |= (1U << 2);
                } else if (pid == UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT5G && pval == 0x3FU) {
                    fw->WmiPdevParamMask |= (1U << 3);
                } else if (pid == UKE_WMI_PDEV_PARAM_ANI_ENABLE && pval == 1U) {
                    fw->WmiPdevParamMask |= (1U << 4);
                } else if (pid == UKE_WMI_PDEV_PARAM_RTS_SIFS_BURST && pval == 1U) {
                    fw->WmiPdevParamMask |= (1U << 5);
                }
                if ((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U) {
                    MockFwInjectCreditOnly(fw, 2U, 1U);
                }
            } else if (cmdId == UKE_WMI_STOP_SCAN_CMDID) {
                fw->WmiStopScanSeen++;
                CHECK(bodyLen == 24U && ReadLe32(body, 0U) == 0x004E0014U && ReadLe32(body, 20U) == 0U,
                      "WMI_STOP_SCAN 24 B pdev_id=0");
                MockFwInjectCreditOnly(fw, 2U, 1U);
            }

            fw->Ce3ConsumedIdx++;
            *src->WbPtrVa = (fw->Ce3ConsumedIdx % ce3->NumEntries) * src->EntrySizeDwords;
        }
    }
}

static UINT64 MockFwGetTimeUs(void *userCtx)
{
    MOCK_FW_LOOPBACK *fw = (MOCK_FW_LOOPBACK *)userCtx;
    MockFwProcessTxRings(fw);
    return fw->TimeUs;
}

static UINT32 MockFwScanQuiescing(void *userCtx)
{
    MOCK_FW_LOOPBACK *fw = (MOCK_FW_LOOPBACK *)userCtx;
    if (fw->ScanQuiesceAtUs == 0ULL || fw->TimeUs < fw->ScanQuiesceAtUs) {
        return 0U;
    }
    return fw->AbortScanTask ? UKE_WMI_CANCEL_TASK : UKE_WMI_CANCEL_POWER;
}

static void MockFwDelayUs(void *userCtx, UINT32 us)
{
    MOCK_FW_LOOPBACK *fw = (MOCK_FW_LOOPBACK *)userCtx;
    MockFwProcessTxRings(fw);
    fw->TimeUs += (UINT64)us;
}

static UINT32 MockFwAllocMapChunk(
    void *userCtx,
    UINT32 reqId,
    UINT32 allocBytes,
    UINT64 *outIova,
    UINT64 *outPa
)
{
    MOCK_FW_LOOPBACK *fw = (MOCK_FW_LOOPBACK *)userCtx;
    UINT64 iova = fw->NextDynIova;
    UINT64 pa   = fw->NextDynPa;
    UINT32 rc;
    (void)reqId;
    rc = UkeSmmuMapDynamicRegion(fw->Smmu, iova, pa, allocBytes, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
    if (rc != UKE_SMMU_OK) {
        return rc;
    }
    fw->NextDynIova += (UINT64)allocBytes;
    fw->NextDynPa   += (UINT64)allocBytes;
    fw->AllocChunkCalls++;
    *outIova = iova;
    *outPa   = pa;
    return 0U;
}

static void TestF3HtcWmiScanLoopback(void)
{
    UINT8 *gr   = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *cb   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pt   = (UINT8 *)calloc(1, UKE_SMMU_PT_POOL_DEFAULT_BYTES);
    UINT8 *bar  = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *pool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
    UKE_SMMU_STATE smmu;
    UKE_CE_STATE ce;
    UKE_HTC_READY_INFO ready;
    UKE_WMI_OPS ops;
    MOCK_FW_LOOPBACK fw;
    UINT32 rc;

    CHECK(gr && cb && pt && bar && pool && wmi, "alloc F3 loopback buffers");

    /* Init SMMU + CE0..3/CE7 */
    WriteLe32(gr, UKE_SMMU_GR0_CR0,  0x002A0406U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR0, 0x4C017E6EU);
    WriteLe32(gr, UKE_SMMU_GR0_IDR1, 0x60000047U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR2, 0x00005111U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR7, 0x00000024U);
    CHECK(UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, UKE_WPSS_SMMU_FULL_SPAN, &smmu) == UKE_SMMU_OK, "SMMU discover");
    CHECK(UkeSmmuProgram(&smmu, cb, 0x1000U, pt, 0x120000000ULL, UKE_SMMU_PT_POOL_DEFAULT_BYTES,
                         0x140000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, UKE_SMMU_MSI_DOORBELL_PA) == UKE_SMMU_OK, "SMMU program");
    CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, pool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK, "CE init");

    /* Exact live Pad 7 Gate F2b HTC_READY parameters */
    memset(&ready, 0, sizeof(ready));
    ready.Valid          = 1U;
    ready.IsExtended     = 1U;
    ready.MessageId      = UKE_HTC_MSG_READY_ID;
    ready.CreditCount    = 2U;
    ready.CreditSize     = 2176U;
    ready.MaxEndpoints   = 7U;
    ready.HtcVersion     = 1U;
    ready.RawPacketBytes = 20U;

    memset(&fw, 0, sizeof(fw));
    fw.Ce          = &ce;
    fw.Smmu        = &smmu;
    fw.NextDynIova = UKE_SMMU_IOVA_DYNAMIC_BASE;
    fw.NextDynPa   = 0x150000000ULL;

    memset(&ops, 0, sizeof(ops));
    ops.GetTimeUs               = MockFwGetTimeUs;
    ops.DelayUs                 = MockFwDelayUs;
    ops.AllocMapHostChunk       = MockFwAllocMapChunk;
    ops.UserCtx                 = &fw;
    ops.ConnectOptionalServices = 1U;

    /* 1. Full WMI boot handshake */
    rc = UkeWmiInit(wmi, &ce, &ready, &ops);
    CHECK(rc == UKE_WMI_OK, "UkeWmiInit full HTC + WMI TLV boot succeeds");
    CHECK(fw.ConnHttSeen == 1U && fw.ConnWmiSeen == 1U && fw.ConnWmacSeen == 1U && fw.SetupCompleteSeen == 1U,
          "HTC connected 0x0300, 0x0100, 0x0107 & sent SETUP_COMPLETE_EX");
    CHECK(wmi->HttEpId == 1U && wmi->WmiEpId == 2U && wmi->WmacEpId == 3U && wmi->WmiMaxMsgSize == 2048U,
          "HTC endpoints recorded");
    CHECK(wmi->ServiceReadyReceived == 1U && wmi->ServiceReadyExtReceived == 1U && wmi->ServiceReadyExt2Received == 1U,
          "SERVICE_READY + EXT (svc 77) + EXT2 (svc 220) received");
    CHECK(wmi->SvcExtRequired == 1U && wmi->SvcExt2Required == 1U &&
          wmi->SvcPtrHiEnabled == 1U && wmi->SvcRegdbOffload == 1U,
          "4-bit/dword (77, 117) & 32-bit/dword (179, 220) service bitmaps decoded");
    CHECK(fw.AllocChunkCalls == 4U && wmi->HostMemChunkCount == 4U &&
          wmi->HostMemTotalBytes == ((8U + 39U + 40U + 40U) * 4096ULL),
          "2-pass contiguous + 256 KiB chunk split allocated & SMMU-mapped");
    CHECK(fw.WmiInitSeen == 1U && wmi->WmiReadyReceived == 1U && wmi->FwReadyStatus == 0U,
          "WMI_INIT -> WMI_READY status=0");
    CHECK(wmi->MacAddr[0] == 0xAAU && wmi->MacAddr[1] == 0xBBU && wmi->MacAddr[2] == 0xCCU &&
          wmi->MacAddr[3] == 0x11U && wmi->MacAddr[4] == 0x22U && wmi->MacAddr[5] == 0x33U,
          "WMI_READY hardware MAC extracted");
    CHECK(wmi->RegChanListEvents == 1U && wmi->RegdomainSent == 0U,
          "offloaded regdb skipped redundant 0x4001 and counted async reg event");
    CHECK(fw.WmiPdevParamSeen == 6U && fw.WmiPdevParamMask == 0x3FU && wmi->PdevParamsSent == 6U,
          "all 6 pre-scan WMI_PDEV_SET_PARAM (0x4003) commands verified (TX/RX chainmask, TXPWR 2G/5G, ANI, SIFS burst)");
    CHECK(fw.ScanChanListCmdCount == 1U && wmi->ScanChanListSent == 1U,
          "WMI_SCAN_CHAN_LIST_CMDID (0x3003) sent before VDEV_CREATE");
    CHECK(wmi->RecentEventCount == 5U && wmi->WmiTxCmdCount == 10U,
          "WmiTxCmdCount=10 (INIT+6*PDEV_PARAM+CHAN_LIST+VDEV+PEER_CREATE) and RecentEventIds recorded");
    CHECK(fw.WmiVdevCreateSeen == 1U && wmi->VdevCreated == 1U, "STA VDEV 0 created");
    CHECK(wmi->HtcCreditReqCount >= 2U && wmi->HtcCreditOnlyRxCount >= 2U &&
          wmi->HtcUnhandledRecordCount >= 2U && wmi->WmiTxCredits == 2U,
          "HTC TX NEED_CREDIT_UPDATE + RX 0-upper-len credit-only + unhandled record skip verified");
    CHECK(wmi->Ce7DrainedCount == 1U, "CE7 diag RX drained cleanly");

    /* 2. Full 29-channel Active Scan & 802.11 Beacon/ProbeResp/RSN parsing */
    rc = UkeWmiRunScan(wmi, NULL, 0U, 0U, 5000U);
    CHECK(rc == UKE_WMI_OK && fw.WmiStartScanSeen == 1U, "UkeWmiRunScan succeeds");
    CHECK(wmi->ScanStarted == 1U && wmi->ScanCompleted == 1U && wmi->ScanCompletedReason == 0U,
          "WMI_SCAN_EVENT STARTED -> COMPLETED reason=0");
    CHECK(wmi->MgmtRxCount == 4U && wmi->MgmtRxDropCount == 1U &&
          wmi->BeaconRxCount == 3U && wmi->ProbeRespRxCount == 1U &&
          wmi->RecentEventCount == 7U,
          "4 valid MGMT_RX parsed, 1 decrypt-error dropped (MgmtRxDropCount=1), and RecentEventIds=7");
    CHECK(wmi->ApCount == 3U, "3 unique APs after deduplicating Xiaomi_F29F Beacon+ProbeResp");
    CHECK(wmi->XiaomiF29fFound == 1U && wmi->XiaomiF29fIndex == 0U, "Xiaomi_F29F discovered at index 0");
    CHECK(strcmp(wmi->Aps[0].Ssid, "Xiaomi_F29F") == 0 &&
          wmi->Aps[0].ChannelFreqMhz == 5180U &&
          wmi->Aps[0].RssiDbm == -42 &&
          wmi->Aps[0].BeaconCount == 2U &&
          wmi->Aps[0].Security == UKE_WIFI_SEC_WPA2_WPA3,
          "Xiaomi_F29F deduplicated: 5180 MHz, max RSSI -42 dBm, BeaconCount=2, WPA2/WPA3");
    CHECK(strcmp(wmi->Aps[1].Ssid, "GuestWiFi") == 0 &&
          wmi->Aps[1].ChannelFreqMhz == 2437U &&
          wmi->Aps[1].RssiDbm == -60 &&
          wmi->Aps[1].Security == UKE_WIFI_SEC_OPEN,
          "GuestWiFi channel & snr-96 fallback + OPEN security verified");
    CHECK(strcmp(wmi->Aps[2].Ssid, "Office_5G") == 0 &&
          wmi->Aps[2].ChannelFreqMhz == 5745U &&
          wmi->Aps[2].Security == UKE_WIFI_SEC_WPA2_PSK,
          "Office_5G 5745 MHz WPA2-PSK verified");
    CHECK(wmi->WmiTxCredits == 2U, "piggybacked HTC credit trailer on SCAN_STARTED restored credits to 2");

    /* 3. Verify explicit WMI_PDEV_SET_REGDOMAIN (0x4001) & WMI_STOP_SCAN (0x3002) wire formats */
    CHECK(UkeWmiSendSetRegdomain(wmi, 0x0074U, 4U, 53U, 0x60U, 0x60U, 4U) == UKE_WMI_OK,
          "UkeWmiSendSetRegdomain succeeds");
    MockFwProcessTxRings(&fw);
    CHECK(fw.WmiRegdomainSeen == 1U && wmi->RegdomainSent == 1U, "0x4001 wire layout verified");

    CHECK(UkeWmiStopScan(wmi, 0U) == UKE_WMI_OK, "UkeWmiStopScan succeeds");
    MockFwProcessTxRings(&fw);
    CHECK(fw.WmiStopScanSeen == 1U && wmi->ScanStopped == 1U, "0x3002 wire layout verified");

    /* Close arrives during a scan whose firmware completion has not arrived.
     * PnP has a 10 s worker budget versus the 15 s scan timeout. */
    fw.HoldScanCompletion = 1U;
    fw.ScanQuiesceAtUs = fw.TimeUs + 25000ULL;
    wmi->Ops.ScanQuiescing = MockFwScanQuiescing;
    rc = UkeWmiRunScan(wmi, NULL, 0U, 0U, UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS);
    CHECK(rc == UKE_WMI_ERR_SCAN_QUIESCED && fw.TimeUs < fw.ScanQuiesceAtUs + 100000ULL,
          "PnP release interrupts an in-flight scan before the worker quiesce deadline");
    CHECK(wmi->ScanActive != 0U && wmi->ScanTimedOut == 0U,
          "F2B teardown retains the active scan ID for its existing STOP_SCAN");
    {
        UINT32 issued = fw.WmiStartScanSeen;
        CHECK(UkeWmiRunScan(wmi, NULL, 0U, 0U, UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS) ==
              UKE_WMI_ERR_SCAN_QUIESCED && fw.WmiStartScanSeen == issued,
              "already quiescing refuses another scan without sending START_SCAN");
    }

    CHECK(UkeWmiStopScan(wmi, 1U) == UKE_WMI_OK, "owner retires the suspended scan");
    MockFwProcessTxRings(&fw);
    fw.AbortScanTask = 1U;
    fw.ScanQuiesceAtUs = fw.TimeUs + 25000ULL;
    {
        UINT32 stopped = fw.WmiStopScanSeen;
        rc = UkeWmiRunScan(wmi, NULL, 0U, 0U, UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS);
        MockFwProcessTxRings(&fw);
        CHECK(rc == UKE_WMI_ERR_SCAN_QUIESCED && !wmi->ScanActive &&
              fw.WmiStopScanSeen == stopped + 1U && wmi->ScanStopped,
              "in-D0 abort stops exactly the current scan without waiting for D0 exit");
    }
    CHECK(UKE_WMI_SCAN_CTRL_PASSIVE == 0x0001002DU && UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS == 15000U,
          "strict passive scan flags 0x0001002D & 15000 ms timeout");

    UkeCeTeardown(&ce);
    UkeSmmuTeardown(&smmu);
    free(gr); free(cb); free(pt); free(bar); free(pool); free(wmi);
}

static void TestF3ZeroReadyMacFallback(void)
{
    UINT8 *gr   = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *cb   = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pt   = (UINT8 *)calloc(1, UKE_SMMU_PT_POOL_DEFAULT_BYTES);
    UINT8 *bar  = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *pool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
    UKE_SMMU_STATE smmu;
    UKE_CE_STATE ce;
    UKE_HTC_READY_INFO ready;
    UKE_WMI_OPS ops;
    MOCK_FW_LOOPBACK fw;
    UINT32 rc;

    CHECK(gr && cb && pt && bar && pool && wmi, "alloc F3 zero-MAC fallback buffers");

    WriteLe32(gr, UKE_SMMU_GR0_CR0,  0x002A0406U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR0, 0x4C017E6EU);
    WriteLe32(gr, UKE_SMMU_GR0_IDR1, 0x60000047U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR2, 0x00005111U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR7, 0x00000024U);
    CHECK(UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, UKE_WPSS_SMMU_FULL_SPAN, &smmu) == UKE_SMMU_OK, "zero-MAC SMMU discover");
    CHECK(UkeSmmuProgram(&smmu, cb, 0x1000U, pt, 0x120000000ULL, UKE_SMMU_PT_POOL_DEFAULT_BYTES,
                         0x140000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, UKE_SMMU_MSI_DOORBELL_PA) == UKE_SMMU_OK, "zero-MAC SMMU program");
    CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, pool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK, "zero-MAC CE init");

    memset(&ready, 0, sizeof(ready));
    ready.Valid        = 1U;
    ready.IsExtended   = 1U;
    ready.MessageId    = UKE_HTC_MSG_READY_ID;
    ready.CreditCount  = 2U;
    ready.CreditSize   = 2176U;
    ready.MaxEndpoints = 7U;
    ready.HtcVersion   = 1U;

    memset(&fw, 0, sizeof(fw));
    fw.Ce                = &ce;
    fw.Smmu              = &smmu;
    fw.NextDynIova       = UKE_SMMU_IOVA_DYNAMIC_BASE;
    fw.NextDynPa         = 0x150000000ULL;
    fw.ForceZeroReadyMac = 1U;

    memset(&ops, 0, sizeof(ops));
    ops.GetTimeUs               = MockFwGetTimeUs;
    ops.DelayUs                 = MockFwDelayUs;
    ops.AllocMapHostChunk       = MockFwAllocMapChunk;
    ops.UserCtx                 = &fw;
    ops.ConnectOptionalServices = 0U; /* WMI_CONTROL_SVC (0x0100) only */

    rc = UkeWmiInit(wmi, &ce, &ready, &ops);
    CHECK(rc == UKE_WMI_OK, "zero-MAC UkeWmiInit succeeds with WMI_CONTROL_SVC only");
    CHECK(fw.ConnHttSeen == 0U && fw.ConnWmacSeen == 0U && fw.ConnWmiSeen == 1U && fw.SetupCompleteSeen == 1U,
          "ConnectOptionalServices=0 connects only WMI_CONTROL_SVC 0x0100");
    CHECK(wmi->MacAddr[0] == 0x02U && wmi->MacAddr[1] == 0x00U && wmi->MacAddr[2] == 0x67U &&
          wmi->MacAddr[3] == 0x50U && wmi->MacAddr[4] == 0x00U && wmi->MacAddr[5] == 0x01U,
          "all-zero WMI_READY MAC synthesizes valid unicast 02:00:67:50:00:01");
    CHECK(fw.WmiVdevCreateSeen == 1U && wmi->VdevCreated == 1U,
          "VDEV_CREATE sends synthesized 02:00:67:50:00:01 MAC cleanly");
    CHECK(fw.ScanChanListCmdCount == 1U && wmi->ScanChanListSent == 1U,
          "zero-MAC UkeWmiInit sent WMI_SCAN_CHAN_LIST_CMDID (0x3003)");

    CHECK(UKE_WMI_SCAN_CTRL_PASSIVE == 0x0001002DU && UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS == 15000U,
          "strict passive scan flags 0x0001002D & 15000 ms timeout");

    UkeCeTeardown(&ce);
    UkeSmmuTeardown(&smmu);
    free(gr); free(cb); free(pt); free(bar); free(pool); free(wmi);
}

/* =========================================================================
 * Gate F3b Unit Tests: 4 MiB DP DMA Pool @ 0xB0400000, UMAC SRNGs,
 * WBM_IDLE_LINK (0x78) Descriptors, CE4/CE1 HTT Handshake (0x00, 0x0B, 0x0C)
 * ========================================================================= */

typedef struct _MOCK_DP_HTT_ENV {
    UKE_CE_STATE   *Ce;
    UKE_SMMU_STATE *Smmu;
    UKE_DP_STATE   *Dp;
    UINT8          *Bar;
    UINT8          *DpPool;
    UINT64          TimeUs;
    UINT32          Ce4ConsumedIdx;
    UINT32          Ce1InjectSlot;
    UINT32          DcCivacCount;
    UINT32          VerReqSeen;
    UINT32          SringB8Seen;
    UINT32          SringB9Seen;
    UINT32          SringBdSeen;
    UINT32          SringBaSeen;
    UINT32          SringBeSeen;
    UINT32          SringBfSeen;
    UINT32          SringBcSeen;
    UINT32          RxRingCfgB9Seen;
    UINT32          RxRingCfgBcSeen;
    UINT32          RxRingCfgBaSeen;
    UINT32          BeforeSetupOrder;
    UINT32          OnWmiReadyOrder;
    UINT32          StageSeq;
    UINT32          PollTickCalls;
    MOCK_FW_LOOPBACK *Fw;
} MOCK_DP_HTT_ENV;

static void MockDpProcessCe4(MOCK_DP_HTT_ENV *env)
{
    UKE_CE_PIPE *ce4 = &env->Ce->Pipes[4];
    UKE_SRNG_RING *src = &ce4->PrimaryRing;

    while ((env->Ce4ConsumedIdx * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
        UINT32 slot = env->Ce4ConsumedIdx % ce4->NumEntries;
        UINT32 descOff = slot * src->EntrySizeDwords;
        UINT32 nbytes = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
        UINT32 tid = src->RingVa[descOff + 2U];
        const UINT8 *pkt = ce4->BufPoolVa + ((UINT64)slot * (UINT64)ce4->BufStride);
        UINT16 payLen;
        const UINT8 *body;
        UINT32 w0;
        UINT8 msgType;

        CHECK(tid == 1U && pkt[0] == 1U && pkt[1] == 0U && nbytes >= 12U,
              "CE4 TX carries valid 8B HTC header on HTT EP 1 with Flags=0");
        payLen = (UINT16)((UINT16)pkt[2] | ((UINT16)pkt[3] << 8U));
        CHECK((UKE_HTC_FRAME_HDR_SIZE + (UINT32)payLen) == nbytes, "CE4 HTC PayloadLen exact");
        body    = pkt + UKE_HTC_FRAME_HDR_SIZE;
        w0      = ReadLe32(body, 0U);
        msgType = (UINT8)(w0 & 0xFFU);

        if (msgType == UKE_HTT_H2T_MSG_TYPE_VERSION_REQ) {
            UINT8 resp[12];
            CHECK(nbytes == 12U && payLen == 4U && w0 == 0x00000000U,
                  "HTT_H2T_VERSION_REQ exact 4B body 0x00000000 (12B on CE4)");
            env->VerReqSeen++;
            /* Inject HTT_T2H_VERSION_CONF (0x00) on CE1: major=3, minor=0x86 (134) */
            memset(resp, 0, sizeof(resp));
            resp[0] = 1U; /* HTT EP */
            resp[1] = 0U;
            WriteLe16(resp, 2U, 4U);
            WriteLe32(resp, 8U, (3U << 16U) | (0x86U << 8U) | UKE_HTT_T2H_MSG_TYPE_VERSION_CONF);
            MockFwInjectRx(env->Ce, 1U, &env->Ce1InjectSlot, resp, sizeof(resp), 1U);
        } else if (msgType == UKE_HTT_H2T_MSG_TYPE_SRING_SETUP) {
            UINT64 ringIova = (UINT64)ReadLe32(body, 4U) | ((UINT64)ReadLe32(body, 8U) << 32U);
            UINT32 w3       = ReadLe32(body, 12U);
            UINT64 hpIova   = (UINT64)ReadLe32(body, 16U) | ((UINT64)ReadLe32(body, 20U) << 32U);
            UINT64 tpIova   = (UINT64)ReadLe32(body, 24U) | ((UINT64)ReadLe32(body, 28U) << 32U);
            UINT32 w11      = ReadLe32(body, 44U);
            UINT32 w12      = ReadLe32(body, 48U);
            UINT32 w13      = ReadLe32(body, 52U);
            UINT64 walkPa   = 0ULL;

            CHECK(nbytes == 64U && payLen == 56U && w12 == 0U && w13 == 0U,
                  "HTT_H2T_SRING_SETUP exact 56B body (64B on CE4) & polling w12/w13==0");
            CHECK(ReadLe32(body, 32U) == 0U && ReadLe32(body, 36U) == 0U && ReadLe32(body, 40U) == 0U,
                  "HTT_H2T_SRING_SETUP polling MSI words 8..10 == 0");
            CHECK(ringIova >= UKE_DP_DMA_POOL_IOVA_BASE &&
                  ringIova < (UKE_DP_DMA_POOL_IOVA_BASE + UKE_DP_DMA_POOL_MIN_SIZE),
                  "LMAC ring base IOVA inside 8 MiB DP pool [0xB0400000..0xB0C00000)");
            CHECK(UkeSmmuPtWalk(&env->Smmu->PtPool, ringIova, &walkPa, NULL) == UKE_SMMU_OK &&
                  UkeSmmuPtWalk(&env->Smmu->PtPool, hpIova, &walkPa, NULL) == UKE_SMMU_OK &&
                  UkeSmmuPtWalk(&env->Smmu->PtPool, tpIova, &walkPa, NULL) == UKE_SMMU_OK,
                  "LMAC ring/HP/TP IOVAs all mapped in SMMU");
            if (w0 == 0x0205000BU) {
                CHECK(env->SringB8Seen == 0U && env->SringB9Seen == 0U && env->SringBdSeen == 0U &&
                      env->SringBcSeen == 0U,
                      "HTT_SRING_SETUP sends 0xB8 FIRST");
                CHECK(w3 == 0x00022000U && w11 == 0U,
                      "0xB8 exact stock w3=0x00022000 (4096x2w, bit25=0) & polling w11=0");
                env->SringB8Seen++;
            } else if (w0 == 0x0100010BU) {
                CHECK(env->SringB8Seen == 1U && env->SringB9Seen == 0U && env->SringBdSeen == 0U &&
                      env->SringBcSeen == 0U,
                      "HTT_SRING_SETUP sends 0xB9 SECOND");
                CHECK(w3 == 0x02020800U && w11 == 0U,
                      "0xB9 exact stock w3=0x02020800 (1024x2w, bit25=1) & polling w11=0");
                env->SringB9Seen++;
            } else if (w0 == 0x0007010BU) {
                CHECK(env->SringB8Seen == 1U && env->SringB9Seen == 1U && env->SringBdSeen == 0U &&
                      env->SringBcSeen == 0U,
                      "HTT_SRING_SETUP sends 0xBD THIRD");
                CHECK(w3 == 0x00082000U && w11 == 0U,
                      "0xBD exact stock w3=0x00082000 (1024x8w) & polling w11=0");
                env->SringBdSeen++;
            } else if (w0 == 0x0101010BU) {
                CHECK(env->SringB8Seen == 1U && env->SringB9Seen == 1U && env->SringBdSeen == 1U &&
                      env->SringBcSeen == 0U,
                      "HTT_SRING_SETUP sends 0xBC FOURTH");
                CHECK(w3 == 0x02020800U && w11 == 0U,
                      "0xBC exact stock w3=0x02020800 (1024x2w, bit25=1) & polling w11=0");
                env->SringBcSeen++;
            } else {
                CHECK(0, "unexpected HTT_H2T_SRING_SETUP Word0");
            }
        } else if (msgType == UKE_HTT_H2T_MSG_TYPE_RX_RING_CFG) {
            UINT32 wIdx;
            UINT32 w1 = ReadLe32(body, 4U);
            CHECK(nbytes == 120U && payLen == 112U, "HTT_H2T_RX_RING_CFG exact 112B body (120B on CE4)");
            if (w0 == 0x0C00010CU) {
                CHECK(ReadLe32(body, 4U)  == 0x00000800U &&
                      ReadLe32(body, 8U)  == 0x00000000U &&
                      ReadLe32(body, 12U) == 0x00000000U &&
                      ReadLe32(body, 16U) == 0x01000000U &&
                      ReadLe32(body, 20U) == 0x00240000U &&
                      ReadLe32(body, 24U) == 0x000000BFU &&
                      ReadLe32(body, 28U) == 0x01000180U &&
                      ReadLe32(body, 32U) == 0x008400E4U &&
                      ReadLe32(body, 36U) == 0x00580000U &&
                      ReadLe32(body, 40U) == 0x00000048U &&
                      ReadLe32(body, 44U) == 0x00000020U,
                      "HTT_H2T_RX_RING_CFG (0xB9) words 0..11 bit-exact QCA6750 0x407F/0xC001 filter & offsets");
                for (wIdx = 12U; wIdx < 28U; ++wIdx) {
                    CHECK(ReadLe32(body, wIdx * 4U) == 0U, "HTT_H2T_RX_RING_CFG (0xB9) words 12..27 == 0");
                }
                env->RxRingCfgB9Seen++;
            } else if (w0 == 0x0001010CU) {
                CHECK(w1 == UKE_DP_RX_MON_STATUS_BUF_SIZE,
                      "HTT_H2T_RX_RING_CFG (0xBC) empty filter w0=0x0001010C & w1=0x580");
                for (wIdx = 2U; wIdx < 28U; ++wIdx) {
                    CHECK(ReadLe32(body, wIdx * 4U) == 0U, "HTT_H2T_RX_RING_CFG (0xBC) words 2..27 == 0");
                }
                env->RxRingCfgBcSeen++;
                {
                    /* Inject one mock non-VERSION_CONF HTT T2H message on CE1 to test HttOtherT2hFirstW0 telemetry */
                    UINT8 t2h[16];
                    memset(t2h, 0, sizeof(t2h));
                    t2h[0] = 1U;
                    WriteLe16(t2h, 2U, 8U);
                    WriteLe32(t2h, 8U, 0x00010218U);
                    MockFwInjectRx(env->Ce, 1U, &env->Ce1InjectSlot, t2h, sizeof(t2h), 1U);
                }
            } else {
                CHECK(0, "unexpected HTT_H2T_RX_RING_CFG Word0");
            }
        } else {
            CHECK(0, "unexpected HTT H2T msg_type on CE4");
        }

        env->Ce4ConsumedIdx++;
        *src->WbPtrVa = (env->Ce4ConsumedIdx % ce4->NumEntries) * src->EntrySizeDwords;
    }
}

static UINT64 MockDpGetTimeUs(void *userCtx)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    MockDpProcessCe4(env);
    return env->TimeUs;
}

static void MockDpDelayUs(void *userCtx, UINT32 us)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    MockDpProcessCe4(env);
    env->TimeUs += (UINT64)us;
}

static void MockDpDcCivac(void *userCtx, void *va, UINT64 length)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    (void)va;
    if (length > 0ULL) {
        env->DcCivacCount++;
    }
}

static UINT32 MockDpHookBeforeSetup(void *userCtx, UKE_WMI_CTX *wmiCtx)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    UKE_DP_OPS dpOps;
    UINT32 rc;

    CHECK(wmiCtx->HttEpId == 1U && wmiCtx->WmiEpId == 2U && wmiCtx->SetupCompleteSent == 0U,
          "BeforeSetupComplete runs AFTER HTC service connect & BEFORE SETUP_COMPLETE_EX");
    env->BeforeSetupOrder = ++env->StageSeq;

    memset(&dpOps, 0, sizeof(dpOps));
    dpOps.GetTimeUs    = MockDpGetTimeUs;
    dpOps.DelayUs      = MockDpDelayUs;
    dpOps.DcCivacRange = MockDpDcCivac;
    dpOps.UserCtx      = env;

    rc = UkeDpInitUmacSrngs(
        env->Dp,
        env->Bar,
        UKE_CE_BAR_MIN_SIZE,
        env->DpPool,
        UKE_DP_DMA_POOL_IOVA_BASE,
        UKE_DP_DMA_POOL_MIN_SIZE,
        &dpOps
    );
    return (rc == UKE_DP_OK) ? UKE_WMI_OK : UKE_WMI_ERR_DP_UMAC_INIT;
}

static UINT32 MockDpHookOnWmiReady(void *userCtx, UKE_WMI_CTX *wmiCtx)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    UINT32 rc;

    CHECK(wmiCtx->WmiReadyReceived == 1U && wmiCtx->FwReadyStatus == 0U && wmiCtx->VdevCreated == 0U,
          "OnWmiReady runs AFTER WMI_READY status==0 & BEFORE VDEV_CREATE");
    env->OnWmiReadyOrder = ++env->StageSeq;

    /* Simulate WMI_INIT wiping REO remap & err-dst remap before post-HTT DP attach */
    WriteLe32(env->Bar, 0x0B8004U, 0U);
    WriteLe32(env->Bar, 0x0B800CU, 0U);
    WriteLe32(env->Bar, 0x0B8010U, 0U);
    WriteLe32(env->Bar, 0x0B8028U, 0U);
    WriteLe32(env->Bar, 0x0B802CU, 0U);

    rc = UkeDpAttachTargetHtt(env->Dp, env->Ce, wmiCtx->HttEpId);
    return (rc == UKE_DP_OK) ? UKE_WMI_OK : UKE_WMI_ERR_DP_HTT_ATTACH;
}

static void MockDpOnPollTick(void *userCtx)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    env->PollTickCalls++;
    if (env->Dp != NULL && env->Dp->HttAttached != 0U) {
        (void)UkeDpPollAndReplenish(env->Dp);
    }
}

static UINT64 MockCombinedGetTimeUs(void *userCtx)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    MockFwProcessTxRings(env->Fw);
    MockDpProcessCe4(env);
    return env->Fw->TimeUs;
}

static void MockCombinedDelayUs(void *userCtx, UINT32 us)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    MockFwProcessTxRings(env->Fw);
    MockDpProcessCe4(env);
    env->Fw->TimeUs += (UINT64)us;
    env->TimeUs = env->Fw->TimeUs;
}

static UINT32 MockCombinedAllocMapChunk(
    void *userCtx,
    UINT32 reqId,
    UINT32 allocBytes,
    UINT64 *outIova,
    UINT64 *outPa
)
{
    MOCK_DP_HTT_ENV *env = (MOCK_DP_HTT_ENV *)userCtx;
    return MockFwAllocMapChunk(env->Fw, reqId, allocBytes, outIova, outPa);
}

static void TestF3bDpUmacAndHtt(void)
{
    UINT8 *gr     = (UINT8 *)calloc(1, 0x2000U);
    UINT8 *cb     = (UINT8 *)calloc(1, 0x1000U);
    UINT8 *pt     = (UINT8 *)calloc(1, UKE_SMMU_PT_POOL_DEFAULT_BYTES);
    UINT8 *bar    = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *cePool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UINT8 *dpPool = (UINT8 *)calloc(1, UKE_DP_DMA_POOL_MIN_SIZE);
    UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
    UKE_DP_STATE *dp = (UKE_DP_STATE *)calloc(1, sizeof(UKE_DP_STATE));
    UKE_SMMU_STATE smmu;
    UKE_CE_STATE ce;
    UKE_HTC_READY_INFO ready;
    UKE_WMI_OPS wmiOps;
    MOCK_FW_LOOPBACK fw;
    MOCK_DP_HTT_ENV env;
    UINT64 outPa = 0ULL;
    UINT64 outDesc = 0ULL;
    UINT32 desc[2];
    UINT32 rc;

    CHECK(gr && cb && pt && bar && cePool && dpPool && wmi && dp, "alloc F3b DP test buffers");

    /* 1. Verify standalone 8-byte HAL_BUFF_ADDR_INFO descriptor encoding */
    UkeDpEncodeBuffAddrInfo(desc, 0x00000012B0412380ULL, 0x10001FU, (UINT8)UKE_DP_RBM_WBM_IDLE_DESC_LIST);
    CHECK(desc[0] == 0xB0412380U &&
          (desc[1] & 0xFFU) == 0x12U &&
          ((desc[1] >> 8U) & 0x7U) == 1U &&
          ((desc[1] >> 11U) & 0x1FFFFFU) == 0x10001FU,
          "8B WBM_IDLE_LINK descriptor bitfields exact (40b IOVA | 3b rbm | 21b cookie)");

    /* 2. Init SMMU + map 8 MiB DP DMA pool at 0xB0400000 and verify PT budget */
    WriteLe32(gr, UKE_SMMU_GR0_CR0,  0x002A0406U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR0, 0x4C017E6EU);
    WriteLe32(gr, UKE_SMMU_GR0_IDR1, 0x60000047U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR2, 0x00005111U);
    WriteLe32(gr, UKE_SMMU_GR0_IDR7, 0x00000024U);
    CHECK(UkeSmmuDiscover(gr, 0x2000U, 0x15000000ULL, UKE_WPSS_SMMU_FULL_SPAN, &smmu) == UKE_SMMU_OK,
          "F3b SMMU discover");
    CHECK(UkeSmmuProgram(&smmu, cb, 0x1000U, pt, 0x120000000ULL, UKE_SMMU_PT_POOL_DEFAULT_BYTES,
                         0x140000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, UKE_SMMU_MSI_DOORBELL_PA) == UKE_SMMU_OK,
          "F3b SMMU program");
    CHECK(UkeSmmuMapDynamicRegion(&smmu, UKE_DP_DMA_POOL_IOVA_BASE, 0x160000000ULL,
                                  UKE_DP_DMA_POOL_MIN_SIZE, UKE_SMMU_PTE_ATTR_NORMAL_WBWA) == UKE_SMMU_OK,
          "8 MiB DP DMA pool mapped at 0xB0400000");
    CHECK(smmu.PtPool.UsedPages == 9U && smmu.PtPool.MappedPages == 2305U,
          "8 MiB DP pool uses only 4 L3 pages (9/64 PT pages, 2305 mapped pages)");
    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xB0400000ULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x160000000ULL && ((outDesc >> 2U) & 7ULL) == 1ULL,
          "DP pool base 0xB0400000 walks to PA 0x160000000 WBWA");
    CHECK(UkeSmmuPtWalk(&smmu.PtPool, 0xB0BFFABCULL, &outPa, &outDesc) == UKE_SMMU_OK &&
          outPa == 0x1607FFABCULL && ((outDesc >> 2U) & 7ULL) == 1ULL,
          "DP pool end 0xB0BFFABC walks to PA 0x1607FFABC WBWA");

    /* 3. Init CE0..CE4 + CE7 */
    CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, cePool, 0xB0000000ULL,
                    UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK,
          "F3b CE0..CE4 + CE7 init");

    /* 4. Integrated Gate F3b boot: HTC(0x0300/0x0100/0x0107) -> UMAC SRNGs -> SETUP_COMPLETE_EX -> WMI_READY -> HTT(0x00/0x0B/0x0C) -> PDEV_SET_PARAM -> CHAN_LIST -> VDEV */
    memset(&ready, 0, sizeof(ready));
    ready.Valid        = 1U;
    ready.IsExtended   = 1U;
    ready.MessageId    = UKE_HTC_MSG_READY_ID;
    ready.CreditCount  = 2U;
    ready.CreditSize   = 2176U;
    ready.MaxEndpoints = 7U;
    ready.HtcVersion   = 1U;

    memset(&fw, 0, sizeof(fw));
    fw.Ce          = &ce;
    fw.Smmu        = &smmu;
    fw.NextDynIova = UKE_SMMU_IOVA_DYNAMIC_BASE;
    fw.NextDynPa   = 0x150000000ULL;

    memset(&env, 0, sizeof(env));
    env.Ce     = &ce;
    env.Smmu   = &smmu;
    env.Dp     = dp;
    env.Bar    = bar;
    env.DpPool = dpPool;
    env.Fw     = &fw;

    memset(&wmiOps, 0, sizeof(wmiOps));
    wmiOps.GetTimeUs               = MockCombinedGetTimeUs;
    wmiOps.DelayUs                 = MockCombinedDelayUs;
    wmiOps.AllocMapHostChunk       = MockCombinedAllocMapChunk;
    wmiOps.BeforeSetupComplete     = MockDpHookBeforeSetup;
    wmiOps.OnWmiReady              = MockDpHookOnWmiReady;
    wmiOps.OnPollTick              = MockDpOnPollTick;
    wmiOps.UserCtx                 = &env;
    wmiOps.ConnectOptionalServices = 1U;
    wmiOps.ConnectHttService       = 1U;

    rc = UkeWmiInit(wmi, &ce, &ready, &wmiOps);
    CHECK(rc == UKE_WMI_OK, "Integrated Gate F3b UkeWmiInit + UMAC SRNG + HTT attach succeeds");
    CHECK(env.BeforeSetupOrder == 1U && env.OnWmiReadyOrder == 2U,
          "UMAC init ran BEFORE SETUP_COMPLETE_EX and HTT attach ran AFTER WMI_READY");

    /* 5. Verify BAR Slot 1 UMAC SRNG register state */
    CHECK(UKE_DP_RX_REFILL_POST_COUNT == 1536U &&
          dp->UmacInitialized == 1U && dp->UmacRingCount == 20U &&
          dp->PoolUsed <= UKE_DP_DMA_POOL_MIN_SIZE && dp->LinkDescCount == UKE_DP_LINK_DESC_COUNT,
          "20 UMAC SRNGs + 4096 link descriptors + 7 LMAC rings fit inside 8 MiB DP pool");
    /* WBM_IDLE_LINK (0x78) special checks: MISC=0x43, NO TP_ADDR writes, HP=8192 */
    CHECK(ReadLe32(bar, 0x0B4874U + UKE_SRNG_REG_ID) == 2U &&
          ReadLe32(bar, 0x0B4874U + UKE_SRNG_REG_MISC) == UKE_DP_SRNG_MISC_WBM_IDLE_ENABLE &&
          ReadLe32(bar, 0x0B4874U + UKE_SRNG_SRC_TP_ADDR_LSB) == 0U &&
          ReadLe32(bar, 0x0B4874U + UKE_SRNG_SRC_TP_ADDR_MSB) == 0U &&
          ReadLe32(bar, 0x0B70B0U + UKE_SRNG_REG1_HP) == (UKE_DP_LINK_DESC_COUNT * 2U),
          "WBM_IDLE_LINK (0x78): ID=2, MISC=0x43, TP_ADDR untouched, HP=8192");
    /* Verify first & last WBM_IDLE_LINK 8B descriptors */
    {
        const UKE_DP_UMAC_RING *wbm = &dp->UmacRings[0];
        UINT32 lastIdx = UKE_DP_LINK_DESC_COUNT - 1U;
        UINT32 expLastCookie = ((UKE_DP_LINK_DESC_ID_START + (lastIdx / 32U)) << 5U) | (lastIdx % 32U);
        CHECK(wbm->RingVa[0] == (UINT32)(dp->LinkDescPoolIova & 0xFFFFFFFFULL) &&
              ((wbm->RingVa[1] >> 8U) & 0x7U) == UKE_DP_RBM_WBM_IDLE_DESC_LIST &&
              ((wbm->RingVa[1] >> 11U) & 0x1FFFFFU) == (UKE_DP_LINK_DESC_ID_START << 5U),
              "WBM_IDLE_LINK desc[0] exact IOVA/rbm=1/cookie");
        CHECK(wbm->RingVa[lastIdx * 2U] == (UINT32)((dp->LinkDescPoolIova + (UINT64)lastIdx * 128ULL) & 0xFFFFFFFFULL) &&
              ((wbm->RingVa[lastIdx * 2U + 1U] >> 8U) & 0x7U) == UKE_DP_RBM_WBM_IDLE_DESC_LIST &&
              ((wbm->RingVa[lastIdx * 2U + 1U] >> 11U) & 0x1FFFFFU) == expLastCookie,
              "WBM_IDLE_LINK desc[4095] exact 128B stride, rbm=1, bank/idx cookie");
    }
    /* Verify SW2WBM_RELEASE, WBM2SW_RELEASE[0..3], REO_DST[0], REO_CMD, REO_STATUS, TCL_DATA[0], TCL_STATUS */
    CHECK(ReadLe32(bar, 0x0B41ECU + UKE_SRNG_REG_MISC) == UKE_SRNG_MISC_SRC_ENABLE &&
          ReadLe32(bar, 0x0B41ECU + UKE_SRNG_REG_ID) == 8U &&
          ReadLe32(bar, 0x0B41ECU + UKE_SRNG_SRC_TP_ADDR_LSB) != 0U,
          "SW2WBM_RELEASE (0x79) enabled with MISC=0x42, ID=8, TP_ADDR set");
    CHECK(ReadLe32(bar, 0x0B4924U + UKE_SRNG_REG_ID) == 0x8008U &&
          ReadLe32(bar, 0x0B4A2CU + UKE_SRNG_REG_ID) == 0x8308U &&
          ReadLe32(bar, 0x0B4A2CU + UKE_SRNG_REG_MISC) == UKE_SRNG_MISC_DST_ENABLE,
          "WBM2SW_RELEASE[0..3] (0x80..0x83) ID=0x8008..0x8308 & MISC=0x40");
    CHECK(ReadLe32(bar, 0x0B81ECU + UKE_SRNG_REG_ID) == 0x0110U &&
          ReadLe32(bar, 0x0B81ECU + UKE_SRNG_DST_INT_SETUP) == 16U &&
          ReadLe32(bar, 0x0B80E4U + UKE_SRNG_REG_ID) == 10U &&
          ReadLe32(bar, 0x0B8504U + UKE_SRNG_REG_ID) == 0x151AU &&
          ReadLe32(bar, 0x0C4694U + UKE_SRNG_REG_ID) == 8U &&
          ReadLe32(bar, 0x0C48A4U + UKE_SRNG_REG_ID) == 0x2909U,
          "REO_DST[0] (ID+DST_INT_SETUP=16), REO_CMD, REO_STATUS, TCL_DATA[0], TCL_STATUS exact");
    /* Verify REO_CMD 1-based cmd_number & TCL_DATA 0x7288 pre-init */
    {
        UINT32 rIdx;
        int checkedReoCmd = 0;
        int checkedTclData = 0;
        for (rIdx = 0U; rIdx < dp->UmacRingCount; ++rIdx) {
            if (dp->UmacRings[rIdx].RingId == UKE_DP_RING_ID_REO_CMD) {
                const UINT8 *p = (const UINT8 *)dp->UmacRings[rIdx].RingVa;
                CHECK(p[4] == 1U && p[5] == 0U && p[127U * 40U + 4U] == 128U && p[127U * 40U + 5U] == 0U,
                      "REO_CMD pre-initialized cmd_number 1..128");
                checkedReoCmd = 1;
            } else if (dp->UmacRings[rIdx].RingId == UKE_DP_RING_ID_TCL_DATA_BASE) {
                CHECK(dp->UmacRings[rIdx].RingVa[0] == UKE_DP_TCL_DATA_CMD_TLV_HDR &&
                      dp->UmacRings[rIdx].RingVa[511U * 8U] == UKE_DP_TCL_DATA_CMD_TLV_HDR,
                      "TCL_DATA[0] pre-initialized 0x00007288 TLV header");
                checkedTclData = 1;
            }
        }
        CHECK(checkedReoCmd == 1 && checkedTclData == 1, "verified REO_CMD & TCL_DATA pre-init");
    }
    /* Verify REO global, remap, err_dst_remap (post-HTT restore!), & WBM_IDLE_LINK survival */
    CHECK(ReadLe32(bar, 0x0B8000U) == 0x0000000CU &&
          (ReadLe32(bar, 0x0B85D8U) & 0x001E0000U) == 0U &&
          ReadLe32(bar, 0x0B8564U) == 0x000186A0U &&
          ReadLe32(bar, 0x0B8568U) == 0x000186A0U &&
          ReadLe32(bar, 0x0B856CU) == 0x000186A0U &&
          ReadLe32(bar, 0x0B8570U) == 0x00009C40U &&
          ReadLe32(bar, 0x0B8004U) == 0x66523211U &&
          ReadLe32(bar, 0x0B800CU) == 0x43214321U &&
          ReadLe32(bar, 0x0B8010U) == 0x43214321U &&
          ReadLe32(bar, 0x0B8028U) == 0x00055555U &&
          ReadLe32(bar, 0x0B802CU) == 0x05555550U &&
          dp->ReoIx0Readback == 0x66523211U &&
          dp->ReoIx2Readback == 0x43214321U &&
          dp->ReoErrIx0Readback == 0x00055555U &&
          dp->ReoErrIx1Readback == 0x05555550U &&
          dp->PostHttWbmIdleMisc == UKE_DP_SRNG_MISC_WBM_IDLE_ENABLE &&
          dp->PostHttWbmIdleHpTp == ((UKE_DP_LINK_DESC_COUNT * 2U) << 16U),
          "REO global, remap, err_dst_remap (0x0B8028/2C), & post-HTT WBM_IDLE_LINK exact");

    /* 6. Verify HTT Version, SRING_SETUP (4 non-full-mon LMAC rings), RX_RING_CFG (0xB9/0xBC), & RXDMA descriptors */
    CHECK(dp->HttAttached == 1U && dp->HttVersionConfRx == 1U &&
          dp->HttVerMajor == 3U && dp->HttVerMinor == 0x86U &&
          dp->HttSringSetupCount == 4U && dp->HttRxRingCfgSent == 2U &&
          dp->HttOtherT2hCount == 1U && dp->HttOtherT2hFirstW0 == 0x00010218U,
          "HTT VERSION_CONF (3.134), 4x SRING_SETUP, 2x RX_RING_CFG, & CE1 T2H W0 verified");
    CHECK(env.VerReqSeen == 1U && env.SringB8Seen == 1U && env.SringB9Seen == 1U &&
          env.SringBdSeen == 1U && env.SringBcSeen == 1U &&
          env.SringBaSeen == 0U && env.SringBeSeen == 0U && env.SringBfSeen == 0U &&
          env.RxRingCfgB9Seen == 1U && env.RxRingCfgBcSeen == 1U && env.RxRingCfgBaSeen == 0U &&
          ce.Ce4TxCount == 7U && ce.Ce1RxCount == 2U,
          "CE4 sent all 7 HTT H2T messages in exact stock order and CE1 received VERSION_CONF + T2H");
    CHECK(*dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].HpAddrVa == (UKE_DP_RX_REFILL_POST_COUNT * 2U) &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].TpAddrVa == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9].HpAddrVa == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9].TpAddrVa == 0U &&
          dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9].PostedCount == 0U &&
          dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9].BufPoolVa == NULL &&
          ((dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].RingVa[1] >> 8U) & 0x7U) == UKE_DP_RBM_SW1_BM &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC].HpAddrVa == (UKE_DP_RX_MON_STATUS_POST_COUNT * 2U) &&
          ((dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC].RingVa[1] >> 8U) & 0x7U) == UKE_DP_RX_MON_RBM_QCA6750 &&
          (dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC].RingVa[2] -
           dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC].RingVa[0]) == UKE_DP_RX_MON_STATUS_BUF_STRIDE &&
          dp->LmacRings[UKE_DP_LMAC_IDX_MON_BUF_0XBA].RingVa == NULL &&
          dp->LmacRings[UKE_DP_LMAC_IDX_MON_DST_0XBE].RingVa == NULL &&
          dp->LmacRings[UKE_DP_LMAC_IDX_MON_DESC_0XBF].RingVa == NULL &&
          env.DcCivacCount >= 22U,
          "0xB8 (1536 bufs rbm=4), 0xBC (512 status bufs rbm=6 stride 0x600), 0xB9 empty, 0xBA/0xBE/0xBF unallocated");

    /* 6b. Verify UkeDpPollAndReplenish (REO_DST + 0xBD + WBM2SW[3]/[1] + 0xB8/0xBC recycle) */
    {
        UKE_DP_UMAC_RING *reo0   = NULL;
        UKE_DP_UMAC_RING *sw2wbm = NULL;
        UKE_DP_UMAC_RING *wbm1   = NULL;
        UKE_DP_UMAC_RING *wbm3   = NULL;
        UKE_DP_LMAC_RING *b8     = &dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8];
        UKE_DP_LMAC_RING *b9     = &dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9];
        UKE_DP_LMAC_RING *bd     = &dp->LmacRings[UKE_DP_LMAC_IDX_ERR_DST_0XBD];
        UKE_DP_LMAC_RING *bc     = &dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC];
        UKE_DP_RING_DIAG ringDiag;
        UINT32 linkDescEncode[2];
        UINT32 bufDescEncode[2];
        UINT32 idx;
        UINT32 reo0SlotIdx = 0U;
        UINT32 drained;
        UINT32 ticksBefore;

        for (idx = 0U; idx < dp->UmacRingCount; ++idx) {
            if (dp->UmacRings[idx].RingId == UKE_DP_RING_ID_REO_DST_BASE) {
                reo0 = &dp->UmacRings[idx];
                reo0SlotIdx = idx;
            } else if (dp->UmacRings[idx].RingId == UKE_DP_RING_ID_SW2WBM_RELEASE) {
                sw2wbm = &dp->UmacRings[idx];
            } else if (dp->UmacRings[idx].RingId == (UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 1U)) {
                wbm1 = &dp->UmacRings[idx];
            } else if (dp->UmacRings[idx].RingId == (UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 3U)) {
                wbm3 = &dp->UmacRings[idx];
            }
        }
        CHECK(reo0 != NULL && sw2wbm != NULL && wbm1 != NULL && wbm3 != NULL,
              "located REO_DST[0], SW2WBM, WBM2SW[1], WBM2SW[3]");

        /* Test A: REO_DST[0] carries 128 B LinkDesc[0] pointing to RX bufs #0 & #1 */
        UkeDpEncodeBuffAddrInfo(bufDescEncode, b8->BufPoolIova + (0ULL * UKE_DP_RX_BUF_SIZE),
                                0x0001U, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750);
        WriteLe32(dp->LinkDescPoolVa, 0x20U, bufDescEncode[0]);
        WriteLe32(dp->LinkDescPoolVa, 0x24U, bufDescEncode[1]);
        UkeDpEncodeBuffAddrInfo(bufDescEncode, b8->BufPoolIova + (1ULL * UKE_DP_RX_BUF_SIZE),
                                0x0002U, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750);
        WriteLe32(dp->LinkDescPoolVa, 0x30U, bufDescEncode[0]);
        WriteLe32(dp->LinkDescPoolVa, 0x34U, bufDescEncode[1]);

        UkeDpEncodeBuffAddrInfo(linkDescEncode, dp->LinkDescPoolIova,
                                (UKE_DP_LINK_DESC_ID_START << 5U), (UINT8)UKE_DP_RBM_WBM_IDLE_DESC_LIST);
        reo0->RingVa[0] = linkDescEncode[0];
        reo0->RingVa[1] = linkDescEncode[1];
        *reo0->WbPtrVa  = 16U;

        drained = UkeDpPollAndReplenish(dp);
        CHECK(drained == 1U &&
              ReadLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_TP) == 16U &&
              dp->ReoDrainedCount == 1U &&
              sw2wbm->RingVa[0] == linkDescEncode[0] &&
              sw2wbm->RingVa[1] == linkDescEncode[1] &&
              sw2wbm->RingVa[2] == UKE_DP_SW2WBM_REL_LINK_DESC_W2 &&
              ReadLe32(bar, sw2wbm->Reg1BarOff + UKE_SRNG_REG1_HP) == 8U &&
              dp->LinkDescReturnedCount == 1U &&
              *b8->HpAddrVa == ((UKE_DP_RX_REFILL_POST_COUNT + 2U) * 2U) &&
              ((b8->RingVa[UKE_DP_RX_REFILL_POST_COUNT * 2U + 1U] >> 8U) & 0x7U) == UKE_DP_RBM_SW1_BM &&
              dp->RxBufRecycledCount == 2U,
              "REO_DST[0] drains LinkDesc[0] -> returns via SW2WBM & recycles 2 RX bufs to 0xB8");

        /* Test B: RXDMA_ERR_DST (0xBD) carries direct RX buf #2 */
        UkeDpEncodeBuffAddrInfo(bufDescEncode, b8->BufPoolIova + (2ULL * UKE_DP_RX_BUF_SIZE),
                                0x0003U, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750);
        bd->RingVa[0] = bufDescEncode[0];
        bd->RingVa[1] = bufDescEncode[1];
        *bd->HpAddrVa = 8U;

        drained = UkeDpPollAndReplenish(dp);
        CHECK(drained == 1U &&
              *bd->TpAddrVa == 8U &&
              dp->ErrDstDrainedCount == 1U &&
              dp->RxBufRecycledCount == 3U &&
              *b8->HpAddrVa == ((UKE_DP_RX_REFILL_POST_COUNT + 3U) * 2U),
              "RXDMA_ERR_DST (0xBD) drains 1 entry -> advances 0xBD TP & recycles RX buf to 0xB8");

        /* Test C: WBM2SW_RELEASE[3] (0x83) carries direct RX buf #3 via WbPtrVa */
        UkeDpEncodeBuffAddrInfo(bufDescEncode, b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE),
                                0x0004U, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750);
        wbm3->RingVa[0] = bufDescEncode[0];
        wbm3->RingVa[1] = bufDescEncode[1];
        *wbm3->WbPtrVa  = 8U;

        drained = UkeDpPollAndReplenish(dp);
        CHECK(drained == 1U &&
              ReadLe32(bar, wbm3->Reg1BarOff + UKE_SRNG_REG1_TP) == 8U &&
              dp->WbmRelDrainedCount == 1U &&
              dp->RxBufRecycledCount == 4U &&
              *b8->HpAddrVa == ((UKE_DP_RX_REFILL_POST_COUNT + 4U) * 2U),
              "WBM2SW_RELEASE[3] (0x83) drains 1 entry -> advances TP & recycles RX buf to 0xB8");

        /* Test C2: WBM2SW_RELEASE[1] (0x81) carries direct RX buf #4 with WbPtrVa lagging at 0 -> throttled MMIO REG1_HP fallback */
        UkeDpEncodeBuffAddrInfo(bufDescEncode, b8->BufPoolIova + (4ULL * UKE_DP_RX_BUF_SIZE),
                                0x0005U, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750);
        wbm1->RingVa[0] = bufDescEncode[0];
        wbm1->RingVa[1] = bufDescEncode[1];
        *wbm1->WbPtrVa  = 0U;
        WriteLe32(bar, wbm1->Reg1BarOff + UKE_SRNG_REG1_HP, 8U);

        dp->PollCallCount = 32U; /* ++PollCallCount == 33 (& 0x1F == 1) triggers throttled MMIO fallback & UMAC sampling */
        drained = UkeDpPollAndReplenish(dp);
        CHECK(drained == 1U &&
              ReadLe32(bar, wbm1->Reg1BarOff + UKE_SRNG_REG1_TP) == 8U &&
              dp->WbmRelDrainedCount == 2U &&
              dp->RxBufRecycledCount == 5U &&
              *b8->HpAddrVa == ((UKE_DP_RX_REFILL_POST_COUNT + 5U) * 2U),
              "WBM2SW_RELEASE[1] (0x81) MMIO REG1_HP fallback drains 1 entry & recycles RX buf to 0xB8");

        /* Test C3: RXDMA_ERR_DST (0xBD) carries a 0xBC monitor status buffer */
        UkeDpEncodeBuffAddrInfo(bufDescEncode, bc->BufPoolIova + (0ULL * UKE_DP_RX_MON_STATUS_BUF_STRIDE),
                                0x20001U, (UINT8)UKE_DP_RX_MON_RBM_QCA6750);
        bd->RingVa[8] = bufDescEncode[0];
        bd->RingVa[9] = bufDescEncode[1];
        *bd->HpAddrVa = 16U;

        drained = UkeDpPollAndReplenish(dp);
        CHECK(drained == 1U &&
              *bd->TpAddrVa == 16U &&
              dp->ErrDstDrainedCount == 2U &&
              dp->RxBufRecycledCount == 6U &&
              *bc->HpAddrVa == ((UKE_DP_RX_MON_STATUS_POST_COUNT + 1U) * 2U) &&
              ((bc->RingVa[UKE_DP_RX_MON_STATUS_POST_COUNT * 2U + 1U] >> 8U) & 0x7U) == UKE_DP_RX_MON_RBM_QCA6750,
              "RXDMA_ERR_DST (0xBD) drains 1 status entry -> advances 0xBD TP & recycles 0xBC buffer with rbm=6");

        /* Test D: UkeDpReadRingDiag + UmacNonZeroDstMask + post-WDOG 0xFFFFFFFF & 0xCCE5CCE5 fallback + UkeWmiRunScan tick */
        *b8->TpAddrVa = 200U;
        *b9->HpAddrVa = 128U;
        *b9->TpAddrVa = 64U;
        UkeDpReadRingDiag(dp, &ringDiag);
        CHECK(ringDiag.ReoDrainedCount == 1U &&
              ringDiag.WbmRelDrainedCount == 2U &&
              ringDiag.ErrDstDrainedCount == 2U &&
              ringDiag.MonDstDrainedCount == 0U &&
              ringDiag.LinkDescReturnedCount == 1U &&
              ringDiag.RxBufRecycledCount == 6U &&
              ringDiag.HttOtherT2hCount == 1U &&
              ringDiag.HttOtherT2hFirstW0 == 0x00010218U &&
              ringDiag.HttOtherT2hLastW0 == 0x00010218U &&
              ringDiag.UmacNonZeroDstMask != 0U &&
              ringDiag.B8HpTp == ((((UKE_DP_RX_REFILL_POST_COUNT + 5U) * 2U) << 16U) | 200U) &&
              ringDiag.B9HpTp == ((128U << 16U) | 64U) &&
              ringDiag.BdHpTp == ((16U << 16U) | 16U) &&
              ringDiag.BaHpTp == 0U &&
              ringDiag.BcHpTp == (((UKE_DP_RX_MON_STATUS_POST_COUNT + 1U) * 2U) << 16U) &&
              ringDiag.BeHpTp == 0U &&
              ringDiag.BfHpTp == 0U &&
              ringDiag.WbmIdleHpTp == ((UKE_DP_LINK_DESC_COUNT * 2U) << 16U) &&
              ringDiag.Reo0HpTp == 16U &&
              ringDiag.Wbm1HpTp == ((8U << 16U) | 8U) &&
              ringDiag.Wbm3HpTp == 8U &&
              ringDiag.ReoIx0Readback == 0x66523211U &&
              ringDiag.ReoIx2Readback == 0x43214321U &&
              ringDiag.ReoErrIx0Readback == 0x00055555U &&
              ringDiag.ReoErrIx1Readback == 0x05555550U &&
              ringDiag.PostHttWbmIdleMisc == UKE_DP_SRNG_MISC_WBM_IDLE_ENABLE &&
              ringDiag.PostHttWbmIdleHpTp == ((UKE_DP_LINK_DESC_COUNT * 2U) << 16U),
              "UkeDpReadRingDiag packs live HP/TP (4 active LMAC rings), UmacNzDstMask, T2H W0 & post-HTT telemetry");

        {
            const UKE_DP_UMAC_RING *wbmIdle = NULL;
            UINT32 savedWbmIdleHp;
            UINT32 savedReo0Hp;
            UINT32 savedReo0Tp;
            for (idx = 0U; idx < dp->UmacRingCount; ++idx) {
                if (dp->UmacRings[idx].RingId == UKE_DP_RING_ID_WBM_IDLE_LINK) {
                    wbmIdle = &dp->UmacRings[idx];
                    break;
                }
            }
            CHECK(wbmIdle != NULL, "located WBM_IDLE_LINK for 0xFFFFFFFF / 0xCCE5CCE5 fallback test");
            savedWbmIdleHp = ReadLe32(bar, wbmIdle->Reg1BarOff + UKE_SRNG_REG1_HP);
            savedReo0Hp    = ReadLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_HP);
            savedReo0Tp    = ReadLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_TP);
            WriteLe32(bar, wbmIdle->Reg1BarOff + UKE_SRNG_REG1_HP, 0xFFFFFFFFU);
            WriteLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_HP, 0xFFFFFFFFU);
            UkeDpReadRingDiag(dp, &ringDiag);
            CHECK(ringDiag.WbmIdleHpTp == ((UKE_DP_LINK_DESC_COUNT * 2U) << 16U) &&
                  ringDiag.Reo0HpTp == 16U,
                  "UkeDpReadRingDiag falls back to LastLive* when BAR MMIO returns 0xFFFFFFFF");

            /* Verify 0xCCE5CCE5 in BAR Slot 1 REO_DST[0] HP/TP does NOT overwrite LastLiveReo0HpTp or set UmacNonZeroDstMask */
            WriteLe32(bar, wbmIdle->Reg1BarOff + UKE_SRNG_REG1_HP, 0xCCE5CCE5U);
            WriteLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_HP, 0xCCE5CCE5U);
            WriteLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_TP, 0xCCE5CCE5U);
            dp->PollCallCount = 64U; /* next poll == 65 triggers UkeDpSampleLiveUmacRegs */
            (void)UkeDpPollAndReplenish(dp);
            UkeDpReadRingDiag(dp, &ringDiag);
            CHECK(ringDiag.WbmIdleHpTp == ((UKE_DP_LINK_DESC_COUNT * 2U) << 16U) &&
                  ringDiag.Reo0HpTp == 16U &&
                  dp->LastLiveReo0HpTp == 16U &&
                  (ringDiag.UmacNonZeroDstMask & (1U << reo0SlotIdx)) == 0U,
                  "0xCCE5CCE5 in REO_DST[0]/WBM_IDLE does not overwrite LastLive* or set UmacNonZeroDstMask");

            WriteLe32(bar, wbmIdle->Reg1BarOff + UKE_SRNG_REG1_HP, savedWbmIdleHp);
            WriteLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_HP, savedReo0Hp);
            WriteLe32(bar, reo0->Reg1BarOff + UKE_SRNG_REG1_TP, savedReo0Tp);
        }

        ticksBefore = env.PollTickCalls;
        rc = UkeWmiRunScan(wmi, NULL, 0U, 0U, 5000U);
        CHECK(rc == UKE_WMI_OK && env.PollTickCalls > ticksBefore,
              "UkeWmiRunScan invokes OnPollTick during scan");
    }

    /* 7. Clean teardown BEFORE UkeCeTeardown */
    UkeDpTeardown(dp);
    CHECK(dp->UmacInitialized == 0U && dp->HttAttached == 0U &&
          (ReadLe32(bar, 0x0B4874U + UKE_SRNG_REG_MISC) & (UKE_SRNG_MISC_RING_ENABLE | 1U)) == 0U &&
          ReadLe32(bar, 0x0B70B0U + UKE_SRNG_REG1_HP) == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].HpAddrVa == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_MAC_BUF_0XB9].HpAddrVa == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_ERR_DST_0XBD].TpAddrVa == 0U &&
          *dp->LmacRings[UKE_DP_LMAC_IDX_MON_STATUS_0XBC].HpAddrVa == 0U,
          "UkeDpTeardown cleanly stops/zeroes UMAC SRNGs and active LMAC shadows");

    UkeCeTeardown(&ce);
    UkeSmmuTeardown(&smmu);
    free(gr); free(cb); free(pt); free(bar); free(cePool); free(dpPool); free(wmi); free(dp);
}

static void TestF3DbglogCfgAndCapture(void)
{
    UINT8 *bar      = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *pool     = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UINT8 *pktBuf   = (UINT8 *)calloc(1, 2048U);
    UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
    UKE_CE_STATE ce;
    UINT8 cmdBody[UKE_WMI_DBGLOG_CFG_BODY_BYTES];
    const UINT32 modArgs[2] = { UKE_WMI_DBGLOG_DEFAULT_MOD_LO, UKE_WMI_DBGLOG_DEFAULT_MOD_HI };
    UINT32 tooManyArgs[UKE_WMI_DBGLOG_MAX_ARGS + 1U];
    UINT32 ce2InjectSlot = 0U;
    UINT32 ce7InjectSlot = 0U;
    UKE_CE_PIPE *ce3;
    UKE_SRNG_RING *src3;
    UINT32 slot;
    UINT32 rc;

    CHECK(bar && pool && pktBuf && wmi, "alloc dbglog test buffers");
    memset(tooManyArgs, 0, sizeof(tooManyArgs));

    /* 1. Reject invalid UkeWmiBuildDbglogCfgCmd arguments */
    CHECK(UkeWmiBuildDbglogCfgCmd(NULL, 80U, 1U, 1U, NULL, 0U) == 0U, "reject NULL outBuf");
    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, 79U, 1U, 1U, NULL, 0U) == 0U, "reject short outBuf < 80B");
    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, 80U, 5U, 0U, tooManyArgs, UKE_WMI_DBGLOG_MAX_ARGS + 1U) == 0U,
          "reject numArgs > 16");
    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, 80U, 5U, 0U, NULL, 2U) == 0U, "reject NULL args with numArgs > 0");

    /* 2. Verify exact 80-byte wire layout for params 4, 5, and 1 */
    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, sizeof(cmdBody), UKE_WMI_DBGLOG_PARAM_VDEV_ENABLE_BITMAP, 0xFFFFU, NULL, 0U) == 80U,
          "build param=4 VDEV_ENABLE_BITMAP returns 80B");
    CHECK(ReadLe32(cmdBody, 0U) == 0x00BE0008U &&
          ReadLe32(cmdBody, 4U) == 4U &&
          ReadLe32(cmdBody, 8U) == 0x0000FFFFU &&
          ReadLe32(cmdBody, 12U) == 0x00100040U,
          "param=4 TLV headers and fixed values exact");
    for (slot = 0U; slot < UKE_WMI_DBGLOG_MAX_ARGS; ++slot) {
        CHECK(ReadLe32(cmdBody, 16U + (slot * 4U)) == 0U, "param=4 trailing args zero-padded");
    }

    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, sizeof(cmdBody), UKE_WMI_DBGLOG_PARAM_MOD_ENABLE_BITMAP, 0U, modArgs, 2U) == 80U,
          "build param=5 MOD_ENABLE_BITMAP returns 80B");
    CHECK(ReadLe32(cmdBody, 0U) == 0x00BE0008U &&
          ReadLe32(cmdBody, 4U) == 5U &&
          ReadLe32(cmdBody, 8U) == 0U &&
          ReadLe32(cmdBody, 12U) == 0x00100040U &&
          ReadLe32(cmdBody, 16U) == UKE_WMI_DBGLOG_DEFAULT_MOD_LO &&
          ReadLe32(cmdBody, 20U) == UKE_WMI_DBGLOG_DEFAULT_MOD_HI,
          "param=5 TLV headers and mod bitmap args[0..1] exact");
    for (slot = 2U; slot < UKE_WMI_DBGLOG_MAX_ARGS; ++slot) {
        CHECK(ReadLe32(cmdBody, 16U + (slot * 4U)) == 0U, "param=5 args[2..15] zero-padded");
    }

    CHECK(UkeWmiBuildDbglogCfgCmd(cmdBody, sizeof(cmdBody), UKE_WMI_DBGLOG_PARAM_LOG_LEVEL, 0xFFFF0001U, NULL, 0U) == 80U,
          "build param=1 LOG_LEVEL returns 80B");
    CHECK(ReadLe32(cmdBody, 0U) == 0x00BE0008U &&
          ReadLe32(cmdBody, 4U) == 1U &&
          ReadLe32(cmdBody, 8U) == 0xFFFF0001U &&
          ReadLe32(cmdBody, 12U) == 0x00100040U,
          "param=1 TLV headers and log level value exact");

    /* 3. Verify UkeWmiEnableFwDbglog emits 3 0x0001D003 cmds in stock order (4 -> 5 -> 1) on CE3 */
    CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, pool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK,
          "dbglog test CE init");
    wmi->Ce = &ce;
    wmi->WmiEpId = 2U;
    wmi->WmiTxCredits = 4U;
    wmi->CreditSize = UKE_HTC_DEFAULT_CREDIT_SIZE;
    wmi->WmiMaxMsgSize = 2048U;

    rc = UkeWmiEnableFwDbglog(wmi, 1U, 0U, 0U);
    CHECK(rc == UKE_WMI_OK && wmi->WmiTxCmdCount == 3U && wmi->WmiTxCredits == 1U,
          "UkeWmiEnableFwDbglog emits 3 WMI commands consuming 3 credits");

    ce3 = &ce.Pipes[3];
    src3 = &ce3->PrimaryRing;
    CHECK(src3->SwHpDwords == (3U * src3->EntrySizeDwords), "CE3 TX HP advanced by 3 entries");
    for (slot = 0U; slot < 3U; ++slot) {
        UINT32 descOff = slot * src3->EntrySizeDwords;
        UINT32 nbytes = (src3->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
        const UINT8 *txPkt = ce3->BufPoolVa + ((UINT64)slot * (UINT64)ce3->BufStride);
        const UINT8 *body = txPkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES;

        CHECK(txPkt[0] == 2U && nbytes == (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + UKE_WMI_DBGLOG_CFG_BODY_BYTES),
              "CE3 TX dbglog packet is 92B on WMI EP 2");
        CHECK((ReadLe32(txPkt, 8U) & 0x00FFFFFFU) == UKE_WMI_DBGLOG_CFG_CMDID,
              "CE3 TX WMI cmdId == 0x0001D003");
        CHECK(ReadLe32(body, 0U) == 0x00BE0008U && ReadLe32(body, 12U) == 0x00100040U,
              "CE3 TX dbglog TLV headers valid");
        if (slot == 0U) {
            CHECK(ReadLe32(body, 4U) == 4U && ReadLe32(body, 8U) == 0x0000FFFFU,
                  "slot 0 is VDEV_ENABLE_BITMAP=0xFFFF");
        } else if (slot == 1U) {
            CHECK(ReadLe32(body, 4U) == 5U && ReadLe32(body, 8U) == 0U &&
                  ReadLe32(body, 16U) == UKE_WMI_DBGLOG_DEFAULT_MOD_LO &&
                  ReadLe32(body, 20U) == UKE_WMI_DBGLOG_DEFAULT_MOD_HI &&
                  ReadLe32(body, 24U) == 0U,
                  "slot 1 is MOD_ENABLE_BITMAP default 0xFFFFFFFF/0x1F");
        } else {
            CHECK(ReadLe32(body, 4U) == 1U && ReadLe32(body, 8U) == 0xFFFF0001U,
                  "slot 2 is LOG_LEVEL=0xFFFF0001");
        }
    }

    /* 4. Inject WMI_DEBUG_MESG_EVENTID + WMI_DIAG_EVENTID on CE2 and non-empty HTC frame + trailer on CE7 */
    {
        static const UINT8 dbgPayload[8]  = { 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U };
        static const UINT8 diagPayload[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU };
        static const UINT8 ce7Payload[5]  = { 0xCAU, 0xFEU, 0xBAU, 0xBEU, 0x01U };

        /* CE2 pkt 0: WMI_DEBUG_MESG_EVENTID (0x0001D001) */
        memset(pktBuf, 0, 32U);
        pktBuf[0] = 2U;
        WriteLe16(pktBuf, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + sizeof(dbgPayload)));
        WriteLe32(pktBuf, UKE_HTC_HDR_BYTES, UKE_WMI_DEBUG_MESG_EVENTID);
        memcpy(pktBuf + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, dbgPayload, sizeof(dbgPayload));
        MockFwInjectRx(&ce, 2U, &ce2InjectSlot, pktBuf, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + sizeof(dbgPayload), 2U);

        /* CE2 pkt 1: WMI_DIAG_EVENTID (0x00016005) */
        memset(pktBuf, 0, 32U);
        pktBuf[0] = 2U;
        WriteLe16(pktBuf, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + sizeof(diagPayload)));
        WriteLe32(pktBuf, UKE_HTC_HDR_BYTES, UKE_WMI_DIAG_EVENTID);
        memcpy(pktBuf + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, diagPayload, sizeof(diagPayload));
        MockFwInjectRx(&ce, 2U, &ce2InjectSlot, pktBuf, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + sizeof(diagPayload), 2U);

        /* CE7 pkt 0: EP 3 + 5B upper payload + 8B HTC_RECORD_CREDITS trailer (+1 credit for EP 2) */
        memset(pktBuf, 0, 32U);
        pktBuf[0] = 3U;
        pktBuf[1] = UKE_HTC_FLAG_RECV_TRAILER;
        WriteLe16(pktBuf, 2U, (UINT16)(sizeof(ce7Payload) + 8U));
        pktBuf[4] = 8U;
        memcpy(pktBuf + UKE_HTC_HDR_BYTES, ce7Payload, sizeof(ce7Payload));
        pktBuf[UKE_HTC_HDR_BYTES + sizeof(ce7Payload) + 0U] = UKE_HTC_RECORD_CREDITS;
        pktBuf[UKE_HTC_HDR_BYTES + sizeof(ce7Payload) + 1U] = 4U;
        pktBuf[UKE_HTC_HDR_BYTES + sizeof(ce7Payload) + 4U] = 2U;
        pktBuf[UKE_HTC_HDR_BYTES + sizeof(ce7Payload) + 5U] = 1U;
        MockFwInjectRx(&ce, 7U, &ce7InjectSlot, pktBuf, UKE_HTC_HDR_BYTES + sizeof(ce7Payload) + 8U, 3U);

        CHECK(UkeWmiPumpRxOnce(wmi) == UKE_CE_OK, "pump 1 consumes CE7 + CE2 DEBUG_MESG");
        CHECK(UkeWmiPumpRxOnce(wmi) == UKE_CE_OK, "pump 2 consumes CE2 DIAG_EVENT");
        CHECK(UkeWmiPumpRxOnce(wmi) == UKE_CE_ERR_EMPTY, "pump 3 reports empty rings");

        CHECK(wmi->Ce7DrainedCount == 1U && wmi->Ce7CapturedCount == 1U &&
              wmi->DbgLogEventCount == 1U && wmi->DiagEventCount == 1U &&
              wmi->DbgLogDropCount == 0U && wmi->WmiTxCredits == 2U,
              "dbglog/diag/CE7 counts & CE7 piggybacked credit trailer verified");
        CHECK(wmi->DbgLogBytesCaptured == (8U + 5U + 8U + 8U + 8U + 6U),
              "captured byte count == 43B across 3 records");

        /* Verify exact [tagId, len, payload] records in DbgLogBuf */
        CHECK(ReadLe32(wmi->DbgLogBuf, 0U) == 0xCE070003U &&
              ReadLe32(wmi->DbgLogBuf, 4U) == 5U &&
              memcmp(wmi->DbgLogBuf + 8U, ce7Payload, 5U) == 0,
              "record 0 is CE7 ep=3 payload without trailer bytes");
        CHECK(ReadLe32(wmi->DbgLogBuf, 13U) == UKE_WMI_DEBUG_MESG_EVENTID &&
              ReadLe32(wmi->DbgLogBuf, 17U) == 8U &&
              memcmp(wmi->DbgLogBuf + 21U, dbgPayload, 8U) == 0,
              "record 1 is WMI_DEBUG_MESG_EVENTID payload");
        CHECK(ReadLe32(wmi->DbgLogBuf, 29U) == UKE_WMI_DIAG_EVENTID &&
              ReadLe32(wmi->DbgLogBuf, 33U) == 6U &&
              memcmp(wmi->DbgLogBuf + 37U, diagPayload, 6U) == 0,
              "record 2 is WMI_DIAG_EVENTID payload");
    }

    /* 5. Verify buffer overflow bounds and UkeWmiResetDbglogCapture */
    {
        UINT32 largeLen = 1800U;
        UINT32 k;
        for (k = 0U; k < 2U; ++k) {
            memset(pktBuf, 0, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + largeLen);
            pktBuf[0] = 2U;
            WriteLe16(pktBuf, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + largeLen));
            WriteLe32(pktBuf, UKE_HTC_HDR_BYTES, UKE_WMI_DEBUG_MESG_EVENTID);
            memset(pktBuf + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, (int)(0x30U + k), largeLen);
            MockFwInjectRx(&ce, 2U, &ce2InjectSlot, pktBuf, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + largeLen, 2U);
            CHECK(UkeWmiPumpRxOnce(wmi) == UKE_CE_OK, "pump large dbglog record");
        }
        CHECK(wmi->DbgLogBytesCaptured == (43U + 2U * (8U + largeLen)) && wmi->DbgLogDropCount == 0U,
              "two 1800B records fit inside 4096B ring");

        /* Next 500B record exceeds remaining 437B capacity and must be dropped cleanly */
        memset(pktBuf, 0, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + 500U);
        pktBuf[0] = 2U;
        WriteLe16(pktBuf, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + 500U));
        WriteLe32(pktBuf, UKE_HTC_HDR_BYTES, UKE_WMI_DIAG_EVENTID);
        MockFwInjectRx(&ce, 2U, &ce2InjectSlot, pktBuf, UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + 500U, 2U);
        CHECK(UkeWmiPumpRxOnce(wmi) == UKE_CE_OK, "pump overflowing DIAG record");
        CHECK(wmi->DiagEventCount == 2U &&
              wmi->DbgLogDropCount == 1U &&
              wmi->DbgLogBytesCaptured == (43U + 2U * (8U + largeLen)) &&
              wmi->DbgLogBytesCaptured <= UKE_WMI_DBGLOG_BUF_BYTES,
              "overflow record dropped safely without corrupting bounds");

        UkeWmiResetDbglogCapture(wmi);
        CHECK(wmi->DbgLogEventCount == 0U &&
              wmi->DiagEventCount == 0U &&
              wmi->Ce7CapturedCount == 0U &&
              wmi->DbgLogDropCount == 0U &&
              wmi->DbgLogBytesCaptured == 0U &&
              wmi->DbgLogBuf[0] == 0U &&
              wmi->DbgLogBuf[UKE_WMI_DBGLOG_BUF_BYTES - 1U] == 0U,
              "UkeWmiResetDbglogCapture zeroes all counters and capture buffer");
    }

    UkeCeTeardown(&ce);
    free(bar); free(pool); free(pktBuf); free(wmi);
}

/* =========================================================================
 * Stage 1 Unit Tests: STA WMI Connect/Auth/Assoc/Key/Mgmt-TX + DP TX/RX/PeerMap
 * ========================================================================= */

typedef struct _MOCK_STAGE1_ENV {
    UKE_CE_STATE  *Ce;
    UKE_DP_STATE  *Dp;
    UINT32         Ce3TailSlot;
    UINT32         Ce2InjectSlot;
    UINT32         Ce1InjectSlot;
    UINT64         NowUs;
    UINT8          TargetBssid[6];
    UINT8          StaMac[6];
    UINT16         ForceAuthStatus;
    UINT16         ForceAssocStatus;
    UINT32         VdevStartSeen;
    UINT32         VdevUpSeen;
    UINT32         VdevDownSeen;
    UINT32        DropStopResponse;
    UINT32         VdevStopSeen;
    UINT32         PeerCreateSeen;
    UINT32         PeerDeleteSeen;
    UINT32         PeerAssocSeen;
    UINT32         PeerAuthSeen;
    UINT32         InstallKeySeen;
    UINT32         MgmtTxSeen;
    UINT32         MgmtTxAuthSeen;
    UINT32         MgmtTxAssocSeen;
    UINT32         MgmtTxDeauthSeen;
    UINT32         MgmtRxCbCount;
    UINT32         DpRxCbCount;
    UINT32         DpRxLastLen;
    UINT8          DpRxLastFrame[256];
    UINT32         DpTxCompCbCount;
    UKE_DP_TX_COMP_INFO DpTxLastComp;
    UINT32         LastVdevStartFlags;
    UINT32         LastPeerAssocFlags;
} MOCK_STAGE1_ENV;

static UINT64 MockS1GetTimeUs(void *userCtx)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    env->NowUs += 1000ULL;
    return env->NowUs;
}

static void MockS1InjectWmiEvt(
    MOCK_STAGE1_ENV *env,
    UINT32 evtId,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT8 pkt[512];
    UINT32 wmiLen = UKE_WMI_CMD_HDR_BYTES + bodyLen;
    UINT32 totalLen = UKE_HTC_HDR_BYTES + wmiLen;
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 2U; /* WmiEpId */
    pkt[1] = 0U;
    WriteLe16(pkt, 2U, (UINT16)wmiLen);
    WriteLe32(pkt, UKE_HTC_HDR_BYTES, evtId);
    if (bodyLen > 0U && body != NULL) {
        memcpy(pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, body, bodyLen);
    }
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, totalLen, 2U);
}

static void MockS1InjectCredit(MOCK_STAGE1_ENV *env, UINT8 credits)
{
    UINT8 pkt[16];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 2U;
    pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
    WriteLe16(pkt, 2U, 8U);
    pkt[4] = 8U;
    pkt[8] = UKE_HTC_RECORD_CREDITS;
    pkt[9] = 4U;
    pkt[12] = 2U;
    pkt[13] = credits;
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, 16U, 2U);
}

static void MockS1InjectMgmtRx(MOCK_STAGE1_ENV *env, const UINT8 *frame, UINT32 frameLen, UINT32 freq)
{
    UINT32 pad = UKE_WMITLV_ALIGN4(frameLen);
    UINT8 body[384];
    memset(body, 0, sizeof(body));
    WriteLe32(body, 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_MGMT_RX_HDR, 72U));
    WriteLe32(body, 4U, 1U);
    WriteLe32(body, 8U, 50U);
    WriteLe32(body, 20U, frameLen);
    WriteLe32(body, 24U, 0U);
    WriteLe32(body, 48U, (UINT32)(-35));
    WriteLe32(body, 68U, freq);
    WriteLe32(body, 76U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, pad));
    memcpy(body + 80U, frame, frameLen);
    MockS1InjectWmiEvt(env, UKE_WMI_MGMT_RX_EVENTID, body, 80U + pad);
}

static void MockS1ProcessCe3(MOCK_STAGE1_ENV *env)
{
    UKE_CE_PIPE *p = &env->Ce->Pipes[3];
    UKE_SRNG_RING *src = &p->PrimaryRing;
    while ((env->Ce3TailSlot * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
        UINT32 slot = env->Ce3TailSlot % p->NumEntries;
        UINT32 descOff = slot * src->EntrySizeDwords;
        UINT32 len = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
        const UINT8 *pkt = p->BufPoolVa + ((UINT64)slot * (UINT64)p->BufStride);
        UINT32 cmdId;
        const UINT8 *body;
        UINT32 bodyLen;

        env->Ce3TailSlot++;
        src->SwTpDwords = (env->Ce3TailSlot % p->NumEntries) * src->EntrySizeDwords;
        *src->WbPtrVa = src->SwTpDwords;

        if (len < (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES)) {
            continue;
        }
        if ((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U) {
            MockS1InjectCredit(env, 1U);
        }
        cmdId   = ReadLe32(pkt, UKE_HTC_HDR_BYTES) & 0x00FFFFFFU;
        body    = pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES;
        bodyLen = len - (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES);

        if (cmdId == UKE_WMI_PEER_CREATE_CMDID) {
            UINT8 ce1Pkt[24];
            env->PeerCreateSeen++;
            CHECK(bodyLen == 24U &&
                  ReadLe32(body, 0U) == 0x00610010U &&
                  ReadLe32(body, 4U) == 0U &&
                  ReadLe32(body, 16U) == UKE_WMI_PEER_TYPE_DEFAULT &&
                  ReadLe32(body, 20U) == 0x00120000U,
                  "WMI_PEER_CREATE_CMDID 24 B exact AP peer TLV");
            /* Simulate real QCA6750 FW emitting HTT_T2H_MSG_TYPE_PEER_MAP_V2 on CE1 */
            memset(ce1Pkt, 0, sizeof(ce1Pkt));
            ce1Pkt[0] = 1U; /* HttEpId */
            WriteLe16(ce1Pkt, 2U, 16U);
            WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 | (0U << 8U) | (0x0077U << 16U));
            memcpy(ce1Pkt + 8U + 4U, env->TargetBssid, 6U);
            WriteLe16(ce1Pkt, 8U + 10U, 0x01C3U); /* ast_idx[0] */
            WriteLe16(ce1Pkt, 8U + 12U, 0x000AU); /* ast_hash */
            MockFwInjectRx(env->Ce, 1U, &env->Ce1InjectSlot, ce1Pkt, 24U, 1U);
        } else if (cmdId == UKE_WMI_PEER_DELETE_CMDID) {
            UINT8 ce1Pkt[16];
            env->PeerDeleteSeen++;
            CHECK(bodyLen == 20U &&
                  ReadLe32(body, 0U) == 0x0062000CU &&
                  ReadLe32(body, 4U) == 0U &&
                  ReadLe32(body, 16U) == 0x00120000U,
                  "WMI_PEER_DELETE_CMDID 20 B exact TLV");
            memset(ce1Pkt, 0, sizeof(ce1Pkt));
            ce1Pkt[0] = 1U; /* HttEpId */
            WriteLe16(ce1Pkt, 2U, 8U);
            WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2 | (0U << 8U) | (0x0077U << 16U));
            MockFwInjectRx(env->Ce, 1U, &env->Ce1InjectSlot, ce1Pkt, 16U, 1U);
        } else if (cmdId == UKE_WMI_VDEV_START_REQUEST_CMDID) {
            UINT8 resp[44];
            env->VdevStartSeen++;
            env->LastVdevStartFlags = ReadLe32(body, 20U);
            CHECK(bodyLen == 168U &&
                  ReadLe32(body, 0U) == 0x00580080U &&
                  ReadLe32(body, 4U) == 0U &&
                  (ReadLe32(body, 20U) & 0x08U) == 0x08U &&
                  ReadLe32(body, 24U) == 11U &&
                  memcmp(body + 28U, "Xiaomi_F29F", 11U) == 0 &&
                  ReadLe32(body, 132U) == 0x00500018U &&
                  ReadLe32(body, 136U) == 2412U &&
                  ReadLe32(body, 160U) == 0x00120000U &&
                  ReadLe32(body, 164U) == 0x00120000U,
                  "WMI_VDEV_START_REQUEST_CMDID 168 B exact TLV & channel");
            memset(resp, 0, sizeof(resp));
            WriteLe32(resp, 0U, UKE_WMITLV_SET_HDR(0x0025U, 40U));
            WriteLe32(resp, 4U, 0U);  /* vdev_id */
            WriteLe32(resp, 12U, 0U); /* resp_type=START */
            WriteLe32(resp, 16U, 0U); /* status=OK */
            MockS1InjectWmiEvt(env, UKE_WMI_VDEV_START_RESP_EVENTID, resp, sizeof(resp));
        } else if (cmdId == UKE_WMI_VDEV_UP_CMDID) {
            env->VdevUpSeen++;
            CHECK(bodyLen == 40U &&
                  ReadLe32(body, 0U) == 0x005C0024U &&
                  ReadLe32(body, 4U) == 0U &&
                  ReadLe32(body, 8U) == 0x0007U,
                  "WMI_VDEV_UP_CMDID 40 B exact TLV with AID=7");
        } else if (cmdId == UKE_WMI_VDEV_DOWN_CMDID) {
            env->VdevDownSeen++;
            CHECK(bodyLen == 8U && ReadLe32(body, 0U) == 0x005E0004U && ReadLe32(body, 4U) == 0U,
                  "WMI_VDEV_DOWN_CMDID 8 B exact TLV");
        } else if (cmdId == UKE_WMI_VDEV_STOP_CMDID) {
            UINT8 stopped[8];
            env->VdevStopSeen++;
            CHECK(bodyLen == 12U &&
                  ReadLe32(body, 0U) == 0x005D0004U &&
                  ReadLe32(body, 4U) == 0U &&
                  ReadLe32(body, 8U) == 0x00120000U,
                  "WMI_VDEV_STOP_CMDID 12 B exact TLV");
            WriteLe32(stopped, 0U, UKE_WMITLV_SET_HDR(0x0026U, 4U));
            WriteLe32(stopped, 4U, 0U);
            if (!env->DropStopResponse) {
                MockS1InjectWmiEvt(env, UKE_WMI_VDEV_STOPPED_EVENTID, stopped, sizeof(stopped));
            }
        } else if (cmdId == UKE_WMI_PEER_ASSOC_CMDID) {
            UINT32 nLeg = ReadLe32(body, 72U);
            UINT32 nHt  = ReadLe32(body, 76U);
            UINT32 expLen = 0x12CU + UKE_WMITLV_ALIGN4(nLeg) + UKE_WMITLV_ALIGN4(nHt);
            UINT32 vhtOff = 252U + 4U + UKE_WMITLV_ALIGN4(nLeg) + 4U + UKE_WMITLV_ALIGN4(nHt);
            env->PeerAssocSeen++;
            env->LastPeerAssocFlags = ReadLe32(body, 24U);
            CHECK(bodyLen == expLen &&
                  ReadLe32(body, 0U) == 0x006500F8U &&
                  ReadLe32(body, 12U) == 0U &&
                  ReadLe32(body, 16U) == 1U &&
                  ReadLe32(body, 20U) == 7U &&
                  (ReadLe32(body, 24U) & UKE_WMI_PEER_FLAG_NEED_PTK_4_WAY) != 0U &&
                  ReadLe32(body, vhtOff) == 0x00660014U &&
                  ReadLe32(body, vhtOff + 24U) == 0x00120000U &&
                  ReadLe32(body, vhtOff + 28U) == 0x00120000U &&
                  ReadLe32(body, vhtOff + 32U) == 0x00120000U &&
                  ReadLe32(body, vhtOff + 36U) == 0x00120000U,
                  "WMI_PEER_ASSOC_CMDID exact 0x12C+rates layout & 4 trailing ARRAY_STRUC");
        } else if (cmdId == UKE_WMI_VDEV_INSTALL_KEY_CMDID) {
            UINT32 cipher = ReadLe32(body, 24U);
            env->InstallKeySeen++;
            if (cipher == UKE_WMI_CIPHER_TKIP) {
                CHECK(bodyLen == 140U &&
                      ReadLe32(body, 0U) == 0x00600064U &&
                      ReadLe32(body, 84U) == 32U &&
                      ReadLe32(body, 88U) == 8U &&
                      ReadLe32(body, 92U) == 8U &&
                      ReadLe32(body, 104U) == 0x00110020U,
                      "WMI_VDEV_INSTALL_KEY_CMDID 140 B exact TKIP+MIC TLV");
            } else {
                CHECK(bodyLen == 124U &&
                      ReadLe32(body, 0U) == 0x00600064U &&
                      cipher == UKE_WMI_CIPHER_AES_CCM &&
                      ReadLe32(body, 84U) == 16U &&
                      ReadLe32(body, 104U) == 0x00110010U,
                      "WMI_VDEV_INSTALL_KEY_CMDID 124 B exact AES-CCMP-128 TLV");
            }
        } else if (cmdId == UKE_WMI_PEER_SET_PARAM_CMDID) {
            if (ReadLe32(body, 16U) == UKE_WMI_PEER_PARAM_AUTHORIZE && ReadLe32(body, 20U) == 1U) {
                env->PeerAuthSeen++;
            }
            CHECK(bodyLen == 24U && ReadLe32(body, 0U) == 0x00640014U && ReadLe32(body, 4U) == 0U,
                  "WMI_PEER_SET_PARAM_CMDID 24 B exact TLV");
        } else if (cmdId == UKE_WMI_MGMT_TX_SEND_CMDID) {
            UINT32 descId = ReadLe32(body, 8U);
            UINT32 frameLen = ReadLe32(body, 24U);
            UINT32 inlineLen = ReadLe32(body, 28U);
            UINT32 padInline = UKE_WMITLV_ALIGN4(inlineLen);
            UINT8 fc0 = body[48U];
            UINT8 comp[12];
            env->MgmtTxSeen++;
            CHECK(bodyLen == (0x3CU + padInline) &&
                  ReadLe32(body, 0U) == 0x01A60028U &&
                  inlineLen == ((frameLen > 64U) ? 64U : frameLen) &&
                  ReadLe32(body, 44U) == UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, padInline) &&
                  ReadLe32(body, 48U + padInline) == 0x02840008U,
                  "WMI_MGMT_TX_SEND_CMDID exact 60+align4(min(len,64)) TLV layout");

            /* Inject WMI_MGMT_TX_COMPLETION_EVENTID (0x7006) */
            WriteLe32(comp, 0U, UKE_WMITLV_SET_HDR(0x01A7U, 8U));
            WriteLe32(comp, 4U, descId);
            WriteLe32(comp, 8U, 0U);
            MockS1InjectWmiEvt(env, UKE_WMI_MGMT_TX_COMPLETION_EVENTID, comp, sizeof(comp));

            if (fc0 == 0xB0U) {
                /* Respond with 802.11 Authentication Response (seq=2) */
                UINT8 resp[30];
                env->MgmtTxAuthSeen++;
                memset(resp, 0, sizeof(resp));
                WriteLe16(resp, 0U, 0x00B0U);
                memcpy(resp + 4U,  env->StaMac, 6U);
                memcpy(resp + 10U, env->TargetBssid, 6U);
                memcpy(resp + 16U, env->TargetBssid, 6U);
                WriteLe16(resp, 24U, 0U); /* Open System */
                WriteLe16(resp, 26U, 2U); /* seq=2 */
                WriteLe16(resp, 28U, env->ForceAuthStatus);
                MockS1InjectMgmtRx(env, resp, sizeof(resp), 2412U);
            } else if (fc0 == 0x00U) {
                /* Respond with 802.11 Association Response (AID=7) */
                UINT8 resp[40];
                env->MgmtTxAssocSeen++;
                memset(resp, 0, sizeof(resp));
                WriteLe16(resp, 0U, 0x0010U);
                memcpy(resp + 4U,  env->StaMac, 6U);
                memcpy(resp + 10U, env->TargetBssid, 6U);
                memcpy(resp + 16U, env->TargetBssid, 6U);
                WriteLe16(resp, 24U, 0x0431U); /* CapInfo */
                WriteLe16(resp, 26U, env->ForceAssocStatus);
                WriteLe16(resp, 28U, 0xC007U); /* AID=7 with top 2 bits set */
                resp[30] = 0x01U; resp[31] = 8U; /* Supported Rates IE */
                MockS1InjectMgmtRx(env, resp, sizeof(resp), 2412U);
            } else if (fc0 == 0xC0U) {
                env->MgmtTxDeauthSeen++;
            }
        }
    }
}

static void MockS1DelayUs(void *userCtx, UINT32 us)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    env->NowUs += (UINT64)us;
    MockS1ProcessCe3(env);
}

static void MockS1OnPollTick(void *userCtx)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    MockS1ProcessCe3(env);
}

static void MockS1OnMgmtRx(void *userCtx, const UINT8 *frame, UINT32 frameLen, UINT32 chanFreqMhz, INT32 rssiDbm)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    (void)frame; (void)frameLen; (void)chanFreqMhz; (void)rssiDbm;
    env->MgmtRxCbCount++;
}

static UINT32 MockS1AllocMgmtTxDma(void *userCtx, const UINT8 *frame, UINT32 frameLen, UINT64 *outIova, UINT32 *outDescId)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    return UkeDpAllocMgmtTxSlot(env->Dp, frame, frameLen, outIova, outDescId);
}

static void MockS1FreeMgmtTxDma(void *userCtx, UINT32 descId, UINT32 status)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    (void)status;
    UkeDpFreeMgmtTxSlot(env->Dp, descId);
}

static void MockS1OnHttT2h(void *userCtx, const UINT8 *httBody, UINT32 httLen)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    UkeDpProcessHttT2hMsg(env->Dp, httBody, httLen);
}

static void MockS1DpOnRx(void *userCtx, const UINT8 *ethFrame, UINT32 ethLen, const UKE_DP_RX_META *meta)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    (void)meta;
    env->DpRxCbCount++;
    env->DpRxLastLen = ethLen;
    if (ethLen <= sizeof(env->DpRxLastFrame)) {
        memcpy(env->DpRxLastFrame, ethFrame, ethLen);
    }
}

static void MockS1DpOnTxComp(void *userCtx, const UKE_DP_TX_COMP_INFO *comp)
{
    MOCK_STAGE1_ENV *env = (MOCK_STAGE1_ENV *)userCtx;
    env->DpTxCompCbCount++;
    env->DpTxLastComp = *comp;
}

static void TestStage1StaWmiAndDp(void)
{
    static const UINT8 kTargetBssid[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFEU };
    static const UINT8 kStaMac[6]      = { 0x02U, 0x00U, 0x67U, 0x50U, 0x00U, 0x01U };
    static const UINT8 kRsnIe[22] = {
        0x30U, 0x14U, 0x01U, 0x00U,
        0x00U, 0x0FU, 0xACU, 0x04U,
        0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
        0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x02U,
        0x0CU, 0x00U
    };
    UINT8 *bar = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
    UINT8 *cePool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
    UINT8 *dpPool = (UINT8 *)calloc(1, UKE_DP_DMA_POOL_MIN_SIZE);
    UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
    UKE_DP_STATE *dp = (UKE_DP_STATE *)calloc(1, sizeof(UKE_DP_STATE));
    UKE_CE_STATE ce;
    UKE_DP_OPS dpOps;
    MOCK_STAGE1_ENV env;
    UINT32 rc;

    CHECK(bar != NULL && cePool != NULL && dpPool != NULL && wmi != NULL && dp != NULL,
          "Stage 1 host test buffers allocated");

    memset(&env, 0, sizeof(env));
    env.Ce = &ce;
    env.Dp = dp;
    memcpy(env.TargetBssid, kTargetBssid, 6U);
    memcpy(env.StaMac, kStaMac, 6U);

    CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, cePool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK,
          "Stage 1 CE init");

    memset(&dpOps, 0, sizeof(dpOps));
    dpOps.GetTimeUs    = MockS1GetTimeUs;
    dpOps.UserCtx      = &env;
    dpOps.OnRxFrame    = MockS1DpOnRx;
    dpOps.OnTxComplete = MockS1DpOnTxComp;
    CHECK(UkeDpInitUmacSrngs(dp, bar, UKE_CE_BAR_MIN_SIZE, dpPool, UKE_DP_DMA_POOL_IOVA_BASE,
                             UKE_DP_DMA_POOL_MIN_SIZE, &dpOps) == UKE_DP_OK,
          "Stage 1 DP UMAC SRNG init");
    /* Mark HTT attached + synthesize 0xB8 refill RX buffers for standalone DP RX/TX tests */
    dp->HttAttached = 1U;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].BufPoolVa    = dpPool + dp->PoolUsed;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].BufPoolIova  = UKE_DP_DMA_POOL_IOVA_BASE + dp->PoolUsed;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].BufPoolBytes = 8U * UKE_DP_RX_BUF_SIZE;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].BufStride    = UKE_DP_RX_BUF_SIZE;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].BufRbm       = UKE_DP_RX_BUF_RBM_QCA6750;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].CookieBase   = 1U;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].RingVa       = (UINT32 *)(dpPool + dp->PoolUsed + (8U * UKE_DP_RX_BUF_SIZE));
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].RingSizeDwords = 32U;
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].HpAddrVa     = (volatile UINT32 *)(dpPool + dp->PoolUsed + (8U * UKE_DP_RX_BUF_SIZE) + 256U);
    dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8].TpAddrVa     = (volatile UINT32 *)(dpPool + dp->PoolUsed + (8U * UKE_DP_RX_BUF_SIZE) + 320U);
    dp->PoolUsed += (8U * UKE_DP_RX_BUF_SIZE) + 4096U;

    CHECK(UkeDpInitTxPools(dp) == UKE_DP_OK && dp->TxPoolsReady == 1U &&
          dp->PoolUsed <= UKE_DP_DMA_POOL_MIN_SIZE,
          "Stage 1 UkeDpInitTxPools carves 256 TX + 16 Mgmt-TX slots inside 8 MiB pool");

    /* 1. Verify TCL_DATA_CMD descriptor bitfields verbatim */
    {
        UKE_DP_TCL_TX_PARAMS txp;
        UINT32 d[8];
        memset(&txp, 0, sizeof(txp));
        txp.BufIova     = 0x00000001B0512340ULL;
        txp.SwCookie    = UKE_DP_TX_COOKIE_BASE + 5U;
        txp.DataLen     = 113U;
        txp.SearchIndex = 0x012AU;
        txp.Rbm         = UKE_DP_RBM_SW0_BM;
        txp.VdevId      = 0U;
        txp.EncapType   = UKE_DP_TX_ENCAP_ETHERNET;
        txp.EncryptType = UKE_DP_TX_ENC_AES_CCMP_128;
        txp.SearchType  = UKE_DP_TX_SEARCH_INDEX;
        txp.CacheSetNum = 0x0BU;
        txp.AddrxEn     = 0U;
        txp.AddryEn     = 1U;
        txp.Tid         = 6U;
        txp.TidOverwrite = 1U;
        txp.LmacId      = 0U;
        UkeDpEncodeTclDataDesc(d, &txp);
        CHECK(d[0] == UKE_DP_TCL_DATA_CMD_TLV_HDR &&
              d[1] == 0xB0512340U &&
              (d[2] & 0xFFU) == 0x01U &&
              ((d[2] >> 8U) & 0x7U) == UKE_DP_RBM_SW0_BM &&
              ((d[2] >> 11U) & 0x1FFFFFU) == (UKE_DP_TX_COOKIE_BASE + 5U) &&
              ((d[3] >> 2U) & 0x3U) == UKE_DP_TX_ENCAP_ETHERNET &&
              ((d[3] >> 4U) & 0xFU) == UKE_DP_TX_ENC_AES_CCMP_128 &&
              ((d[3] >> 12U) & 0x3U) == UKE_DP_TX_SEARCH_INDEX &&
              ((d[3] >> 14U) & 0x3U) == 2U &&
              ((d[3] >> 16U) & 0xFFFFU) == UKE_DP_TCL_METADATA_VDEV(0U, 1U) &&
              (d[4] & 0xFFFFU) == 113U &&
              ((d[5] >> 21U) & 0x1FU) == (1U | (6U << 1U)) &&
              ((d[6] >> 6U) & 0xFFFFFU) == 0x012AU &&
              ((d[6] >> 26U) & 0x0FU) == 0x0BU,
              "UkeDpEncodeTclDataDesc exact QCA6750 bitfields (CCMP-128 + ADDRY + TCL_METADATA 0x0401 + INDEX + CACHE_SET + TID)");
        /* Verify TCL1 DSCP-to-TID map table 0 was programmed during UkeDpInitUmacSrngs */
        CHECK((ReadLe32(bar, 0x0C4014U) & UKE_DP_TCL1_CMN_CTRL_DSCP_PROG_EN) == 0U &&
              ReadLe32(bar, 0x0C402CU) == 0x49000000U &&
              ReadLe32(bar, 0x0C4040U) == 0xFFFFFFDBU,
              "UkeDpInitUmacSrngs programs QCA6750 TCL1 DSCP-to-TID map table 0 (0x0C402C..0x0C4040)");
    }

    /* 2. End-to-end DP TX enqueue (TCL_DATA[0]) + WBM2SW_RELEASE[0] TX completion */
    {
        UINT8 eapol[60];
        UINT32 txCookie = 0U;
        UKE_DP_UMAC_RING *wbm0 = NULL;
        UINT32 i;
        memset(eapol, 0xA5, sizeof(eapol));
        memcpy(eapol, kTargetBssid, 6U);
        memcpy(eapol + 6U, kStaMac, 6U);
        eapol[12] = 0x88U; eapol[13] = 0x8EU; /* EAPOL */
        CHECK(dp->TxOutstanding == 0U, "TX pool initially idle");
        CHECK(UkeDpTransmitEthFrame(dp, 0U, eapol, sizeof(eapol), UKE_DP_TX_ENC_NO_CIPHER,
                                    UKE_DP_TX_SEARCH_NORMAL, 0U, 0U, &txCookie) == UKE_DP_OK &&
              txCookie == UKE_DP_TX_COOKIE_BASE &&
              dp->TxSubmittedCount == 1U && dp->TxOutstanding == 1U &&
              dp->TxSlotInUse[0] == 1U &&
              ((dp->LastTxDescW3 >> 14U) & 0x3U) == 2U &&
              ((dp->LastTxDescW3 >> 16U) & 0xFFFFU) == 0x0401U &&
              ((dp->LastTxDescW4 >> 21U) & 0x1U) == 1U &&
              ((dp->LastTxDescW5 >> 21U) & 0x1FU) == (1U | (6U << 1U)) &&
              dp->FirstTxLen == sizeof(eapol) &&
              ReadLe32(bar, 0x0C6000U + UKE_SRNG_REG1_HP) == 8U,
              "UkeDpTransmitEthFrame enqueues EAPOL onto TCL_DATA[0] with TO_FW=1, ADDRY=1, meta=0x0401, TID=6 overwrite & rings HP=8");

        /* Simulate HW writing WBM2SW_RELEASE[0] (ring 0x80) TX completion */
        for (i = 0U; i < dp->UmacRingCount; ++i) {
            if (dp->UmacRings[i].RingId == UKE_DP_RING_ID_WBM2SW_RELEASE_BASE) {
                wbm0 = &dp->UmacRings[i];
                break;
            }
        }
        CHECK(wbm0 != NULL, "locate WBM2SW_RELEASE[0]");
        if (wbm0 != NULL) {
            memset(wbm0->RingVa, 0, 32U);
            wbm0->RingVa[0] = (UINT32)(dp->TxBufPoolIova & 0xFFFFFFFFULL);
            wbm0->RingVa[1] = (UINT32)((dp->TxBufPoolIova >> 32U) & 0xFFU) |
                              (UKE_DP_RBM_SW0_BM << 8U) |
                              (txCookie << 11U);
            wbm0->RingVa[2] = 0U; /* rel_src=0 (TQM), rel_reason=0 (ACKED) */
            wbm0->RingVa[7] = 0x0042U; /* peer_id=0x42 */
            *wbm0->WbPtrVa  = 8U;
            (void)UkeDpPollAndReplenish(dp);
            CHECK(dp->TxCompletedCount == 1U && dp->TxOutstanding == 0U &&
                  dp->TxCompErrCount == 0U &&
                  dp->TxCompTqmOkCount == 1U &&
                  dp->TxSlotInUse[0] == 0U &&
                  env.DpTxCompCbCount == 1U &&
                  env.DpTxLastComp.SwCookie == txCookie &&
                  env.DpTxLastComp.PeerId == 0x0042U,
                  "WBM2SW_RELEASE[0] TX completion frees TX slot & invokes OnTxComplete");

            /* Verify FW completion status classification: htt_status=0 (FW OK) vs htt_status=5 (MEC_NOTIFY) */
            memset(wbm0->RingVa + 8, 0, 32U);
            wbm0->RingVa[8]  = (UINT32)(dp->TxBufPoolIova & 0xFFFFFFFFULL);
            wbm0->RingVa[9]  = (UINT32)((dp->TxBufPoolIova >> 32U) & 0xFFU) |
                               (UKE_DP_RBM_SW0_BM << 8U) |
                               (txCookie << 11U);
            wbm0->RingVa[10] = 0x0003200BU; /* RelSrc=3 (FW), htt_status=0 (OK) */
            memset(wbm0->RingVa + 16, 0, 32U);
            wbm0->RingVa[16] = (UINT32)(dp->TxBufPoolIova & 0xFFFFFFFFULL);
            wbm0->RingVa[17] = (UINT32)((dp->TxBufPoolIova >> 32U) & 0xFFU) |
                               (UKE_DP_RBM_SW0_BM << 8U) |
                               (txCookie << 11U);
            wbm0->RingVa[18] = 0x00000A03U; /* RelSrc=3 (FW), htt_status=5 (MEC_NOTIFY) */
            *wbm0->WbPtrVa   = 24U;
            (void)UkeDpPollAndReplenish(dp);
            CHECK(dp->TxCompletedCount == 3U &&
                  dp->TxCompTqmOkCount == 1U &&
                  dp->TxCompFwOkCount == 1U &&
                  dp->TxCompFwMecCount == 1U &&
                  dp->TxCompErrCount == 1U,
                  "WBM2SW_RELEASE[0] classifies TQM_OK, FW_OK (0x3200B), and FW_MEC_NOTIFY (0xA03)");
        }
    }

    /* 3. End-to-end DP REO_DST[0] RX delivery: Ethernet II + 802.3 SNAP + decrypt_err drop */
    {
        UKE_DP_LMAC_RING *b8 = &dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8];
        UKE_DP_UMAC_RING *reo0 = NULL;
        UINT32 i;
        for (i = 0U; i < dp->UmacRingCount; ++i) {
            if (dp->UmacRings[i].RingId == UKE_DP_RING_ID_REO_DST_BASE) {
                reo0 = &dp->UmacRings[i];
                break;
            }
        }
        CHECK(reo0 != NULL, "locate REO_DST[0]");
        if (reo0 != NULL) {
            /* Slot 0: Ethernet II EAPOL frame (decap_fmt=2, l3_pad=2) */
            UINT8 *buf0 = b8->BufPoolVa;
            memset(buf0, 0, UKE_DP_RX_BUF_SIZE);
            WriteLe32(buf0, UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF, (2U << 26U) | (1U << 28U) | (1U << 29U));
            WriteLe32(buf0, UKE_DP_RX_TLV_MSDU_LEN_OFF, 64U);
            WriteLe32(buf0, UKE_DP_RX_TLV_DECAP_FMT_OFF, (UKE_DP_RX_DECAP_ETHERNET << 8U));
            WriteLe16(buf0, UKE_DP_RX_TLV_SW_PEER_ID_OFF, 0x0042U);
            memcpy(buf0 + 384U + 2U, kStaMac, 6U);
            memcpy(buf0 + 384U + 2U + 6U, kTargetBssid, 6U);
            buf0[384U + 2U + 12U] = 0x88U;
            buf0[384U + 2U + 13U] = 0x8EU;

            /* Slot 1: 802.3 + LLC/SNAP IPv4 frame (decap_fmt=3 -> converted to Eth II, -8 B) */
            UINT8 *buf1 = b8->BufPoolVa + UKE_DP_RX_BUF_SIZE;
            memset(buf1, 0, UKE_DP_RX_BUF_SIZE);
            WriteLe32(buf1, UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF, (1U << 28U) | (1U << 29U));
            WriteLe32(buf1, UKE_DP_RX_TLV_MSDU_LEN_OFF, 48U);
            WriteLe32(buf1, UKE_DP_RX_TLV_DECAP_FMT_OFF, (UKE_DP_RX_DECAP_802_3 << 8U));
            memcpy(buf1 + 384U, kStaMac, 6U);
            memcpy(buf1 + 384U + 6U, kTargetBssid, 6U);
            buf1[384U + 12U] = 0x00U; buf1[384U + 13U] = 0x22U;
            buf1[384U + 14U] = 0xAAU; buf1[384U + 15U] = 0xAAU; buf1[384U + 16U] = 0x03U;
            buf1[384U + 17U] = 0x00U; buf1[384U + 18U] = 0x00U; buf1[384U + 19U] = 0x00U;
            buf1[384U + 20U] = 0x08U; buf1[384U + 21U] = 0x00U; /* IPv4 */

            /* Slot 2: decrypt_err=1 -> must be dropped, NOT delivered */
            UINT8 *buf2 = b8->BufPoolVa + (2U * UKE_DP_RX_BUF_SIZE);
            memset(buf2, 0, UKE_DP_RX_BUF_SIZE);
            WriteLe32(buf2, UKE_DP_RX_TLV_MSDU_LEN_OFF, 64U);
            WriteLe32(buf2, UKE_DP_RX_TLV_DECAP_FMT_OFF, (UKE_DP_RX_DECAP_ETHERNET << 8U));
            WriteLe32(buf2, UKE_DP_RX_TLV_MPDU_ERR_OFF, (1U << 12U)); /* decrypt_err */

            /* Pack all 3 MSDUs into link descriptor 0 and deliver via REO_DST[0] */
            memset(dp->LinkDescPoolVa, 0, UKE_DP_LINK_DESC_SIZE);
            for (i = 0U; i < 3U; ++i) {
                UINT32 pair[2];
                UkeDpEncodeBuffAddrInfo(pair, b8->BufPoolIova + ((UINT64)i * UKE_DP_RX_BUF_SIZE), 1U + i, UKE_DP_RX_BUF_RBM_QCA6750);
                WriteLe32(dp->LinkDescPoolVa, UKE_DP_MSDU_LINK_LIST_OFFSET + (i * UKE_DP_MSDU_LINK_ENTRY_STRIDE) + 0U, pair[0]);
                WriteLe32(dp->LinkDescPoolVa, UKE_DP_MSDU_LINK_LIST_OFFSET + (i * UKE_DP_MSDU_LINK_ENTRY_STRIDE) + 4U, pair[1]);
            }
            UkeDpEncodeBuffAddrInfo(&reo0->RingVa[0], dp->LinkDescPoolIova, (UKE_DP_LINK_DESC_ID_START << 5U), UKE_DP_RBM_WBM_IDLE_DESC_LIST);
            *reo0->WbPtrVa = 16U;

            (void)UkeDpPollAndReplenish(dp);
            CHECK(dp->RxDeliveredCount == 2U &&
                  dp->RxDroppedErrCount == 1U &&
                  env.DpRxCbCount == 2U &&
                  env.DpRxLastLen == 40U &&
                  env.DpRxLastFrame[12] == 0x08U && env.DpRxLastFrame[13] == 0x00U &&
                  dp->RxBufRecycledCount == 3U &&
                  dp->LinkDescReturnedCount == 1U,
                  "REO_DST[0] delivers Eth2 + converts 802.3 SNAP, drops decrypt_err, recycles all 3 bufs & link desc");
        }

        /* 3b. QCA6750 WBM2SW_RELEASE[3] (0x83) RX classification & end-to-end delivery (EAPOL / MCBC ARP / drops) */
        {
            UINT32 d[8];
            UKE_DP_UMAC_RING *wbm3 = NULL;
            UKE_DP_LMAC_RING *bd = &dp->LmacRings[UKE_DP_LMAC_IDX_ERR_DST_0XBD];
            UINT32 prevDeliv = dp->RxDeliveredCount;
            UINT32 prevDrop  = dp->RxDroppedErrCount;
            UINT32 prevRecyc = dp->RxBufRecycledCount;
            UINT32 prevCb    = env.DpRxCbCount;
            UINT32 wbmIdx    = 0U;

            /* Pure classifier assertions matching stock qca_cld3_qca6750.ko dp_rx_wbm_err_process & dp_rx_process_rxdma_err */
            CHECK(UkeDpClassifyWbmRxDesc(NULL) == UKE_DP_RX_DELIVER_NONE, "WBM classifier NULL -> NONE");
            memset(d, 0, sizeof(d));
            d[2] = UKE_DP_WBM_REL_SRC_TQM;
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier TQM -> NONE");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0 << 26U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier REO/QUEUE_DESC_ADDR_0 -> ALL");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_REGULAR_2K_JUMP << 26U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier REO/2K_JUMP -> ALL");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_OOR << 26U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier REO/OOR -> ALL");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ROUTING_INST << 24U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier REO/ROUTING_INST -> ALL");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_PN_CHECK_FAILED << 26U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier REO/PN_CHECK_FAILED (11) -> NONE");
            d[2] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_BAR_2K_JUMP << 26U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier REO/BAR_2K_JUMP (6) -> NONE");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ROUTING_INST << 17U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier RXDMA/ROUTING_INST -> ALL");
            CHECK(UKE_DP_RXDMA_ERR_DECRYPT == 3U && UKE_DP_RXDMA_ERR_TKIP_MIC == 4U &&
                  UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME == 5U && UKE_DP_RXDMA_ERR_WIFI_PARSE == 8U &&
                  UKE_DP_RXDMA_ERR_UNAUTH_WDS == 17U,
                  "QCA6750 RXDMA error enum values match stock dp_rx_wbm_err_process / dp_rx_process_rxdma_err");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME << 19U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_EAPOL_ONLY, "WBM classifier RXDMA/UNENCRYPTED_ERR (5) -> EAPOL_ONLY");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_WIFI_PARSE << 19U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_ALL, "WBM classifier RXDMA/WIFI_PARSE (8) -> ALL");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_DECRYPT << 19U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier RXDMA/DECRYPT (3) -> NONE");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_TKIP_MIC << 19U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier RXDMA/TKIP_MIC (4) -> NONE");
            d[2] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_UNAUTH_WDS << 19U);
            CHECK(UkeDpClassifyWbmRxDesc(d) == UKE_DP_RX_DELIVER_NONE, "WBM classifier RXDMA/UNAUTH_WDS (17) -> NONE");

            /* REO_EXCEPTION (0x09) classifier matching stock hal_rx_get_reo_error_code_li & dp_rx_err_process */
            CHECK(UkeDpClassifyReoExcepDesc(NULL) == UKE_DP_RX_DELIVER_NONE, "REO_EXCEP classifier NULL -> NONE");
            memset(d, 0, sizeof(d));
            d[7] = (UKE_DP_REO_ERR_REGULAR_2K_JUMP << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_ALL, "REO_EXCEP classifier 2K_JUMP (5) -> ALL");
            d[7] = (UKE_DP_REO_ERR_OOR << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_ALL, "REO_EXCEP classifier OOR (7) -> ALL");
            d[7] = (UKE_DP_REO_ERR_2K_ERR_HANDLING_FLAG_SET << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_ALL, "REO_EXCEP classifier 2K_HANDLING (12) -> ALL");
            d[7] = (UKE_DP_REO_ERR_BAR_2K_JUMP << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_NONE, "REO_EXCEP classifier BAR_2K_JUMP (6) -> NONE");
            d[7] = (UKE_DP_REO_ERR_BAR_OOR << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_NONE, "REO_EXCEP classifier BAR_OOR (8) -> NONE");
            d[7] = (UKE_DP_REO_ERR_PN_CHECK_FAILED << 11U);
            CHECK(UkeDpClassifyReoExcepDesc(d) == UKE_DP_RX_DELIVER_NONE, "REO_EXCEP classifier PN_CHECK_FAILED (11) -> NONE");

            for (i = 0U; i < dp->UmacRingCount; ++i) {
                if (dp->UmacRings[i].RingId == (UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 3U)) {
                    wbm3 = &dp->UmacRings[i];
                    break;
                }
            }
            CHECK(wbm3 != NULL, "locate WBM2SW_RELEASE[3] (0x83)");
            if (wbm3 != NULL) {
                /* Buf 3: Unencrypted EAPOL M1 (0x888E, ETH2, L3HdrPad=2) via REO/QUEUE_DESC_ADDR_0 */
                UINT8 *b3 = b8->BufPoolVa + (3U * UKE_DP_RX_BUF_SIZE);
                memset(b3, 0, UKE_DP_RX_BUF_SIZE);
                WriteLe32(b3, UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF, (2U << 26U) | (1U << 28U) | (1U << 29U));
                WriteLe32(b3, UKE_DP_RX_TLV_MSDU_LEN_OFF, 113U);
                WriteLe32(b3, UKE_DP_RX_TLV_DECAP_FMT_OFF, (UKE_DP_RX_DECAP_ETHERNET << 8U));
                memcpy(b3 + 384U + 2U, kStaMac, 6U);
                memcpy(b3 + 384U + 2U + 6U, kTargetBssid, 6U);
                b3[384U + 2U + 12U] = 0x88U; b3[384U + 2U + 13U] = 0x8EU;
                b3[384U + 2U + 14U] = 0x02U; b3[384U + 2U + 15U] = 0x03U; /* 802.1X EAPOL-Key */

                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE), 4U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0 << 26U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 1U &&
                      env.DpRxCbCount == prevCb + 1U &&
                      env.DpRxLastLen == 113U &&
                      env.DpRxLastFrame[12] == 0x88U && env.DpRxLastFrame[13] == 0x8EU &&
                      dp->RxBufRecycledCount == prevRecyc + 1U,
                      "WBM2SW[3] REO/QUEUE_DESC_ADDR_0 delivers EAPOL M1 (ETH2+L3Pad=2) & recycles buf");

                /* Buf 4: Broadcast ARP (0x0806, IsMcbc=1, 802.3+LLC/SNAP) via REO/QUEUE_DESC_ADDR_0 */
                UINT8 *b4 = b8->BufPoolVa + (4U * UKE_DP_RX_BUF_SIZE);
                memset(b4, 0, UKE_DP_RX_BUF_SIZE);
                WriteLe32(b4, UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF, (1U << 25U) | (1U << 28U) | (1U << 29U));
                WriteLe32(b4, UKE_DP_RX_TLV_MSDU_LEN_OFF, 50U);
                WriteLe32(b4, UKE_DP_RX_TLV_DECAP_FMT_OFF, (UKE_DP_RX_DECAP_802_3 << 8U));
                memset(b4 + 384U, 0xFF, 6U);
                memcpy(b4 + 384U + 6U, kTargetBssid, 6U);
                b4[384U + 12U] = 0x00U; b4[384U + 13U] = 0x24U;
                b4[384U + 14U] = 0xAAU; b4[384U + 15U] = 0xAAU; b4[384U + 16U] = 0x03U;
                b4[384U + 17U] = 0x00U; b4[384U + 18U] = 0x00U; b4[384U + 19U] = 0x00U;
                b4[384U + 20U] = 0x08U; b4[384U + 21U] = 0x06U; /* ARP */

                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (4ULL * UKE_DP_RX_BUF_SIZE), 5U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0 << 26U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 2U &&
                      env.DpRxCbCount == prevCb + 2U &&
                      env.DpRxLastLen == 42U &&
                      env.DpRxLastFrame[0] == 0xFFU &&
                      env.DpRxLastFrame[12] == 0x08U && env.DpRxLastFrame[13] == 0x06U &&
                      dp->RxBufRecycledCount == prevRecyc + 2U,
                      "WBM2SW[3] REO/QUEUE_DESC_ADDR_0 converts & delivers broadcast ARP (802.3 SNAP -> Eth2)");

                /* Buf 5: Unencrypted EAPOL M3 via RXDMA/UNENCRYPTED_ERR (5), even if mpdu_end.decrypt_err=1 -> MUST deliver */
                UINT8 *b5 = b8->BufPoolVa + (5U * UKE_DP_RX_BUF_SIZE);
                memcpy(b5, b3, UKE_DP_RX_BUF_SIZE);
                WriteLe32(b5, UKE_DP_RX_TLV_MPDU_ERR_OFF, (1U << 12U)); /* decrypt_err bit must NOT block EAPOL on rxdma_err==5 */
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (5ULL * UKE_DP_RX_BUF_SIZE), 6U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME << 19U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 3U &&
                      env.DpRxCbCount == prevCb + 3U &&
                      env.DpRxLastFrame[12] == 0x88U && env.DpRxLastFrame[13] == 0x8EU &&
                      dp->RxBufRecycledCount == prevRecyc + 3U,
                      "WBM2SW[3] RXDMA/UNENCRYPTED_ERR (5) delivers EAPOL (0x888E) even if mpdu_end.decrypt_err=1");

                /* Buf 6: Spoofed unencrypted IPv4 (0x0800) via RXDMA/UNENCRYPTED_ERR (5) -> MUST drop */
                UINT8 *b6 = b8->BufPoolVa + (6U * UKE_DP_RX_BUF_SIZE);
                memcpy(b6, b3, UKE_DP_RX_BUF_SIZE);
                b6[384U + 2U + 12U] = 0x08U; b6[384U + 2U + 13U] = 0x00U; /* IPv4 */
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (6ULL * UKE_DP_RX_BUF_SIZE), 7U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME << 19U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 3U &&
                      dp->RxDroppedErrCount == prevDrop + 1U &&
                      env.DpRxCbCount == prevCb + 3U &&
                      dp->RxBufRecycledCount == prevRecyc + 4U,
                      "WBM2SW[3] RXDMA/UNENCRYPTED_ERR (5) drops non-EAPOL IPv4 & recycles buf");

                /* Buf 6 via RXDMA/WIFI_PARSE (8) -> MUST deliver (stock dp_rx_process_rxdma_err delivers err==8) */
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (6ULL * UKE_DP_RX_BUF_SIZE), 7U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_WIFI_PARSE << 19U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 4U &&
                      env.DpRxCbCount == prevCb + 4U &&
                      env.DpRxLastFrame[12] == 0x08U && env.DpRxLastFrame[13] == 0x00U &&
                      dp->RxBufRecycledCount == prevRecyc + 5U,
                      "WBM2SW[3] RXDMA/WIFI_PARSE (8) delivers valid Ethernet frame & recycles buf");

                /* Buf 7 & Buf 3 (valid Eth2 TLV): RXDMA/DECRYPT (3), RXDMA/TKIP_MIC (4), REO/PN_ERR (11) -> MUST NOT deliver */
                UINT8 *b7 = b8->BufPoolVa + (7U * UKE_DP_RX_BUF_SIZE);
                memcpy(b7, b3, UKE_DP_RX_BUF_SIZE);
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (7ULL * UKE_DP_RX_BUF_SIZE), 8U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_DECRYPT << 19U);
                wbmIdx++;
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (7ULL * UKE_DP_RX_BUF_SIZE), 8U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_RXDMA | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 17U) | (UKE_DP_RXDMA_ERR_TKIP_MIC << 19U);
                wbmIdx++;
                UkeDpEncodeBuffAddrInfo(&wbm3->RingVa[wbmIdx * 8U], b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE), 4U, UKE_DP_RX_BUF_RBM_QCA6750);
                wbm3->RingVa[wbmIdx * 8U + 2U] = UKE_DP_WBM_REL_SRC_REO | (UKE_DP_WBM_PUSH_REASON_ERR_DETECTED << 24U) | (UKE_DP_REO_ERR_PN_CHECK_FAILED << 26U);
                wbmIdx++;
                *wbm3->WbPtrVa = wbmIdx * 8U;
                (void)UkeDpPollAndReplenish(dp);
                CHECK(dp->RxDeliveredCount == prevDeliv + 4U &&
                      env.DpRxCbCount == prevCb + 4U &&
                      dp->RxBufRecycledCount == prevRecyc + 8U,
                      "WBM2SW[3] RXDMA/DECRYPT (3), TKIP_MIC (4), and REO/PN_CHECK_FAILED (11) drop & recycle bufs");

                /* REO_EXCEPTION (0x09) ring: delivers REGULAR_2K_JUMP (5) but drops BAR_2K_JUMP (6) */
                {
                    UKE_DP_UMAC_RING *reoEx = NULL;
                    for (i = 0U; i < dp->UmacRingCount; ++i) {
                        if (dp->UmacRings[i].RingId == UKE_DP_RING_ID_REO_EXCEPTION) {
                            reoEx = &dp->UmacRings[i];
                            break;
                        }
                    }
                    CHECK(reoEx != NULL, "locate REO_EXCEPTION (0x09)");
                    if (reoEx != NULL) {
                        UkeDpEncodeBuffAddrInfo(&reoEx->RingVa[0], b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE), 4U, UKE_DP_RX_BUF_RBM_QCA6750);
                        reoEx->RingVa[7] = (UKE_DP_REO_ERR_REGULAR_2K_JUMP << 11U);
                        UkeDpEncodeBuffAddrInfo(&reoEx->RingVa[reoEx->EntrySizeDwords], b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE), 4U, UKE_DP_RX_BUF_RBM_QCA6750);
                        reoEx->RingVa[reoEx->EntrySizeDwords + 7U] = (UKE_DP_REO_ERR_BAR_2K_JUMP << 11U);
                        *reoEx->WbPtrVa = reoEx->EntrySizeDwords * 2U;
                        (void)UkeDpPollAndReplenish(dp);
                        CHECK(dp->RxDeliveredCount == prevDeliv + 5U &&
                              env.DpRxCbCount == prevCb + 5U &&
                              dp->RxBufRecycledCount == prevRecyc + 10U,
                              "REO_EXCEPTION (0x09) delivers REGULAR_2K_JUMP (5) & drops BAR_2K_JUMP (6)");
                    }
                }

                /* RXDMA_ERR_DST (0xBD) NEVER delivers even if buffer contains valid Eth2 TLV, only recycles */
                {
                    UINT32 bdRing[16];
                    volatile UINT32 bdHp = 0U;
                    volatile UINT32 bdTp = 0U;
                    memset(bdRing, 0, sizeof(bdRing));
                    bd->RingId          = UKE_DP_RING_ID_RXDMA_ERR_DST0;
                    bd->IsDst           = 1U;
                    bd->NumEntries      = 2U;
                    bd->EntrySizeDwords = 8U;
                    bd->RingSizeDwords  = 16U;
                    bd->RingVa          = bdRing;
                    bd->HpAddrVa        = &bdHp;
                    bd->TpAddrVa        = &bdTp;
                    bd->SwTpDwords      = 0U;
                    UkeDpEncodeBuffAddrInfo(&bdRing[0], b8->BufPoolIova + (3ULL * UKE_DP_RX_BUF_SIZE), 4U, UKE_DP_RX_BUF_RBM_QCA6750);
                    bdHp = 8U;
                    (void)UkeDpPollAndReplenish(dp);
                    CHECK(dp->RxDeliveredCount == prevDeliv + 5U &&
                          env.DpRxCbCount == prevCb + 5U &&
                          dp->ErrDstDrainedCount == 1U &&
                          bdTp == 8U &&
                          dp->RxBufRecycledCount == prevRecyc + 11U,
                          "RXDMA_ERR_DST (0xBD) never delivers RX frames, only recycles");
                    memset(bd, 0, sizeof(*bd));
                }
            }
        }
    }

    /* 4. HTT_T2H_MSG_TYPE_PEER_MAP / V2 (0x1E) / V3 (0x2B) & PEER_UNMAP_V2 (0x1F)
     *    Verified verbatim against stock qca_cld3_qca6750.ko dp_htt_t2h_msg_handler:
     *    PEER_MAP_V2: ast_idx[0] at +10, ast_hash at +12 (NOT +16/+20 which are ast_idx[1..2]!) */
    {
        UINT8 pm[28];
        UINT8 pu[8];
        UKE_DP_PEER_ENTRY pe;
        memset(pm, 0, sizeof(pm));
        WriteLe32(pm, 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 | (0U << 8U) | (0x0042U << 16U));
        memcpy(pm + 4U, kTargetBssid, 6U);
        WriteLe16(pm, 10U, 0x012AU); /* ast_idx[0] = primary AST index */
        WriteLe16(pm, 12U, 0x007BU); /* ast_hash */
        WriteLe16(pm, 16U, 0x0000U); /* ast_idx[1] = 0 on single-link STA */
        WriteLe16(pm, 20U, 0x0000U); /* ast_idx[2] = 0 */
        UkeDpProcessHttT2hMsg(dp, pm, 16U); /* 16-byte V2 must be accepted */
        CHECK(dp->PeerMapCount == 1U &&
              UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0042U && pe.AstIdx == 0x012AU && pe.AstHash == 0x007BU,
              "HTT PEER_MAP_V2 reads primary ast_idx[0] at +10 and ast_hash at +12");

        /* Also verify PEER_MAP_V3 (0x2B): ast_idx at +12[15:0], ast_hash at +12[19:16] */
        memset(pm, 0, sizeof(pm));
        WriteLe32(pm, 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V3 | (0U << 8U) | (0x0043U << 16U));
        memcpy(pm + 4U, kTargetBssid, 6U);
        WriteLe32(pm, 12U, 0x00000333U | (0x0DU << 16U));
        UkeDpProcessHttT2hMsg(dp, pm, 20U);
        CHECK(dp->PeerMapCount == 2U &&
              UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0043U && pe.AstIdx == 0x0333U && pe.AstHash == 0x000DU,
              "HTT PEER_MAP_V3 reads ast_idx at +12[15:0] and ast_hash at +12[19:16]");

        memset(pu, 0, sizeof(pu));
        WriteLe32(pu, 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2 | (0U << 8U) | (0x0043U << 16U));
        UkeDpProcessHttT2hMsg(dp, pu, sizeof(pu));
        CHECK(dp->PeerUnmapCount == 1U &&
              UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) == 0,
              "HTT PEER_UNMAP_V2 removes peer entry");
    }

    /* 5. Full STA WMI Connect -> Install PTK/GTK -> Authorize -> Disconnect */
    memset(wmi, 0, sizeof(*wmi));
    wmi->Ce                    = &ce;
    wmi->WmiEpId               = 2U;
    wmi->HttEpId               = 1U;
    wmi->WmiMaxMsgSize         = 2040U;
    wmi->CreditSize            = 2176U;
    wmi->WmiTxCredits          = 2U;
    wmi->WmiTxCreditsPerMaxMsg = 1U;
    wmi->WmiReadyReceived      = 1U;
    wmi->VdevCreated           = 1U;
    memcpy(wmi->MacAddr, kStaMac, 6U);
    wmi->Ops.GetTimeUs         = MockS1GetTimeUs;
    wmi->Ops.DelayUs           = MockS1DelayUs;
    wmi->Ops.OnPollTick        = MockS1OnPollTick;
    wmi->Ops.OnMgmtRxFrame     = MockS1OnMgmtRx;
    wmi->Ops.AllocMgmtTxDma    = MockS1AllocMgmtTxDma;
    wmi->Ops.FreeMgmtTxDma     = MockS1FreeMgmtTxDma;
    wmi->Ops.OnHttT2h          = MockS1OnHttT2h;
    wmi->Ops.UserCtx           = &env;

    /* 4b. Regression test: CE1 HTT T2H PEER_MAP_V2 / V3 / UNMAP_V2 drained via UkeWmiPumpRxOnce
     *     (PauseCe1Drain == 0U) must forward payloads to dp->Peers[] AND still parse HTC credit trailers */
    {
        UINT8 ce1Pkt[48];
        UKE_DP_PEER_ENTRY pe;
        UINT32 prevCredits = wmi->WmiTxCredits;
        UINT32 prevMapCnt  = dp->PeerMapCount;

        /* Case A: CE1 PEER_MAP_V2 (16B) + piggybacked HTC credit trailer (8B: +1 credit for WmiEpId=2) */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 1U; /* HttEpId */
        ce1Pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
        WriteLe16(ce1Pkt, 2U, 24U); /* 16B PEER_MAP_V2 + 8B trailer */
        ce1Pkt[4] = 8U; /* trailerLen */
        WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 | (0U << 8U) | (0x0055U << 16U));
        memcpy(ce1Pkt + 8U + 4U, kTargetBssid, 6U);
        WriteLe16(ce1Pkt, 8U + 10U, 0x01AAU); /* ast_idx[0] */
        WriteLe16(ce1Pkt, 8U + 12U, 0x0009U); /* ast_hash */
        /* HTC trailer at offset 8 + 16 = 24: recordId=0x01 (CREDITS), len=4, {ep=2, credits=1, rsv=0} */
        ce1Pkt[24] = UKE_HTC_RECORD_CREDITS;
        ce1Pkt[25] = 4U;
        ce1Pkt[28] = 2U; /* WmiEpId */
        ce1Pkt[29] = 1U; /* +1 credit */

        wmi->PauseCe1Drain = 0U;
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 32U, 1U);
        (void)UkeWmiPumpRxOnce(wmi);
        CHECK(wmi->Ce1DrainedCount == 1U &&
              wmi->WmiTxCredits == prevCredits + 1U &&
              dp->PeerMapCount == prevMapCnt + 1U &&
              UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0055U && pe.AstIdx == 0x01AAU && pe.AstHash == 0x0009U && pe.VdevId == 0U,
              "UkeWmiPumpRxOnce CE1 drain parses HTC credit trailer AND populates dp->Peers[] via PEER_MAP_V2");

        /* Case B: CE1 PEER_MAP_V3 (20B, no trailer) updates peer via UkeWmiPumpRxOnce */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 1U;
        WriteLe16(ce1Pkt, 2U, 20U);
        WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V3 | (0U << 8U) | (0x0056U << 16U));
        memcpy(ce1Pkt + 8U + 4U, kTargetBssid, 6U);
        WriteLe32(ce1Pkt, 8U + 12U, 0x000002BBU | (0x0CU << 16U));
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 28U, 1U);
        (void)UkeWmiPumpRxOnce(wmi);
        CHECK(UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0056U && pe.AstIdx == 0x02BBU && pe.AstHash == 0x000CU,
              "UkeWmiPumpRxOnce CE1 drain populates dp->Peers[] via PEER_MAP_V3");

        /* Case C: CE1 credit-only packet & EP0 packet must NOT corrupt dp->Peers[] */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 1U;
        ce1Pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
        WriteLe16(ce1Pkt, 2U, 8U);
        ce1Pkt[4] = 8U;
        ce1Pkt[8] = UKE_HTC_RECORD_CREDITS;
        ce1Pkt[9] = 4U;
        ce1Pkt[12] = 2U;
        ce1Pkt[13] = 1U;
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 16U, 1U);
        /* EP0 control packet on CE1 must be ignored by OnHttT2h */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 0U; /* EP0 */
        WriteLe16(ce1Pkt, 2U, 8U);
        WriteLe32(ce1Pkt, 8U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2 | (0x0056U << 16U));
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 16U, 0U);
        (void)UkeWmiPumpRxOnce(wmi);
        CHECK(wmi->WmiTxCredits == prevCredits + 2U &&
              UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0056U,
              "CE1 credit-only & EP0 frames do not corrupt dp->Peers[]");

        /* Case D: CE1 PEER_MAP_V2 with short 2-byte trailer (tLen=2 < 4) must STILL forward payload */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 1U;
        ce1Pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
        WriteLe16(ce1Pkt, 2U, 18U); /* 16B PEER_MAP_V2 + 2B short trailer */
        ce1Pkt[4] = 2U;
        WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 | (0U << 8U) | (0x0057U << 16U));
        memcpy(ce1Pkt + 8U + 4U, kTargetBssid, 6U);
        WriteLe16(ce1Pkt, 8U + 10U, 0x01CCU);
        WriteLe16(ce1Pkt, 8U + 12U, 0x000EU);
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 26U, 1U);
        (void)UkeWmiPumpRxOnce(wmi);
        CHECK(UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
              pe.PeerId == 0x0057U && pe.AstIdx == 0x01CCU && pe.AstHash == 0x000EU,
              "UkeWmiPumpRxOnce CE1 drain forwards PEER_MAP_V2 even with short (<4B) HTC trailer");

        /* Case E: Burst of 12 CE1 packets with piggybacked credits drains completely in one UkeWmiPumpRxOnce */
        {
            UINT32 b;
            UINT32 creditsBefore = wmi->WmiTxCredits;
            for (b = 0U; b < 12U; ++b) {
                memset(ce1Pkt, 0, sizeof(ce1Pkt));
                ce1Pkt[0] = 1U;
                ce1Pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
                WriteLe16(ce1Pkt, 2U, 24U);
                ce1Pkt[4] = 8U;
                WriteLe32(ce1Pkt, 8U + 0U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 | (0U << 8U) | ((0x0060U + b) << 16U));
                memcpy(ce1Pkt + 8U + 4U, kTargetBssid, 6U);
                WriteLe16(ce1Pkt, 8U + 10U, (UINT16)(0x0200U + b));
                WriteLe16(ce1Pkt, 8U + 12U, 0x0005U);
                ce1Pkt[24] = UKE_HTC_RECORD_CREDITS;
                ce1Pkt[25] = 4U;
                ce1Pkt[28] = 2U;
                ce1Pkt[29] = 1U;
                MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 32U, 1U);
            }
            (void)UkeWmiPumpRxOnce(wmi);
            CHECK(wmi->WmiTxCredits == creditsBefore + 12U &&
                  UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) != 0 &&
                  pe.PeerId == 0x006BU && pe.AstIdx == 0x020BU,
                  "UkeWmiPumpRxOnce drains >8 (12) CE1 HTT+credit packets in a single burst without credit loss");
        }

        /* Case F: CE1 PEER_UNMAP_V2 removes peer via UkeWmiPumpRxOnce */
        memset(ce1Pkt, 0, sizeof(ce1Pkt));
        ce1Pkt[0] = 1U;
        WriteLe16(ce1Pkt, 2U, 8U);
        WriteLe32(ce1Pkt, 8U, (UINT32)UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2 | (0U << 8U) | (0x006BU << 16U));
        MockFwInjectRx(&ce, 1U, &env.Ce1InjectSlot, ce1Pkt, 16U, 1U);
        (void)UkeWmiPumpRxOnce(wmi);
        CHECK(UkeDpLookupPeerByMac(dp, kTargetBssid, &pe) == 0,
              "UkeWmiPumpRxOnce CE1 drain processes PEER_UNMAP_V2 and removes peer");

        /* Restore initial WmiTxCredits for the subsequent STA Connect test */
        wmi->WmiTxCredits = prevCredits;
    }

    {
        UKE_WMI_STA_CONNECT_PARAMS cp;
        UKE_WMI_STA_CONNECT_RESULT cr;
        UKE_WMI_INSTALL_KEY_PARAMS kp;
        memset(&cp, 0, sizeof(cp));
        cp.VdevId         = 0U;
        memcpy(cp.Bssid, kTargetBssid, 6U);
        cp.SsidLen        = 11U;
        memcpy(cp.Ssid, "Xiaomi_F29F", 11U);
        cp.IsProtected    = 1U;
        cp.ChanFreqMhz    = 2412U;
        cp.BeaconInterval = 100U;
        cp.CapInfo        = 0x0431U;
        cp.RsnIeLen       = (UINT16)sizeof(kRsnIe);
        memcpy(cp.RsnIe, kRsnIe, sizeof(kRsnIe));
        cp.TimeoutMs      = 2000U;

        rc = UkeWmiConnectSta(wmi, &cp, &cr);
        CHECK(rc == UKE_WMI_OK, "UkeWmiConnectSta rc == UKE_WMI_OK");
        {
            UKE_DP_PEER_ENTRY connPeer;
            CHECK(UkeDpLookupPeerByMac(dp, kTargetBssid, &connPeer) != 0 &&
                  connPeer.PeerId == 0x0077U && connPeer.AstIdx == 0x01C3U && connPeer.AstHash == 0x000AU,
                  "UkeWmiConnectSta end-to-end populates dp->Peers[] from CE1 PEER_MAP_V2 after WMI_PEER_CREATE");
        }
        CHECK(wmi->ConnectCaptureActive == 0U && wmi->ConnectedChanFreqMhz == 2412U,
              "UkeWmiConnectSta resets ConnectCaptureActive and records ConnectedChanFreqMhz");
        CHECK(cr.AuthStatus == 0U && cr.AssocStatus == 0U && cr.AssocId == 7U,
              "UkeWmiConnectSta AuthStatus=0 AssocStatus=0 AssocId=7");
        CHECK(cr.AssocReqIeLen > 40U && cr.AssocRespIeLen == 10U,
              "UkeWmiConnectSta AssocReq/AssocResp IE lengths");
        CHECK(env.PeerCreateSeen == 1U && env.VdevStartSeen == 1U &&
              env.MgmtTxAuthSeen == 1U && env.MgmtTxAssocSeen == 1U &&
              env.PeerAssocSeen == 1U && env.VdevUpSeen == 1U &&
              env.MgmtRxCbCount == 2U && wmi->MgmtTxCompCount == 2U,
              "UkeWmiConnectSta completes full PeerCreate->VdevStart->Auth->Assoc->PeerAssoc->VdevUp");

        /* Install PTK + GTK + Authorize peer */
        memset(&kp, 0, sizeof(kp));
        kp.VdevId    = 0U;
        memcpy(kp.PeerMac, kTargetBssid, 6U);
        kp.KeyLen    = 16U;
        kp.KeyIndex  = 0U;
        kp.KeyFlags  = UKE_WMI_KEY_FLAG_PAIRWISE;
        kp.KeyCipher = UKE_WMI_CIPHER_AES_CCM;
        memset(kp.KeyData, 0x5A, 16U);
        CHECK(UKE_WMI_KEY_FLAG_PAIRWISE == 0x00U &&
              UKE_WMI_KEY_FLAG_GROUP == 0x01U &&
              UKE_WMI_KEY_FLAG_TX_USAGE == 0x02U &&
              UKE_WMI_KEY_FLAG_RX_USAGE == 0x04U,
              "QCA6750 WMI key_flags match target_if_crypto_set_key (PTK=0x00, GTK=0x01)");
        CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK &&
              ReadLe32(wmi->CmdScratch, 20U) == 0x00U, "Install PTK AES-CCMP-128 (KeyFlags=0x00)");
        MockS1ProcessCe3(&env);

        kp.KeyIndex  = 1U;
        kp.KeyFlags  = UKE_WMI_KEY_FLAG_GROUP;
        CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK &&
              ReadLe32(wmi->CmdScratch, 20U) == 0x01U, "Install GTK AES-CCMP-128 (KeyFlags=0x01)");
        MockS1ProcessCe3(&env);
        {
            UINT8 keyComp[28];
            memset(keyComp, 0, sizeof(keyComp));
            WriteLe32(keyComp, 0U, UKE_WMITLV_SET_HDR(0x0061U, 24U));
            WriteLe32(keyComp, 4U, 0U);
            WriteLe32(keyComp, 16U, 1U);
            WriteLe32(keyComp, 20U, UKE_WMI_KEY_FLAG_GROUP);
            WriteLe32(keyComp, 24U, 0U);
            MockS1InjectWmiEvt(&env, UKE_WMI_VDEV_INSTALL_KEY_COMP_EVTID, keyComp, sizeof(keyComp));
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            CHECK(wmi->KeyInstallCompCount == 1U && wmi->LastKeyCompIdx == 1U &&
                  wmi->LastKeyCompFlags == 1U && wmi->LastKeyCompStatus == 0U,
                  "WMI_VDEV_INSTALL_KEY_COMP_EVTID (0x5003) parsed cleanly");
        }
        CHECK(UkeWmiSendPeerSetParam(wmi, 0U, kTargetBssid, UKE_WMI_PEER_PARAM_AUTHORIZE, 1U) == UKE_WMI_OK,
              "Authorize AP peer (WMI_PEER_AUTHORIZE=0x03)");
        MockS1ProcessCe3(&env);
        CHECK(env.InstallKeySeen == 2U && env.PeerAuthSeen == 1U, "PTK + GTK + Authorize verified on wire");

        /* Disconnect STA */
        CHECK(UkeWmiDisconnectSta(wmi, 0U, kTargetBssid, 3U) == UKE_WMI_OK, "UkeWmiDisconnectSta rc == OK");
        MockS1ProcessCe3(&env);
        (void)UkeWmiPumpRxOnce(wmi);
        {
            UKE_DP_PEER_ENTRY connPeer;
            CHECK(UkeDpLookupPeerByMac(dp, kTargetBssid, &connPeer) == 0,
                  "UkeWmiDisconnectSta + CE1 PEER_UNMAP_V2 removes AP peer from dp->Peers[]");
        }
        CHECK(env.MgmtTxDeauthSeen == 1U && env.VdevDownSeen == 1U &&
              env.VdevStopSeen == 1U && env.PeerDeleteSeen == 1U,
              "UkeWmiDisconnectSta completes Deauth->VdevStop->PeerDelete->VdevDown");

        /* Negative edge case: Auth rejected (status=13) triggers clean rollback (VdevStop + PeerDelete) */
        env.ForceAuthStatus = 13U;
        rc = UkeWmiConnectSta(wmi, &cp, &cr);
        MockS1ProcessCe3(&env);
        CHECK(rc == UKE_WMI_ERR_AUTH_REJECTED &&
              cr.AuthStatus == 13U &&
              env.VdevStopSeen == 2U &&
              env.PeerDeleteSeen == 2U,
              "UkeWmiConnectSta auth rejection returns UKE_WMI_ERR_AUTH_REJECTED and rolls back VDEV+Peer");
        env.ForceAuthStatus = 0U;

        /* Negative edge case: Assoc rejected (status=17) triggers clean rollback */
        env.ForceAssocStatus = 17U;
        rc = UkeWmiConnectSta(wmi, &cp, &cr);
        MockS1ProcessCe3(&env);
        CHECK(rc == UKE_WMI_ERR_ASSOC_REJECTED &&
              cr.AssocStatus == 17U &&
              env.VdevStopSeen == 3U &&
              env.PeerDeleteSeen == 3U,
              "UkeWmiConnectSta assoc rejection returns UKE_WMI_ERR_ASSOC_REJECTED and rolls back VDEV+Peer");
        env.ForceAssocStatus = 0U;

        /* Regression test: Auth response addressed to DIFFERENT STA MAC (Addr1 != ctx->MacAddr) must be ignored */
        {
            UINT8 foreignAuth[30];
            memset(foreignAuth, 0, sizeof(foreignAuth));
            WriteLe16(foreignAuth, 0U, 0x00B0U);
            foreignAuth[4] = 0xDE; foreignAuth[5] = 0xAD; foreignAuth[6] = 0xBE;
            foreignAuth[7] = 0xEF; foreignAuth[8] = 0x00; foreignAuth[9] = 0x09; /* other STA */
            memcpy(foreignAuth + 10U, kTargetBssid, 6U);
            memcpy(foreignAuth + 16U, kTargetBssid, 6U);
            WriteLe16(foreignAuth, 24U, 0U);
            WriteLe16(foreignAuth, 26U, 2U);
            WriteLe16(foreignAuth, 28U, 13U); /* rejected for other STA */
            memcpy(wmi->ConnectTargetBssid, kTargetBssid, 6U);
            wmi->ConnectCaptureActive = 1U;
            wmi->MgmtRxAuthReceived   = 0U;
            MockS1InjectMgmtRx(&env, foreignAuth, sizeof(foreignAuth), 2412U);
            (void)UkeWmiPumpRxOnce(wmi);
            CHECK(wmi->MgmtRxAuthReceived == 0U,
                  "Auth response addressed to foreign STA MAC is NOT captured");
            wmi->ConnectCaptureActive = 0U;
        }

        /* Regression test: IsMfp = 1 wires PMF flag in VDEV_START and PEER_ASSOC, and TKIP MIC lengths */
        {
            cp.IsMfp = 1U;
            rc = UkeWmiConnectSta(wmi, &cp, &cr);
            CHECK(rc == UKE_WMI_OK &&
                  wmi->ConnectCaptureActive == 0U &&
                  (env.LastVdevStartFlags & 0x02U) != 0U &&
                  (env.LastPeerAssocFlags & UKE_WMI_PEER_FLAG_PMF) != 0U,
                  "UkeWmiConnectSta with IsMfp=1 wires PMF flag in VDEV_START and PEER_ASSOC");
            memset(&kp, 0, sizeof(kp));
            kp.VdevId      = 0U;
            memcpy(kp.PeerMac, kTargetBssid, 6U);
            kp.KeyLen      = 32U;
            kp.KeyTxMicLen = 8U;
            kp.KeyRxMicLen = 8U;
            kp.KeyIndex    = 1U;
            kp.KeyFlags    = UKE_WMI_KEY_FLAG_GROUP;
            kp.KeyCipher   = UKE_WMI_CIPHER_TKIP;
            memset(kp.KeyData, 0x33, 32U);
            CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK &&
                  ReadLe32(wmi->CmdScratch, 84U) == 32U &&
                  ReadLe32(wmi->CmdScratch, 88U) == 8U &&
                  ReadLe32(wmi->CmdScratch, 92U) == 8U,
                  "UkeWmiSendInstallKey encodes TKIP KeyLen=32, KeyTxMicLen=8, KeyRxMicLen=8");
            MockS1ProcessCe3(&env);
            cp.IsMfp = 0U;
        }

        /* A STOPPED from a previous operation cannot authorize peer deletion. */
        {
            UINT32 deletes = env.PeerDeleteSeen;
            env.DropStopResponse = 1U;
            wmi->VdevStoppedReceived = 1U;
            rc = UkeWmiDisconnectSta(wmi, 0U, kTargetBssid, 3U);
            MockS1ProcessCe3(&env);
            CHECK(rc == UKE_WMI_ERR_VDEV_STOP_TIMEOUT && env.PeerDeleteSeen == deletes,
                  "disconnect propagates a missing STOPPED before peer delete");
        }
        /* Invalid arg checks */
        CHECK(UkeWmiSendInstallKey(wmi, NULL) == UKE_WMI_ERR_INVALID_ARG &&
              UkeDpTransmitEthFrame(dp, 0U, NULL, 0U, 7U, 0U, 0U, 0U, NULL) == UKE_DP_ERR_INVALID_ARG &&
              UkeDpParseRxTlv6750(NULL, 0U, NULL) == 0,
              "Stage 1 invalid-argument rejection checks");
    }

    UkeDpTeardown(dp);
    UkeCeTeardown(&ce);
    free(bar); free(cePool); free(dpPool); free(wmi); free(dp);
}

static void TestStage2WifiCxHelpers(void)
{
    UINT32 ch = 0U;
    UINT32 band = 0U;
    UINT8 rsn[32];
    UINT32 rsnLen = 0U;
    UKE_WIFI_BSS_CACHE *cache = (UKE_WIFI_BSS_CACHE *)calloc(1, sizeof(UKE_WIFI_BSS_CACHE));
    UKE_WIFI_RX_RING *ring = (UKE_WIFI_RX_RING *)calloc(1, sizeof(UKE_WIFI_RX_RING));
    const UKE_WIFI_BSS_ENTRY *best;
    UINT8 mgmt[128];
    UINT8 eth[64];
    UINT8 popBuf[64];
    UINT32 popLen = 0U;
    UINT32 i;

    CHECK(cache != NULL && ring != NULL, "Stage2 alloc BSS cache and RX ring");

    /* 1. Frequency <-> Channel & Band mapping (including Xiaomi_F29F 2412 MHz ch 1 & 5320 MHz ch 64) */
    CHECK(UkeWifiFreqToChannelAndBand(2412U, &ch, &band) == 1 && ch == 1U && band == UKE_WIFI_BAND_ID_2400, "2412 MHz -> ch 1, 2.4G");
    CHECK(UkeWifiFreqToChannelAndBand(2472U, &ch, &band) == 1 && ch == 13U && band == UKE_WIFI_BAND_ID_2400, "2472 MHz -> ch 13, 2.4G");
    CHECK(UkeWifiFreqToChannelAndBand(2484U, &ch, &band) == 1 && ch == 14U && band == UKE_WIFI_BAND_ID_2400, "2484 MHz -> ch 14, 2.4G");
    CHECK(UkeWifiFreqToChannelAndBand(5320U, &ch, &band) == 1 && ch == 64U && band == UKE_WIFI_BAND_ID_5000, "5320 MHz -> ch 64, 5G");
    CHECK(UkeWifiFreqToChannelAndBand(5745U, &ch, &band) == 1 && ch == 149U && band == UKE_WIFI_BAND_ID_5000, "5745 MHz -> ch 149, 5G");
    CHECK(UkeWifiFreqToChannelAndBand(2413U, &ch, &band) == 0 && ch == 0U && band == UKE_WIFI_BAND_ID_UNKNOWN, "reject non-5MHz freq");
    CHECK(UkeWifiFreqToChannelAndBand(0U, &ch, &band) == 0, "reject 0 MHz");
    CHECK(UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, 1U) == 2412U, "ch 1 -> 2412");
    CHECK(UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, 14U) == 2484U, "ch 14 -> 2484");
    CHECK(UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, 64U) == 5320U, "ch 64 -> 5320");
    CHECK(UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_UNKNOWN, 1U) == 0U, "unknown band -> 0");

    /* 2. RSSI -> LinkQuality boundaries */
    CHECK(UkeWifiRssiToLinkQuality(-120) == 0U, "RSSI -120 -> 0");
    CHECK(UkeWifiRssiToLinkQuality(-100) == 0U, "RSSI -100 -> 0");
    CHECK(UkeWifiRssiToLinkQuality(-75) == 50U, "RSSI -75 -> 50");
    CHECK(UkeWifiRssiToLinkQuality(-50) == 100U, "RSSI -50 -> 100");
    CHECK(UkeWifiRssiToLinkQuality(-20) == 100U, "RSSI -20 -> 100");

    /* 3. RSN IE builder & parser (with & without MFP, plus WPA2/WPA3 transition PSK+SAE) */
    CHECK(UkeWifiBuildWpa2CcmpRsnIe(0U, rsn, sizeof(rsn), &rsnLen) == 1 && rsnLen == 22U, "WPA2-PSK RSN IE is 22 B");
    CHECK(rsn[0] == 0x30U && rsn[1] == 0x14U && rsn[20] == 0x00U, "RSN IE no-MFP header & caps");
    {
        UINT32 sec = UkeWifiParseRsnSecFlags(rsn, rsnLen);
        CHECK((sec & UKE_WIFI_BSS_SEC_RSN_CCMP) != 0U && (sec & UKE_WIFI_BSS_SEC_RSN_PSK) != 0U &&
              (sec & UKE_WIFI_BSS_SEC_RSN_MFP_CAP) == 0U && (sec & UKE_WIFI_BSS_SEC_RSN_SAE) == 0U,
              "parse built WPA2-PSK CCMP RSN IE");
    }
    CHECK(UkeWifiBuildWpa2CcmpRsnIe(1U, rsn, sizeof(rsn), &rsnLen) == 1 && rsn[20] == 0x80U, "RSN IE with MFPC bit 7");
    CHECK((UkeWifiParseRsnSecFlags(rsn, rsnLen) & UKE_WIFI_BSS_SEC_RSN_MFP_CAP) != 0U, "parse MFPC bit");
    CHECK(UkeWifiBuildWpa2CcmpRsnIe(0U, rsn, 10U, &rsnLen) == 0 && rsnLen == 0U, "reject too-small RSN buffer");
    {
        /* WPA2/WPA3 transition RSN IE: CCMP + AKM[2] = PSK(02) + SAE(08) + MFPC */
        static const UINT8 kTransRsn[26] = {
            0x30U, 0x18U, 0x01U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
            0x02U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x02U, 0x00U, 0x0FU, 0xACU, 0x08U,
            0x80U, 0x00U
        };
        UINT32 sec = UkeWifiParseRsnSecFlags(kTransRsn, sizeof(kTransRsn));
        CHECK((sec & UKE_WIFI_BSS_SEC_RSN_CCMP) != 0U && (sec & UKE_WIFI_BSS_SEC_RSN_PSK) != 0U &&
              (sec & UKE_WIFI_BSS_SEC_RSN_SAE) != 0U && (sec & UKE_WIFI_BSS_SEC_RSN_MFP_CAP) != 0U,
              "parse WPA2/WPA3 transition RSN IE (PSK+SAE+CCMP+MFPC)");
        CHECK(UkeWifiParseRsnSecFlags(kTransRsn, 6U) == 0U, "reject truncated RSN IE");
    }

    /* 4. BSS Cache: Beacon & ProbeResp upsert, 24 B MAC header stripping, BSSID dedup, eviction, best match */
    UkeWifiBssCacheReset(cache);
    {
        static const UINT8 kBssid24[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFEU };
        static const UINT8 kBssid50[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFFU };
        static const UINT8 kSsid[11]   = { 'X','i','a','o','m','i','_','F','2','9','F' };
        UINT32 pos;

        /* Build 2.4 GHz Beacon for Xiaomi_F29F (RSSI -58) */
        memset(mgmt, 0, sizeof(mgmt));
        mgmt[0] = 0x80U; /* Beacon */
        memcpy(mgmt + 16U, kBssid24, 6U);
        mgmt[24U + 8U]  = 100U; /* BeaconInterval = 100 */
        mgmt[24U + 10U] = 0x31U; /* ESS + Privacy */
        pos = 36U;
        mgmt[pos++] = UKE_WIFI_IE_SSID;
        mgmt[pos++] = 11U;
        memcpy(mgmt + pos, kSsid, 11U);
        pos += 11U;
        memcpy(mgmt + pos, rsn, 22U);
        pos += 22U;

        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, pos, 2412U, -58, 1000ULL) == 1, "upsert 2.4G Beacon");
        CHECK(cache->Count == 1U && cache->Entries[0].BeaconBodyLen == (pos - 24U) &&
              cache->Entries[0].ProbeRespBodyLen == 0U && cache->Entries[0].Channel == 1U,
              "Beacon body stripped 24B MAC header cleanly");

        /* Upsert ProbeResp for same 2.4G BSSID -> dedupes & populates ProbeRespBody */
        mgmt[0] = 0x50U; /* ProbeResp */
        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, pos, 2412U, -56, 2000ULL) == 1, "upsert 2.4G ProbeResp");
        CHECK(cache->Count == 1U && cache->Entries[0].ProbeRespBodyLen == (pos - 24U) &&
              cache->Entries[0].RssiDbm == -56, "same BSSID deduped and ProbeResp populated");

        /* Upsert 5 GHz Beacon for Xiaomi_F29F (stronger RSSI -48 on ch 64 / 5320 MHz) */
        mgmt[0] = 0x80U;
        memcpy(mgmt + 16U, kBssid50, 6U);
        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, pos, 5320U, -48, 3000ULL) == 1, "upsert 5G Beacon");
        CHECK(cache->Count == 2U, "two distinct BSSIDs cached");

        /* Non-Beacon/ProbeResp (e.g. Auth 0xB0) ignored by BSS cache */
        mgmt[0] = 0xB0U;
        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, pos, 5320U, -40, 4000ULL) == 0, "Auth frame ignored by BSS cache");

        /* FindBest prefers strongest RSSI (5 GHz -48 over 2.4 GHz -56) */
        best = UkeWifiBssCacheFindBest(cache, kSsid, 11U, NULL, 0U);
        CHECK(best != NULL && memcmp(best->Bssid, kBssid50, 6U) == 0 && best->FreqMhz == 5320U,
              "FindBest selects strongest Xiaomi_F29F BSSID (5 GHz ch 64)");

        /* FindBest honors AllowedBSSID filter */
        {
            UINT8 allow[1][6];
            memcpy(allow[0], kBssid24, 6U);
            best = UkeWifiBssCacheFindBest(cache, kSsid, 11U, (const UINT8 (*)[6])allow, 1U);
            CHECK(best != NULL && memcmp(best->Bssid, kBssid24, 6U) == 0 && best->FreqMhz == 2412U,
                  "FindBest honors AllowedBSSIDs filter");
        }

        /* Cache eviction when exceeding 64 entries */
        mgmt[0] = 0x80U;
        for (i = 0U; i < 70U; ++i) {
            mgmt[16] = 0xAAU; mgmt[17] = 0xBBU; mgmt[18] = 0xCCU;
            mgmt[19] = 0x00U; mgmt[20] = 0x01U; mgmt[21] = (UINT8)i;
            CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, pos, 2412U, -90 + (INT32)(i % 30U), 5000ULL + i) == 1,
                  "upsert eviction stress");
        }
        CHECK(cache->Count == UKE_WIFI_BSS_MAX_ENTRIES, "BSS cache capped at 64 entries");

        /* Regression test: oversized >1024 B Beacon trims cleanly on an 802.11 IE boundary */
        {
            UINT8 *bigBcn = (UINT8 *)calloc(1, 1300U);
            UINT32 bpos = 36U;
            UINT32 k;
            CHECK(bigBcn != NULL, "alloc oversized Beacon test buffer");
            if (bigBcn != NULL) {
                bigBcn[0] = 0x80U;
                bigBcn[16] = 0x12U; bigBcn[17] = 0x22U; bigBcn[18] = 0x33U;
                bigBcn[19] = 0x44U; bigBcn[20] = 0x55U; bigBcn[21] = 0x66U;
                /* Add 11 vendor IEs of 100 bytes each (total body = 12 + 1100 = 1112 > 1024) */
                for (k = 0U; k < 11U; ++k) {
                    bigBcn[bpos++] = 221U;
                    bigBcn[bpos++] = 98U;
                    bpos += 98U;
                }
                UkeWifiBssCacheReset(cache);
                CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, bigBcn, bpos, 5180U, -45, 9000ULL) == 1,
                      "upsert oversized >1024B Beacon");
                /* 12 + 10*100 = 1012 (exact IE boundary <= 1024, never mid-IE at 1024!) */
                CHECK(cache->Entries[0].BeaconBodyLen == 1012U,
                      "oversized Beacon trims strictly on 802.11 IE boundary (1012 B)");
                free(bigBcn);
            }
        }
    }

    /* 4b. BSS indication validation / sanitization (2.0.23) */
    {
        static const UINT8 kTestSsid[11] = { 'X','i','a','o','m','i','_','F','2','9','F' };
        UINT8 body[1300];
        UINT32 bodyLen;
        UINT32 validLen;
        UINT8 bssidUnicast[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFEU };
        UINT8 bssidGroup[6]   = { 0x45U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        UINT8 bssidZero[6]    = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
        UINT8 bssidBcast[6]   = { 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU };

        memset(body, 0, sizeof(body));
        body[8] = 100U;   /* beacon interval */
        body[10] = 0x31U; /* ESS + Privacy */
        bodyLen = 12U;
        body[bodyLen++] = UKE_WIFI_IE_SSID;
        body[bodyLen++] = 11U;
        memcpy(body + bodyLen, kTestSsid, 11U);
        bodyLen += 11U;
        body[bodyLen++] = UKE_WIFI_IE_RSN;
        body[bodyLen++] = 22U;
        memset(body + bodyLen, 0x11, 22U);
        bodyLen += 22U;

        CHECK(UkeWifiBssTrimToValidIeBoundary(body, bodyLen) == bodyLen,
              "BSS sanitize keeps a fully valid IE chain");
        CHECK(UkeWifiBssTrimToValidIeBoundary(body, bodyLen - 1U) == bodyLen - 24U,
              "BSS sanitize drops a truncated trailing RSN IE");
        CHECK(UkeWifiBssTrimToValidIeBoundary(body, bodyLen - 23U) == bodyLen - 24U,
              "BSS sanitize drops an IE id with no length byte");
        CHECK(UkeWifiBssTrimToValidIeBoundary(body, 11U) == 0U,
              "BSS sanitize rejects a body shorter than the 12-byte fixed header");
        CHECK(UkeWifiBssTrimToValidIeBoundary(NULL, bodyLen) == 0U,
              "BSS sanitize rejects NULL body");

        /* Overlong body: 12 + 11 x 100 = 1112 B, must cap at the last IE
         * boundary <= UKE_WIFI_BSS_MAX_BODY_BYTES (1012 B). */
        memset(body, 0, sizeof(body));
        validLen = 12U;
        for (i = 0U; i < 11U; ++i) {
            body[validLen++] = 221U;
            body[validLen++] = 98U;
            validLen += 98U;
        }
        CHECK(UkeWifiBssTrimToValidIeBoundary(body, validLen) == 1012U,
              "BSS sanitize caps an oversized body on an IE boundary (1012 B)");

        CHECK(UkeWifiBssChannelBandValid(1U, UKE_WIFI_BAND_ID_2400) == 1 &&
              UkeWifiBssChannelBandValid(14U, UKE_WIFI_BAND_ID_2400) == 1 &&
              UkeWifiBssChannelBandValid(36U, UKE_WIFI_BAND_ID_5000) == 1 &&
              UkeWifiBssChannelBandValid(177U, UKE_WIFI_BAND_ID_5000) == 1,
              "BSS channel/band validator accepts valid 2.4G and 5G pairs");
        CHECK(UkeWifiBssChannelBandValid(0U, UKE_WIFI_BAND_ID_2400) == 0 &&
              UkeWifiBssChannelBandValid(15U, UKE_WIFI_BAND_ID_2400) == 0 &&
              UkeWifiBssChannelBandValid(35U, UKE_WIFI_BAND_ID_5000) == 0 &&
              UkeWifiBssChannelBandValid(178U, UKE_WIFI_BAND_ID_5000) == 0 &&
              UkeWifiBssChannelBandValid(1U, UKE_WIFI_BAND_ID_UNKNOWN) == 0 &&
              UkeWifiBssChannelBandValid(1U, 3U) == 0,
              "BSS channel/band validator rejects invalid pairs");

        CHECK(UkeWifiBssBssidIsUnicast(bssidUnicast) == 1, "BSSID unicast accepted");
        CHECK(UkeWifiBssBssidIsUnicast(bssidGroup) == 0, "BSSID group bit rejected");
        CHECK(UkeWifiBssBssidIsUnicast(bssidZero) == 0, "BSSID all-zero rejected");
        CHECK(UkeWifiBssBssidIsUnicast(bssidBcast) == 0, "BSSID broadcast rejected");

        CHECK(UkeWifiBssClampRssi(-200) == -127 && UkeWifiBssClampRssi(-127) == -127 &&
              UkeWifiBssClampRssi(-55) == -55 && UkeWifiBssClampRssi(0) == 0 &&
              UkeWifiBssClampRssi(37) == 0,
              "BSS RSSI clamped into -127..0 dBm");

        /* Malformed tail is trimmed before it can reach WDI_TLV_BEACON_FRAME */
        memset(mgmt, 0, sizeof(mgmt));
        mgmt[0] = 0x80U;
        memcpy(mgmt + 16U, bssidUnicast, 6U);
        mgmt[24U + 8U] = 100U;
        mgmt[24U + 10U] = 0x31U;
        validLen = 36U;
        mgmt[validLen++] = UKE_WIFI_IE_SSID;
        mgmt[validLen++] = 11U;
        memcpy(mgmt + validLen, kTestSsid, 11U);
        validLen += 11U;
        mgmt[validLen++] = 0xDDU; /* IE id with no length byte */
        UkeWifiBssCacheReset(cache);
        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, validLen, 2412U, -58, 11000ULL) == 1,
              "malformed-tail Beacon still cached");
        CHECK(cache->Count == 1U && cache->Entries[0].BeaconBodyLen == 25U &&
              cache->Entries[0].SsidLen == 11U &&
              memcmp(cache->Entries[0].Ssid, kTestSsid, 11U) == 0,
              "malformed IE tail trimmed to the last valid boundary before indication");

        /* Multicast BSSID is never cached/indicated. */
        memset(mgmt, 0, sizeof(mgmt));
        mgmt[0] = 0x80U;
        memcpy(mgmt + 16U, bssidGroup, 6U);
        CHECK(UkeWifiBssCacheUpsertFromMgmtRx(cache, mgmt, 36U, 2412U, -58, 12000ULL) == 0,
              "multicast BSSID rejected by BSS cache");
        UkeWifiBssCacheReset(cache);
    }

    /* 5. RX Ethernet II Staging Ring: push/pop/wrap/overflow/oversize */
    UkeWifiRxRingReset(ring);
    CHECK(UkeWifiRxRingCount(ring) == 0U && UkeWifiRxRingPop(ring, popBuf, sizeof(popBuf), &popLen) == 0,
          "empty RX ring pop returns 0");
    memset(eth, 0x5AU, sizeof(eth));
    CHECK(UkeWifiRxRingPush(ring, eth, 13U) == 0, "reject <14B runt Ethernet frame");
    CHECK(UkeWifiRxRingPush(ring, eth, UKE_WIFI_RX_MAX_FRAME_BYTES + 1U) == 0, "reject >2048B frame");

    for (i = 0U; i < UKE_WIFI_RX_RING_SLOTS - 1U; ++i) {
        eth[0] = (UINT8)i;
        CHECK(UkeWifiRxRingPush(ring, eth, 60U) == 1, "RX ring push up to capacity");
    }
    CHECK(UkeWifiRxRingCount(ring) == UKE_WIFI_RX_RING_SLOTS - 1U, "RX ring count at capacity");
    CHECK(UkeWifiRxRingPush(ring, eth, 60U) == 0 && ring->DropCount == 1U, "RX ring full increments DropCount");
    for (i = 0U; i < UKE_WIFI_RX_RING_SLOTS - 1U; ++i) {
        CHECK(UkeWifiRxRingPop(ring, popBuf, sizeof(popBuf), &popLen) == 1 && popLen == 60U && popBuf[0] == (UINT8)i,
              "RX ring FIFO pop order & payload exact");
    }
    CHECK(UkeWifiRxRingCount(ring) == 0U, "RX ring drained to 0");
    /* Wraparound + tiny pop buffer drops cleanly without stalling Head */
    eth[0] = 0xEEU;
    CHECK(UkeWifiRxRingPush(ring, eth, 60U) == 1, "RX ring wraparound push");
    CHECK(UkeWifiRxRingPop(ring, popBuf, 32U, &popLen) == 0 && UkeWifiRxRingCount(ring) == 0U,
          "oversized pop buffer drops cleanly and advances Head");

    /* 6. TX encryption & WDI exemption decision + WDI cipher conversions */
    memset(eth, 0, sizeof(eth));
    eth[12] = 0x88U; eth[13] = 0x8EU; /* EAPOL 802.1X */
    CHECK(UkeWifiSelectTxEncryptType(eth, 60U, 0U, UKE_DP_TX_ENC_AES_CCMP_128, UKE_WIFI_EXEMPT_NO_EXEMPTION) == UKE_DP_TX_ENC_NO_CIPHER,
          "pre-PTK EAPOL sent plaintext (NO_CIPHER=7)");
    CHECK(UkeWifiSelectTxEncryptType(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128, UKE_WIFI_EXEMPT_ALWAYS) == UKE_DP_TX_ENC_NO_CIPHER,
          "post-PTK WDI_EXEMPT_ALWAYS sent plaintext");
    CHECK(UkeWifiSelectTxEncryptType(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128, UKE_WIFI_EXEMPT_ON_KEY_UNAVAILABLE) == UKE_DP_TX_ENC_AES_CCMP_128,
          "post-PTK GTK-rekey EAPOL (EXEMPT_ON_KEY_UNAVAILABLE) sent encrypted CCMP");
    eth[12] = 0x08U; eth[13] = 0x00U; /* IPv4 */
    CHECK(UkeWifiSelectTxEncryptType(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128, UKE_WIFI_EXEMPT_NO_EXEMPTION) == UKE_DP_TX_ENC_AES_CCMP_128,
          "post-PTK IPv4 encrypted with AES_CCMP_128 (6)");
    CHECK(UkeWifiSelectTxEncryptType(eth, 60U, 1U, UKE_DP_TX_ENC_NO_CIPHER, UKE_WIFI_EXEMPT_NO_EXEMPTION) == UKE_DP_TX_ENC_NO_CIPHER,
          "open network IPv4 sent NO_CIPHER (7)");

    CHECK(UkeWifiWdiCipherToWmi(0x00U) == UKE_WMI_CIPHER_NONE, "WDI NONE -> WMI NONE");
    CHECK(UkeWifiWdiCipherToWmi(0x02U) == UKE_WMI_CIPHER_TKIP, "WDI TKIP -> WMI TKIP");
    CHECK(UkeWifiWdiCipherToWmi(0x04U) == UKE_WMI_CIPHER_AES_CCM, "WDI CCMP -> WMI AES_CCM");
    CHECK(UkeWifiWdiCipherToWmi(0x06U) == UKE_WMI_CIPHER_AES_CMAC, "WDI BIP -> WMI AES_CMAC");
    CHECK(UkeWifiWdiCipherToWmi(0x08U) == UKE_WMI_CIPHER_AES_GCM, "WDI GCMP -> WMI AES_GCM");
    CHECK(UkeWifiWdiCipherToHwEncType(0x04U) == UKE_DP_TX_ENC_AES_CCMP_128, "WDI CCMP -> HW 6");
    CHECK(UkeWifiWdiCipherToHwEncType(0x02U) == UKE_DP_TX_ENC_TKIP_WITH_MIC, "WDI TKIP -> HW 4");
    CHECK(UkeWifiWdiCipherToHwEncType(0x08U) == UKE_DP_TX_ENC_AES_GCMP_128, "WDI GCMP -> HW 9");

    /* 7. Native 802.11 + LLC/SNAP <-> 802.3 Ethernet II datapath translation (WiFiCx / nwifi.sys) */
    {
        static const UINT8 kStaMac[6]  = { 0x02U, 0x00U, 0x67U, 0x50U, 0x00U, 0x01U };
        static const UINT8 kApBssid[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFFU };
        UINT8 eapolEth[113];
        UINT8 dot11Buf[256];
        UINT8 roundTripEth[256];
        UINT32 dot11Len = 0U;
        UINT32 rtLen = 0U;
        UINT8 txQos[160];

        /* 7a. RX EAPOL M1: 113B Eth II -> 131B 802.11 FromDS=1 + RFC1042 LLC/SNAP */
        memset(eapolEth, 0, sizeof(eapolEth));
        memcpy(eapolEth + 0U, kStaMac, 6U);
        memcpy(eapolEth + 6U, kApBssid, 6U);
        eapolEth[12] = 0x88U; eapolEth[13] = 0x8EU;
        eapolEth[14] = 0x02U; eapolEth[15] = 0x03U; eapolEth[16] = 0x00U; eapolEth[17] = 0x5FU;
        eapolEth[18] = 0x02U; eapolEth[19] = 0x00U; eapolEth[20] = 0x8AU;

        CHECK(UkeWifiEthTo80211Data(eapolEth, sizeof(eapolEth), kApBssid, 42U, dot11Buf, sizeof(dot11Buf), &dot11Len) == 1,
              "RX EAPOL M1 Eth->802.11 succeeds");
        CHECK(dot11Len == sizeof(eapolEth) + 18U, "802.11 EAPOL M1 length == 131 B");
        CHECK(dot11Buf[0] == 0x08U && dot11Buf[1] == 0x02U, "802.11 FC == Data FromDS=1 ToDS=0");
        CHECK(memcmp(dot11Buf + 4U, kStaMac, 6U) == 0, "802.11 Addr1 == DA (STA MAC)");
        CHECK(memcmp(dot11Buf + 10U, kApBssid, 6U) == 0, "802.11 Addr2 == BSSID");
        CHECK(memcmp(dot11Buf + 16U, kApBssid, 6U) == 0, "802.11 Addr3 == SA");
        CHECK(dot11Buf[22] == (UINT8)((42U << 4U) & 0xFFU) && dot11Buf[23] == (UINT8)((42U << 4U) >> 8U),
              "802.11 SeqCtrl encodes 12-bit SeqNum");
        CHECK(dot11Buf[24] == 0xAAU && dot11Buf[25] == 0xAAU && dot11Buf[26] == 0x03U &&
              dot11Buf[27] == 0x00U && dot11Buf[28] == 0x00U && dot11Buf[29] == 0x00U &&
              dot11Buf[30] == 0x88U && dot11Buf[31] == 0x8EU,
              "802.11 RFC1042 LLC/SNAP header exact for 0x888E");
        CHECK(memcmp(dot11Buf + 32U, eapolEth + 14U, sizeof(eapolEth) - 14U) == 0,
              "802.11 EAPOL M1 payload exact");

        /* Round-trip FromDS=1 back to Ethernet II */
        CHECK(UkeWifi80211DataToEth(dot11Buf, dot11Len, roundTripEth, sizeof(roundTripEth), &rtLen) == 1,
              "FromDS=1 802.11->Eth round-trip succeeds");
        CHECK(rtLen == sizeof(eapolEth) && memcmp(roundTripEth, eapolEth, sizeof(eapolEth)) == 0,
              "FromDS=1 802.11->Eth round-trip bit-exact");

        /* 7b. TX EAPOL M2 QoS Data (ToDS=1, 26B MAC hdr + 8B LLC/SNAP + 121B payload) */
        memset(txQos, 0, sizeof(txQos));
        txQos[0] = 0x88U; /* QoS Data (Type=2, Subtype=8) */
        txQos[1] = 0x01U; /* ToDS=1, FromDS=0 */
        memcpy(txQos + 4U,  kApBssid, 6U); /* Addr1 = BSSID */
        memcpy(txQos + 10U, kStaMac,  6U); /* Addr2 = SA (STA MAC) */
        memcpy(txQos + 16U, kApBssid, 6U); /* Addr3 = DA (AP BSSID) */
        txQos[24] = 0x00U; txQos[25] = 0x00U; /* QoS Control */
        txQos[26] = 0xAAU; txQos[27] = 0xAAU; txQos[28] = 0x03U;
        txQos[29] = 0x00U; txQos[30] = 0x00U; txQos[31] = 0x00U;
        txQos[32] = 0x88U; txQos[33] = 0x8EU;
        txQos[34] = 0x02U; txQos[35] = 0x03U; txQos[36] = 0x00U; txQos[37] = 0x75U;
        CHECK(UkeWifi80211DataToEth(txQos, 34U + 121U, roundTripEth, sizeof(roundTripEth), &rtLen) == 1,
              "TX QoS Data ToDS=1 EAPOL M2 802.11->Eth succeeds");
        CHECK(rtLen == 14U + 121U, "TX EAPOL M2 Eth length == 135 B");
        CHECK(memcmp(roundTripEth + 0U, kApBssid, 6U) == 0 &&
              memcmp(roundTripEth + 6U, kStaMac,  6U) == 0 &&
              roundTripEth[12] == 0x88U && roundTripEth[13] == 0x8EU &&
              roundTripEth[14] == 0x02U && roundTripEth[17] == 0x75U,
              "TX QoS Data ToDS=1 DA/SA/EtherType/Payload exact");

        /* 7c. Reject Null Data (subtype 0x48), management frames, and missing LLC/SNAP */
        txQos[0] = 0x48U; /* Null Data */
        CHECK(UkeWifi80211DataToEth(txQos, 64U, roundTripEth, sizeof(roundTripEth), &rtLen) == 0,
              "reject 802.11 Null Data frame cleanly");
        txQos[0] = 0x08U; txQos[24] = 0x00U; /* bad LLC */
        CHECK(UkeWifi80211DataToEth(txQos, 64U, roundTripEth, sizeof(roundTripEth), &rtLen) == 0,
              "reject non-LLC/SNAP 802.11 Data frame cleanly");
    }

    free(cache);
    free(ring);
}

static void TestStage6Wifi6He80(void)
{
    /* 1. Verify AP IE parsing for 5 GHz Wi-Fi 6 HE80 on ch 52 (5260 MHz -> center1 5290 MHz, phymode 18) */
    static const UINT8 kApIes5gHe80[] = {
        /* IE 61: HT Operation (primary ch=52, sec above + 40MHz allowed = 0x05) */
        61U, 22U, 52U, 0x05U, 0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,
        /* IE 191: VHT Capabilities (12 bytes) */
        191U, 12U, 0xB2U, 0x59U, 0x8AU, 0x33U, 0xFAU, 0xFFU, 0x0CU, 0x03U, 0xFAU, 0xFFU, 0x0CU, 0x23U,
        /* IE 192: VHT Operation (width=1 -> 80 MHz, seg0=58 -> 5290 MHz) */
        192U, 5U, 1U, 58U, 0U, 0xFCU, 0xFFU,
        /* Ext IE 255/35: HE Capabilities (ExtID 35 + 6B MAC + 11B PHY + 4B MCS) */
        255U, 22U, 35U,
        0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U,
        0x0CU, 0x30U, 0x4CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU, 0x0CU, 0x00U,
        0xFAU, 0xFFU, 0xFAU, 0xFFU,
        /* Ext IE 255/36: HE Operation (ExtID 36 + 6B) */
        255U, 7U, 36U, 0xF8U, 0x3FU, 0x00U, 0x00U, 0xFCU, 0xFFU
    };
    static const UINT8 kApIes5gHe160[] = {
        /* IE 61: HT Operation (primary ch=52) */
        61U, 22U, 52U, 0x05U, 0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,
        /* IE 191: VHT Capabilities */
        191U, 12U, 0xB2U, 0x59U, 0x8AU, 0x33U, 0xFAU, 0xFFU, 0x0CU, 0x03U, 0xFAU, 0xFFU, 0x0CU, 0x23U,
        /* IE 192: VHT Operation width=2 (160 MHz), CCFS0=50 -> 5250 MHz */
        192U, 5U, 2U, 50U, 0U, 0xFCU, 0xFFU,
        /* Ext IE 255/35: HE Capabilities with 160 MHz 5 GHz PHY bit set */
        255U, 22U, 35U,
        0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U,
        0x0CU, 0x30U, 0x4CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU, 0x0CU, 0x00U,
        0xFAU, 0xFFU, 0xFAU, 0xFFU,
        /* Ext IE 255/36: HE Operation + VHT Operation Info (bit14 present, width=2 seg0=50) */
        255U, 10U, 36U, 0xF8U, 0x7FU, 0x00U, 0x00U, 0xFCU, 0xFFU, 2U, 50U, 0U
    };
    static const UINT8 kApIes5gHe160LegacyVht[] = {
        /* VHT Operation legacy 160 encoding: width=1, CCFS0=primary80 center 58, CCFS1=160 center 50 */
        61U, 22U, 52U, 0x05U, 0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,
        191U, 12U, 0xB2U, 0x59U, 0x8AU, 0x33U, 0xFAU, 0xFFU, 0x0CU, 0x03U, 0xFAU, 0xFFU, 0x0CU, 0x23U,
        192U, 5U, 1U, 58U, 50U, 0xFCU, 0xFFU,
        255U, 22U, 35U,
        0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U,
        0x0CU, 0x30U, 0x4CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU, 0x0CU, 0x00U,
        0xFAU, 0xFFU, 0xFAU, 0xFFU,
        255U, 7U, 36U, 0xF8U, 0x3FU, 0x00U, 0x00U, 0xFCU, 0xFFU
    };
    UINT8 apIes2gHe[] = {
        61U, 22U, 1U, 0U, 0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,0U,
        255U, 22U, 35U,
        0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U,
        0x02U, 0x30U, 0x0CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU, 0x0CU, 0x00U,
        0xFAU, 0xFFU, 0xFAU, 0xFFU
    };
    UKE_WMI_STA_CONNECT_PARAMS cp;
    UINT8 assocBuf[512];
    UINT8 bssid[6] = { 0x44U, 0xF7U, 0x70U, 0xFCU, 0x05U, 0xFFU };
    UINT8 sta[6]   = { 0x02U, 0x00U, 0x67U, 0x50U, 0x00U, 0x01U };
    UINT8 ssid[11] = { 'X','i','a','o','m','i','_','F','2','9','F' };
    UINT32 flen;

    memset(&cp, 0, sizeof(cp));
    UkeWmiPopulatePlanFromApIes(5260U, kApIes5gHe80, (UINT32)sizeof(kApIes5gHe80), &cp);
    CHECK(cp.ApHasVht == 1U && cp.ApHasHe == 1U, "Stage6 5G HE80 AP detected");
    CHECK(cp.ApBwMhz == 80U && cp.CenterFreq1Mhz == 5290U, "Stage6 ch52 center1 == 5290 MHz");
    CHECK(cp.ApPhyMode == UKE_WMI_PHYMODE_11AX_HE80, "Stage6 phymode == MODE_11AX_HE80 (18)");
    CHECK(cp.ApVhtCaps == 0x338A59B2U, "Stage6 AP VHT caps parsed");
    CHECK(cp.ApHeOps == 0x00003FF8U, "Stage6 AP HE ops parsed");
    CHECK(UKE_WMI_PEER_FLAG_LDPC == 0x00010000U &&
          UKE_WMI_PEER_FLAG_VHT == 0x02000000U,
          "Stage6 canonical QCA WMI peer_flags: LDPC/VHT values");
    CHECK(UKE_WMI_PEER_FLAG_80MHZ == 0x04000000U &&
          UKE_WMI_PEER_FLAG_160MHZ == 0x40000000U &&
          UKE_WMI_PEER_FLAG_PMF == 0x08000000U,
          "Stage6 canonical QCA WMI peer_flags: 80/160/PMF values");

    /* HE160 AP: VHT Operation + HE Operation VHT Operation Info both encode 160 MHz */
    memset(&cp, 0, sizeof(cp));
    UkeWmiPopulatePlanFromApIes(5260U, kApIes5gHe160, (UINT32)sizeof(kApIes5gHe160), &cp);
    CHECK(cp.ApHasHe == 1U && cp.ApBwMhz == 160U &&
          cp.CenterFreq1Mhz == 5290U && cp.CenterFreq2Mhz == 5250U &&
          cp.ApPhyMode == UKE_WMI_PHYMODE_11AX_HE160,
          "HE160 ch52: bw=160, center1=5290, center2=5250, phymode=HE160(20)");
    memset(&cp, 0, sizeof(cp));
    UkeWmiPopulatePlanFromApIes(5240U, kApIes5gHe160, (UINT32)sizeof(kApIes5gHe160), &cp);
    CHECK(cp.ApBwMhz == 160U && cp.CenterFreq1Mhz == 5210U && cp.CenterFreq2Mhz == 5250U &&
          cp.ApPhyMode == UKE_WMI_PHYMODE_11AX_HE160,
          "HE160 ch48: bw=160, center1=5210, center2=5250, phymode=HE160(20)");
    memset(&cp, 0, sizeof(cp));
    UkeWmiPopulatePlanFromApIes(5260U, kApIes5gHe160LegacyVht,
                               (UINT32)sizeof(kApIes5gHe160LegacyVht), &cp);
    CHECK(cp.ApHasHe == 1U && cp.ApBwMhz == 160U &&
          cp.CenterFreq1Mhz == 5290U && cp.CenterFreq2Mhz == 5250U &&
          cp.ApPhyMode == UKE_WMI_PHYMODE_11AX_HE160,
          "HE160 legacy VHT width=1 (CCFS0=58, CCFS1=50) decodes to 160 MHz");

    UkeWmiPopulatePlanFromApIes(2412U, apIes2gHe, (UINT32)sizeof(apIes2gHe), &cp);
    CHECK(cp.ApHasHe == 1U && cp.ApBwMhz == 20U && cp.CenterFreq1Mhz == 2412U && cp.ApPhyMode == 21U,
          "Channel 1 HE20 uses Qualcomm WMI mode 21 on the wire");
    apIes2gHe[3] = 0x05U; /* 40 MHz, secondary channel above. */
    UkeWmiPopulatePlanFromApIes(2412U, apIes2gHe, (UINT32)sizeof(apIes2gHe), &cp);
    CHECK(cp.ApHasHe == 1U && cp.ApBwMhz == 40U && cp.CenterFreq1Mhz == 2422U && cp.ApPhyMode == 22U,
          "Channel 1 HE40 uses Qualcomm WMI mode 22 on the wire");

    /* 2. Verify AssocReqEx appends IE 191 (12B) + Ext IE 255/35 (33B on 5G, 26B on 2.4G) */
    flen = UkeWmiBuild80211AssocReqEx(assocBuf, (UINT32)sizeof(assocBuf), bssid, sta, 7U,
                                      0x0431U, 10U, ssid, 11U, 1U, 1U, 1U, 0, 0U, 0, 0U);
    CHECK(flen > 120U, "Stage6 5G VHT+HE AssocReq built");
    {
        UINT32 off = 28U, foundVht = 0U, foundHe = 0U;
        while (off + 2U <= flen) {
            UINT8 id = assocBuf[off], l = assocBuf[off + 1U];
            if (id == 191U && l == 12U) { foundVht = 1U; }
            if (id == 255U && l == 33U && assocBuf[off + 2U] == 35U) { foundHe = 1U; }
            off += 2U + (UINT32)l;
        }
        CHECK(foundVht == 1U && foundHe == 1U, "Stage6 5G AssocReq carries exact VHT(12B)+HE(33B) IEs");
    }

    flen = UkeWmiBuild80211AssocReqEx(assocBuf, (UINT32)sizeof(assocBuf), bssid, sta, 8U,
                                      0x0431U, 10U, ssid, 11U, 0U, 0U, 1U, 0, 0U, 0, 0U);
    {
        UINT32 off = 28U, foundHe2g = 0U;
        while (off + 2U <= flen) {
            UINT8 id = assocBuf[off], l = assocBuf[off + 1U];
            if (id == 255U && l == 26U && assocBuf[off + 2U] == 35U) { foundHe2g = 1U; }
            off += 2U + (UINT32)l;
        }
        CHECK(foundHe2g == 1U, "Stage6 2.4G AssocReq carries exact HE(26B) IE");
    }

    /* 3. Verify 5 GHz preference in BSS cache when 5 GHz RSSI is strong (-35 vs -25) */
    {
        UKE_WIFI_BSS_CACHE *bc = (UKE_WIFI_BSS_CACHE *)calloc(1U, sizeof(*bc));
        CHECK(bc != NULL, "Stage6 alloc BSS cache");
        if (bc != NULL) {
            bc->Count = 2U;
            bc->Entries[0].Valid = 1U; bc->Entries[0].BandId = UKE_WIFI_BAND_ID_2400; bc->Entries[0].FreqMhz = 2412U; bc->Entries[0].RssiDbm = -25;
            bc->Entries[0].SsidLen = 11U; memcpy(bc->Entries[0].Ssid, ssid, 11U);
            bc->Entries[1].Valid = 1U; bc->Entries[1].BandId = UKE_WIFI_BAND_ID_5000; bc->Entries[1].FreqMhz = 5260U; bc->Entries[1].RssiDbm = -35;
            bc->Entries[1].SsidLen = 11U; memcpy(bc->Entries[1].Ssid, ssid, 11U);
            {
                const UKE_WIFI_BSS_ENTRY *pick = UkeWifiBssCacheFindBest(bc, ssid, 11U, NULL, 0U);
                CHECK(pick != NULL && pick->FreqMhz == 5260U, "Stage6 prefers strong 5G (-35) over 2.4G (-25)");
            }
            /* Weak 5 GHz (-80 dBm) must still fall back to strong 2.4 GHz (-25 dBm) */
            bc->Entries[1].RssiDbm = -80;
            {
                const UKE_WIFI_BSS_ENTRY *pick = UkeWifiBssCacheFindBest(bc, ssid, 11U, NULL, 0U);
                CHECK(pick != NULL && pick->FreqMhz == 2412U, "Stage6 falls back to 2.4G when 5G is weak (-80)");
            }
            free(bc);
        }
    }
}

/* =========================================================================
 * Stage 7 (v2.0.33) Unit Tests:
 *   - WPA2-Enterprise (802.1X SHA-1/SHA-256, PMKID, PMF/IGTK, Privacy Exemptions)
 *   - WPA3-Personal (SAE HnP & H2E, Anti-Clogging retry, RSNXE, Transition AP)
 *   - Stale BSS Cache Aging, HostTimeStamp, Positive-RSSI Fix, BMISS/Kickout
 * ========================================================================= */

typedef struct _MOCK_S7_ENV {
    UKE_CE_STATE *Ce;
    UINT64        TimeUs;
    UINT32        Ce3TailSlot;
    UINT32        Ce2InjectSlot;
    UINT8         StaMac[6];
    UINT8         TargetBssid[6];
    UINT32        VdevStartSeen;
    UINT32        PeerCreateSeen;
    UINT32        PeerAssocSeen;
    UINT32        VdevUpSeen;
    UINT32        VdevStopSeen;
    UINT32        PeerDeleteSeen;
    UINT32        InstallKeySeen;
    UINT32        IgtkInstallSeen;
    UINT32        PeerAuthSeen;
    UINT32        LastVdevStartFlags;
    UINT32        LastPeerAssocFlags;
    UINT32        LastVdevStartLen;
    UINT32        LastVdevStartFreq;
    UINT32        LastVdevStartCenter1;
    UINT32        LastVdevStartCenter2;
    UINT32        LastVdevStartChanInfo;
    UINT32        LastVdevStartHeOps;
    UINT32        LastPeerAssocLen;
    UINT32        LastPeerAssocPhyMode;
    UINT32        LastPeerAssocHeMcsCount;
    UINT32        LastPeerAssocHeRxMap0;
    UINT32        LastPeerAssocHeTxMap0;
    UINT32        LastPeerAssocHeRxMap1;
    UINT32        LastPeerAssocHeTxMap1;
    UINT32        SaeCommitTxCount;
    UINT32        SaeConfirmTxCount;
    UINT32        LastAssocReqLen;
    UINT8         LastAssocReq[512];
    UINT32        InjectAntiCloggingOnce;
    UINT32        InjectAssocRespHeCaps;
    UINT32        InjectAssocRespQcnMcs13;
    UINT32        DropConfirmOnce;
    UINT32        ExpectH2eCommit;
    UINT32        LinkLostCount;
    UINT32        LastLinkLostReason;
    UINT8         LastLinkLostMac[6];
} MOCK_S7_ENV;

static void MockS7InjectWmiEvt(MOCK_S7_ENV *env, UINT32 evtId, const UINT8 *body, UINT32 bodyLen)
{
    UINT8 pkt[768];
    UINT32 total = UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + bodyLen;
    if (total > sizeof(pkt)) { return; }
    memset(pkt, 0, total);
    pkt[0] = 2U; /* WMI EP */
    WriteLe16(pkt, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + bodyLen));
    WriteLe32(pkt, UKE_HTC_HDR_BYTES, evtId);
    if (bodyLen > 0U && body != NULL) {
        memcpy(pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, body, bodyLen);
    }
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, total, 2U);
}

static void MockS7InjectCredit(MOCK_S7_ENV *env, UINT8 credits)
{
    UINT8 pkt[16];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0U;
    pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
    WriteLe16(pkt, 2U, 8U);
    pkt[4] = 8U;
    pkt[8] = UKE_HTC_RECORD_CREDITS;
    pkt[9] = 4U;
    pkt[12] = 2U;
    pkt[13] = credits;
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, 16U, 2U);
}

static void MockS7InjectMgmtRx(MOCK_S7_ENV *env, const UINT8 *frame, UINT32 frameLen, UINT32 freq, INT32 rssi, UINT32 snr)
{
    UINT32 pad = UKE_WMITLV_ALIGN4(frameLen);
    UINT8 body[640];
    if (80U + pad > sizeof(body)) { return; }
    memset(body, 0, 80U + pad);
    WriteLe32(body, 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_MGMT_RX_HDR, 72U));
    WriteLe32(body, 4U, 1U);
    WriteLe32(body, 8U, snr);
    WriteLe32(body, 20U, frameLen);
    WriteLe32(body, 24U, 0U);
    WriteLe32(body, 48U, (UINT32)rssi);
    WriteLe32(body, 68U, freq);
    WriteLe32(body, 76U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, pad));
    memcpy(body + 80U, frame, frameLen);
    MockS7InjectWmiEvt(env, UKE_WMI_MGMT_RX_EVENTID, body, 80U + pad);
}

static void MockS7OnLinkLost(void *userCtx, UINT32 vdevId, UINT32 reason);

static void MockS7ProcessCe3(MOCK_S7_ENV *env, UKE_WMI_CTX *wmi)
{
    UKE_CE_PIPE *p = &env->Ce->Pipes[3];
    UKE_SRNG_RING *src = &p->PrimaryRing;
    static const UINT8 kAntiClogToken[32] = {
        0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,0xA8,0xB1,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,
        0xC1,0xC2,0xC3,0xC4,0xC5,0xC6,0xC7,0xC8,0xD1,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8
    };

    while ((env->Ce3TailSlot * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
        UINT32 slot = env->Ce3TailSlot % p->NumEntries;
        UINT32 descOff = slot * src->EntrySizeDwords;
        UINT32 len = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
        const UINT8 *pkt = p->BufPoolVa + ((UINT64)slot * (UINT64)p->BufStride);
        UINT32 cmdId;
        const UINT8 *body;
        UINT32 bodyLen;

        env->Ce3TailSlot++;
        src->SwTpDwords = (env->Ce3TailSlot % p->NumEntries) * src->EntrySizeDwords;
        *src->WbPtrVa = src->SwTpDwords;

        if (len < (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES)) { continue; }
        if ((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U) {
            MockS7InjectCredit(env, 1U);
        }
        cmdId   = ReadLe32(pkt, UKE_HTC_HDR_BYTES) & 0x00FFFFFFU;
        body    = pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES;
        bodyLen = len - (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES);
        (void)bodyLen;

        if (cmdId == UKE_WMI_VDEV_START_REQUEST_CMDID) {
            UINT8 resp[44];
            env->VdevStartSeen++;
            env->LastVdevStartFlags = ReadLe32(body, 20U);
            env->LastVdevStartLen = bodyLen;
            if (bodyLen >= 152U) {
                env->LastVdevStartHeOps     = ReadLe32(body, 120U);
                env->LastVdevStartFreq      = ReadLe32(body, 136U);
                env->LastVdevStartCenter1   = ReadLe32(body, 140U);
                env->LastVdevStartCenter2   = ReadLe32(body, 144U);
                env->LastVdevStartChanInfo  = ReadLe32(body, 148U);
            }
            memset(resp, 0, sizeof(resp));
            WriteLe32(resp, 0U, UKE_WMITLV_SET_HDR(0x0025U, 40U));
            WriteLe32(resp, 16U, 0U);
            MockS7InjectWmiEvt(env, UKE_WMI_VDEV_START_RESP_EVENTID, resp, sizeof(resp));
        } else if (cmdId == UKE_WMI_PEER_CREATE_CMDID) {
            env->PeerCreateSeen++;
        } else if (cmdId == UKE_WMI_PEER_ASSOC_CMDID) {
            UINT32 legCount = ReadLe32(body, 72U);
            UINT32 htCount  = ReadLe32(body, 76U);
            UINT32 mapOff   = 252U + 4U + ((legCount + 3U) & ~3U) +
                              4U + ((htCount + 3U) & ~3U) + 24U + 4U;
            env->PeerAssocSeen++;
            env->LastPeerAssocFlags = ReadLe32(body, 24U);
            env->LastPeerAssocLen = bodyLen;
            if (bodyLen >= 148U) {
                env->LastPeerAssocPhyMode     = ReadLe32(body, 60U);
                env->LastPeerAssocHeMcsCount  = ReadLe32(body, 144U);
                if (bodyLen >= mapOff + 12U) {
                    env->LastPeerAssocHeRxMap0 = ReadLe32(body, mapOff + 4U);
                    env->LastPeerAssocHeTxMap0 = ReadLe32(body, mapOff + 8U);
                }
                if (env->LastPeerAssocHeMcsCount >= 2U &&
                    bodyLen >= mapOff + 24U) {
                    env->LastPeerAssocHeRxMap1 = ReadLe32(body, mapOff + 16U);
                    env->LastPeerAssocHeTxMap1 = ReadLe32(body, mapOff + 20U);
                }
            }
        } else if (cmdId == UKE_WMI_VDEV_UP_CMDID) {
            env->VdevUpSeen++;
        } else if (cmdId == UKE_WMI_VDEV_STOP_CMDID) {
            UINT8 stopped[8];
            env->VdevStopSeen++;
            WriteLe32(stopped, 0U, UKE_WMITLV_SET_HDR(0x0026U, 4U));
            WriteLe32(stopped, 4U, 0U);
            MockS7InjectWmiEvt(env, UKE_WMI_VDEV_STOPPED_EVENTID, stopped, sizeof(stopped));
        } else if (cmdId == UKE_WMI_PEER_DELETE_CMDID) {
            env->PeerDeleteSeen++;
        } else if (cmdId == UKE_WMI_PEER_SET_PARAM_CMDID) {
            if (ReadLe32(body, 16U) == UKE_WMI_PEER_PARAM_AUTHORIZE && ReadLe32(body, 20U) == 1U) {
                env->PeerAuthSeen++;
            }
        } else if (cmdId == UKE_WMI_VDEV_INSTALL_KEY_CMDID) {
            UINT32 keyIx    = ReadLe32(body, 16U);
            UINT32 keyFlags = ReadLe32(body, 20U);
            UINT32 cipher   = ReadLe32(body, 24U);
            UINT32 keyLen   = ReadLe32(body, 84U);
            env->InstallKeySeen++;
            if (cipher == UKE_WMI_CIPHER_AES_CMAC) {
                env->IgtkInstallSeen++;
                CHECK((keyIx == 4U || keyIx == 5U) &&
                      keyFlags == (UKE_WMI_KEY_FLAG_GROUP | UKE_WMI_KEY_FLAG_RX_USAGE) &&
                      keyLen == 16U,
                      "Stage7 IGTK WMI_VDEV_INSTALL_KEY encodes AES_CMAC + GROUP|RX_USAGE + keyIx 4/5 + 16B");
            }
        } else if (cmdId == UKE_WMI_MGMT_TX_SEND_CMDID) {
            UINT32 descId   = ReadLe32(body, 8U);
            UINT32 frameLen = ReadLe32(body, 24U);
            const UINT8 *txFrame = (frameLen <= sizeof(wmi->MgmtFrameScratch))
                ? wmi->MgmtFrameScratch : (body + 48U);
            UINT8 fc0 = txFrame[0];
            UINT8 comp[12];

            WriteLe32(comp, 0U, UKE_WMITLV_SET_HDR(0x01A7U, 8U));
            WriteLe32(comp, 4U, descId);
            WriteLe32(comp, 8U, 0U);
            MockS7InjectWmiEvt(env, UKE_WMI_MGMT_TX_COMPLETION_EVENTID, comp, sizeof(comp));

            if (fc0 == 0xB0U && frameLen >= 30U) {
                UINT16 algo   = (UINT16)((UINT16)txFrame[24] | ((UINT16)txFrame[25] << 8U));
                UINT16 seq    = (UINT16)((UINT16)txFrame[26] | ((UINT16)txFrame[27] << 8U));
                UINT16 status = (UINT16)((UINT16)txFrame[28] | ((UINT16)txFrame[29] << 8U));
                UINT8 resp[160];
                memset(resp, 0, sizeof(resp));
                WriteLe16(resp, 0U, 0x00B0U);
                memcpy(resp + 4U,  env->StaMac, 6U);
                memcpy(resp + 10U, env->TargetBssid, 6U);
                memcpy(resp + 16U, env->TargetBssid, 6U);

                if (algo == UKE_WMI_AUTH_ALGO_OPEN) {
                    WriteLe16(resp, 24U, 0U);
                    WriteLe16(resp, 26U, 2U);
                    WriteLe16(resp, 28U, 0U);
                    MockS7InjectMgmtRx(env, resp, 30U, 5180U, -45, 51U);
                } else if (algo == UKE_WMI_AUTH_ALGO_SAE && seq == 1U) {
                    env->SaeCommitTxCount++;
                    if (env->ExpectH2eCommit) {
                        CHECK(status == UKE_WMI_AUTH_STATUS_SAE_H2E,
                              "Stage7 SAE H2E Commit transmitted with status 126");
                    }
                    if (env->InjectAntiCloggingOnce) {
                        env->InjectAntiCloggingOnce = 0U;
                        WriteLe16(resp, 24U, UKE_WMI_AUTH_ALGO_SAE);
                        WriteLe16(resp, 26U, 1U);
                        WriteLe16(resp, 28U, UKE_WMI_AUTH_STATUS_ANTI_CLOG_REQ);
                        WriteLe16(resp, 30U, 19U); /* Group 19 */
                        memcpy(resp + 32U, kAntiClogToken, 32U);
                        MockS7InjectMgmtRx(env, resp, 64U, 5180U, -42, 54U);
                    } else {
                        /* Verify token was echoed in Commit #2 when HnP retry happened */
                        if (env->SaeCommitTxCount == 2U && !env->ExpectH2eCommit) {
                            CHECK(frameLen >= 32U + 32U + 32U + 64U &&
                                  memcmp(txFrame + 32U, kAntiClogToken, 32U) == 0,
                                  "Stage7 SAE HnP Commit retry carries Anti-Clogging Token before Scalar/Element");
                        }
                        WriteLe16(resp, 24U, UKE_WMI_AUTH_ALGO_SAE);
                        WriteLe16(resp, 26U, 1U);
                        WriteLe16(resp, 28U, status); /* echo 0 (HnP) or 126 (H2E) */
                        WriteLe16(resp, 30U, 19U);
                        memset(resp + 32U, 0x5AU, 96U); /* AP scalar (32B) + element (64B) */
                        MockS7InjectMgmtRx(env, resp, 128U, 5180U, -42, 54U);
                    }
                } else if (algo == UKE_WMI_AUTH_ALGO_SAE && seq == 2U) {
                    env->SaeConfirmTxCount++;
                    if (env->DropConfirmOnce) {
                        env->DropConfirmOnce = 0U;
                        /* Intentionally inject no Auth response -> forces timeout */
                    } else {
                        WriteLe16(resp, 24U, UKE_WMI_AUTH_ALGO_SAE);
                        WriteLe16(resp, 26U, 2U);
                        WriteLe16(resp, 28U, 0U);
                        WriteLe16(resp, 30U, 1U); /* SendConfirm = 1 */
                        memset(resp + 32U, 0x7BU, 32U); /* AP Confirm hash */
                        MockS7InjectMgmtRx(env, resp, 64U, 5180U, -42, 54U);
                    }
                }
            } else if (fc0 == 0x00U) {
                UINT8 resp[96];
                if (frameLen <= sizeof(env->LastAssocReq)) {
                    memcpy(env->LastAssocReq, txFrame, frameLen);
                    env->LastAssocReqLen = frameLen;
                }
                memset(resp, 0, sizeof(resp));
                WriteLe16(resp, 0U, 0x0010U); /* Assoc Resp */
                memcpy(resp + 4U,  env->StaMac, 6U);
                memcpy(resp + 10U, env->TargetBssid, 6U);
                memcpy(resp + 16U, env->TargetBssid, 6U);
                WriteLe16(resp, 24U, 0x0431U);
                WriteLe16(resp, 26U, 0U);      /* Status = SUCCESS */
                WriteLe16(resp, 28U, 0xC009U); /* AID = 9 */
                if (env->InjectAssocRespHeCaps != 0U) {
                    static const UINT8 kVhtCapIe[] = {
                        191U, 12U, 0xB2U, 0x59U, 0x8AU, 0x33U, 0xFAU, 0xFFU,
                        0x0CU, 0x03U, 0xFAU, 0xFFU, 0x0CU, 0x23U
                    };
                    static const UINT8 kHeCapIe[] = {
                        255U, 22U, 35U,
                        0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U,
                        0x0CU, 0x30U, 0x4CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU, 0x0CU, 0x00U,
                        0xFAU, 0xFFU, 0xFAU, 0xFFU
                    };
                    UINT32 off = 30U;
                    memcpy(resp + off, kVhtCapIe, sizeof(kVhtCapIe)); off += (UINT32)sizeof(kVhtCapIe);
                    memcpy(resp + off, kHeCapIe, sizeof(kHeCapIe)); off += (UINT32)sizeof(kHeCapIe);
                    if (env->InjectAssocRespQcnMcs13 != 0U) {
                        static const UINT8 kQcnHeMcs13Ie[10] = {
                            0xDDU, 0x08U, 0x8CU, 0xFDU, 0xF0U, 0x01U,
                            0x09U, 0x02U, 0x03U, 0x03U
                        };
                        memcpy(resp + off, kQcnHeMcs13Ie, sizeof(kQcnHeMcs13Ie));
                        off += (UINT32)sizeof(kQcnHeMcs13Ie);
                    }
                    MockS7InjectMgmtRx(env, resp, off, 5180U, -42, 54U);
                } else {
                    MockS7InjectMgmtRx(env, resp, 36U, 5180U, -42, 54U);
                }
            }
        }
    }
}

typedef struct _MOCK_S7_TIME_CTX {
    MOCK_S7_ENV *Env;
    UKE_WMI_CTX *Wmi;
} MOCK_S7_TIME_CTX;

static void MockS7OnLinkLost(void *userCtx, UINT32 vdevId, UINT32 reason)
{
    MOCK_S7_TIME_CTX *tc = (MOCK_S7_TIME_CTX *)userCtx;
    MOCK_S7_ENV *env = tc->Env;
    (void)vdevId;
    env->LinkLostCount++;
    env->LastLinkLostReason = reason;
}

static UINT64 MockS7GetTimeUs(void *userCtx)
{
    MOCK_S7_TIME_CTX *tc = (MOCK_S7_TIME_CTX *)userCtx;
    MockS7ProcessCe3(tc->Env, tc->Wmi);
    return tc->Env->TimeUs;
}

static void MockS7DelayUs(void *userCtx, UINT32 us)
{
    MOCK_S7_TIME_CTX *tc = (MOCK_S7_TIME_CTX *)userCtx;
    MockS7ProcessCe3(tc->Env, tc->Wmi);
    tc->Env->TimeUs += (UINT64)us;
}

static void TestStage7Wpa3EapAndBssAging(void)
{
    /* ---- 1. RSN IE & RSNXE Parsing across all security modes ---- */
    {
        /* WPA2-Enterprise SHA-1 (CCMP + AKM 1, no MFP) */
        static const UINT8 kWpa2EntSha1[22] = {
            0x30U, 0x14U, 0x01U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x01U,
            0x00U, 0x00U
        };
        /* WPA2/WPA3-Enterprise SHA-256 + mandatory PMF + BIP-CMAC-128 */
        static const UINT8 kWpa2EntSha256Pmf[28] = {
            0x30U, 0x1AU, 0x01U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x05U,
            0xC0U, 0x00U, /* MFPC | MFPR */
            0x00U, 0x00U, /* PMKID count = 0 */
            0x00U, 0x0FU, 0xACU, 0x06U /* BIP-CMAC-128 */
        };
        /* WPA3-SAE only (CCMP + AKM 8 + MFPC|MFPR + BIP) */
        static const UINT8 kWpa3SaeOnly[28] = {
            0x30U, 0x1AU, 0x01U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x08U,
            0xC0U, 0x00U,
            0x00U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x06U
        };
        /* WPA2/WPA3 Transition AP (CCMP + AKM 2 PSK + AKM 8 SAE + MFPC only + BIP) */
        static const UINT8 kWpa2Wpa3Trans[32] = {
            0x30U, 0x1EU, 0x01U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x04U,
            0x01U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x04U,
            0x02U, 0x00U, 0x00U, 0x0FU, 0xACU, 0x02U, 0x00U, 0x0FU, 0xACU, 0x08U,
            0x80U, 0x00U, /* MFPC only */
            0x00U, 0x00U,
            0x00U, 0x0FU, 0xACU, 0x06U
        };
        static const UINT8 kRsnxeH2eStream[6] = { 0x01U, 0x01U, 0x82U, 0xF4U, 0x01U, 0x20U };
        static const UINT8 kRsnxeNoH2eStream[3] = { 0xF4U, 0x01U, 0x01U };

        UKE_WIFI_RSN_INFO info;
        UKE_WIFI_SECURITY_PLAN plan;
        UINT32 auth[2], uni[2], multi[2];
        UINT8 rsnOut[64];
        UINT32 rsnOutLen = 0U;

        CHECK(UkeWifiParseRsnIe(kWpa2EntSha1, sizeof(kWpa2EntSha1), &info) == 1 &&
              info.Valid == 1U &&
              info.GroupDataCipher == UKE_WIFI_RSN_CIPHER_CCMP &&
              (info.AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA1) != 0U &&
              (info.RsnCaps & 0x00C0U) == 0U,
              "Stage7 parse WPA2-Ent SHA-1 RSN IE");

        CHECK(UkeWifiParseRsnIe(kWpa2EntSha256Pmf, sizeof(kWpa2EntSha256Pmf), &info) == 1 &&
              (info.AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U &&
              (info.RsnCaps & 0x00C0U) == 0x00C0U &&
              info.GroupMgmtCipher == UKE_WIFI_RSN_CIPHER_BIP_CMAC_128,
              "Stage7 parse WPA2-Ent SHA-256 + MFPR + BIP RSN IE");

        CHECK(UkeWifiParseRsnIe(kWpa3SaeOnly, sizeof(kWpa3SaeOnly), &info) == 1 &&
              (info.AkmMask & UKE_WIFI_RSN_AKM_MASK_SAE) != 0U &&
              (info.RsnCaps & 0x00C0U) == 0x00C0U &&
              info.GroupMgmtCipher == UKE_WIFI_RSN_CIPHER_BIP_CMAC_128,
              "Stage7 parse WPA3-SAE + MFPR + BIP RSN IE");

        CHECK(UkeWifiParseRsnxeH2e(kRsnxeH2eStream, sizeof(kRsnxeH2eStream)) == 1 &&
              UkeWifiParseRsnxeH2e(kRsnxeNoH2eStream, sizeof(kRsnxeNoH2eStream)) == 0,
              "Stage7 parse RSNXE H2E bit (bit 5 = 0x20)");

        /* ---- 2. Security plan selection & RSN IE construction ---- */
        /* 2a. WPA2-Enterprise SHA-256 + MFPR */
        (void)UkeWifiParseRsnIe(kWpa2EntSha256Pmf, sizeof(kWpa2EntSha256Pmf), &info);
        auth[0] = UKE_WIFI_WDI_AUTH_RSNA; uni[0] = UKE_WIFI_WDI_CIPHER_CCMP; multi[0] = UKE_WIFI_WDI_CIPHER_CCMP;
        CHECK(UkeWifiSelectSecurityPlan(auth, 1U, uni, 1U, multi, 1U, 1U, &info, &plan) == 1 &&
              plan.IsProtected == 1U && plan.UseSae == 0U &&
              plan.WdiAuth == UKE_WIFI_WDI_AUTH_RSNA &&
              plan.AkmType == UKE_WIFI_RSN_AKM_1X_SHA256 &&
              plan.MfpCapable == 1U && plan.MfpRequired == 1U &&
              plan.WdiMgmtCipher == UKE_WIFI_WDI_CIPHER_BIP,
              "Stage7 plan selects 802.1X SHA-256 + PMF/BIP for WPA2-Ent AP");

        /* 2b. WPA3-Enterprise 128-bit */
        auth[0] = UKE_WIFI_WDI_AUTH_WPA3_ENT;
        CHECK(UkeWifiSelectSecurityPlan(auth, 1U, uni, 1U, multi, 1U, 1U, &info, &plan) == 1 &&
              plan.UseSae == 0U && plan.WdiAuth == UKE_WIFI_WDI_AUTH_WPA3_ENT &&
              plan.AkmType == UKE_WIFI_RSN_AKM_1X_SHA256 &&
              plan.MfpCapable == 1U && plan.MfpRequired == 1U &&
              plan.WdiMgmtCipher == UKE_WIFI_WDI_CIPHER_BIP,
              "Stage7 plan selects WPA3-Enterprise 128-bit + mandatory PMF");

        /* 2c. WPA2/WPA3 Transition AP: OS prefers SAE -> selects SAE + MFPR */
        (void)UkeWifiParseRsnIe(kWpa2Wpa3Trans, sizeof(kWpa2Wpa3Trans), &info);
        auth[0] = UKE_WIFI_WDI_AUTH_WPA3_SAE; auth[1] = UKE_WIFI_WDI_AUTH_RSNA_PSK;
        CHECK(UkeWifiSelectSecurityPlan(auth, 2U, uni, 1U, multi, 1U, 1U, &info, &plan) == 1 &&
              plan.UseSae == 1U && plan.WdiAuth == UKE_WIFI_WDI_AUTH_WPA3_SAE &&
              plan.AkmType == UKE_WIFI_RSN_AKM_SAE &&
              plan.MfpCapable == 1U && plan.MfpRequired == 1U &&
              plan.WdiMgmtCipher == UKE_WIFI_WDI_CIPHER_BIP,
              "Stage7 Transition AP selects WPA3-SAE + mandatory PMF when OS requests SAE");

        /* 2d. WPA2/WPA3 Transition AP: OS requests PSK only -> selects WPA2-PSK + MFPC (MFPR=0) */
        auth[0] = UKE_WIFI_WDI_AUTH_RSNA_PSK;
        CHECK(UkeWifiSelectSecurityPlan(auth, 1U, uni, 1U, multi, 1U, 1U, &info, &plan) == 1 &&
              plan.UseSae == 0U && plan.WdiAuth == UKE_WIFI_WDI_AUTH_RSNA_PSK &&
              plan.AkmType == UKE_WIFI_RSN_AKM_PSK &&
              plan.MfpCapable == 1U && plan.MfpRequired == 0U &&
              plan.WdiMgmtCipher == UKE_WIFI_WDI_CIPHER_BIP,
              "Stage7 Transition AP selects WPA2-PSK + MFPC (not MFPR) when OS requests PSK");

        /* 2e. Build RSN IE with PMKID + BIP and round-trip parse it */
        {
            UKE_WIFI_RSN_BUILD_PARAMS bp;
            UKE_WIFI_RSN_INFO rt;
            memset(&bp, 0, sizeof(bp));
            bp.GroupDataCipher = UKE_WIFI_RSN_CIPHER_CCMP;
            bp.PairwiseCipher  = UKE_WIFI_RSN_CIPHER_CCMP;
            bp.AkmType         = UKE_WIFI_RSN_AKM_1X_SHA256;
            bp.MfpCapable      = 1U;
            bp.MfpRequired     = 1U;
            bp.HasPmkid        = 1U;
            memset(bp.Pmkid, 0xE7, 16U);
            bp.GroupMgmtCipher = UKE_WIFI_RSN_CIPHER_BIP_CMAC_128;

            CHECK(UkeWifiBuildRsnIe(&bp, rsnOut, sizeof(rsnOut), &rsnOutLen) == 1 &&
                  rsnOutLen == 44U &&
                  rsnOut[0] == 0x30U && rsnOut[1] == 42U &&
                  rsnOut[22] == 1U && rsnOut[23] == 0U &&
                  rsnOut[24] == 0xE7U && rsnOut[39] == 0xE7U &&
                  rsnOut[43] == UKE_WIFI_RSN_CIPHER_BIP_CMAC_128,
                  "Stage7 build 802.1X SHA-256 RSN IE with 16B PMKID + BIP (44 B exact)");
            CHECK(UkeWifiParseRsnIe(rsnOut, rsnOutLen, &rt) == 1 &&
                  (rt.AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U &&
                  (rt.RsnCaps & 0x00C0U) == 0x00C0U &&
                  rt.GroupMgmtCipher == UKE_WIFI_RSN_CIPHER_BIP_CMAC_128,
                  "Stage7 round-trip parse built 802.1X + PMKID + BIP RSN IE");
        }

        /* 2f. Build RSNXE H2E IE */
        CHECK(UkeWifiBuildRsnxeH2eIe(rsnOut, sizeof(rsnOut), &rsnOutLen) == 1 &&
              rsnOutLen == 3U && rsnOut[0] == 0xF4U && rsnOut[1] == 0x01U && rsnOut[2] == 0x20U &&
              UkeWifiParseRsnxeH2e(rsnOut, rsnOutLen) == 1,
              "Stage7 build & parse RSNXE H2E IE {0xF4, 0x01, 0x20}");
    }

    /* ---- 3. Privacy Exemption List & Large 1500B MTU EAP-TLS Round-Trip ---- */
    {
        UKE_WIFI_EXEMPTION_ENTRY ex[2];
        UINT8 eth[1514];
        UINT8 dot11[1600];
        UINT8 rt[1600];
        UINT32 dot11Len = 0U, rtLen = 0U;
        UINT8 bssid[6] = { 0x44, 0xF7, 0x70, 0xFC, 0x05, 0xFF };
        UINT8 sta[6]   = { 0x02, 0x00, 0x67, 0x50, 0x00, 0x01 };

        /* Big-endian 0x888E stored in host memory as bytes {0x88, 0x8E} => LE UINT16 0x8E88 */
        ex[0].EtherTypeBe = 0x8E88U;
        ex[0].ActionType  = UKE_WIFI_EXEMPT_ALWAYS;
        ex[0].PacketType  = UKE_WIFI_EXEMPT_PKT_UNICAST;

        memset(eth, 0, sizeof(eth));
        memcpy(eth + 0U, bssid, 6U); /* unicast DA */
        memcpy(eth + 6U, sta, 6U);
        eth[12] = 0x88U; eth[13] = 0x8EU; /* EAPOL */
        CHECK(UkeWifiSelectTxEncryptTypeEx(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128,
                                           UKE_WIFI_EXEMPT_NO_EXEMPTION, ex, 1U) == UKE_DP_TX_ENC_NO_CIPHER,
              "Stage7 Privacy Exemption ALWAYS keeps post-PTK EAPOL plaintext");

        ex[0].ActionType = UKE_WIFI_EXEMPT_ON_KEY_UNAVAILABLE;
        CHECK(UkeWifiSelectTxEncryptTypeEx(eth, 60U, 0U, UKE_DP_TX_ENC_AES_CCMP_128,
                                           UKE_WIFI_EXEMPT_NO_EXEMPTION, ex, 1U) == UKE_DP_TX_ENC_NO_CIPHER,
              "Stage7 Privacy Exemption ON_KEY_UNAVAILABLE keeps pre-PTK EAPOL plaintext");
        CHECK(UkeWifiSelectTxEncryptTypeEx(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128,
                                           UKE_WIFI_EXEMPT_NO_EXEMPTION, ex, 1U) == UKE_DP_TX_ENC_AES_CCMP_128,
              "Stage7 Privacy Exemption ON_KEY_UNAVAILABLE encrypts post-PTK EAPOL");

        eth[12] = 0x08U; eth[13] = 0x00U; /* IPv4 */
        CHECK(UkeWifiSelectTxEncryptTypeEx(eth, 60U, 1U, UKE_DP_TX_ENC_AES_CCMP_128,
                                           UKE_WIFI_EXEMPT_NO_EXEMPTION, ex, 1U) == UKE_DP_TX_ENC_AES_CCMP_128,
              "Stage7 Privacy Exemption does not affect IPv4 frames");

        /* Full 1500B MTU EAP-TLS certificate frame 802.3 <-> 802.11 round-trip */
        eth[12] = 0x88U; eth[13] = 0x8EU;
        memset(eth + 14U, 0x3CU, 1500U);
        CHECK(UkeWifiEthTo80211Data(eth, 1514U, bssid, 99U, dot11, sizeof(dot11), &dot11Len) == 1 &&
              dot11Len == 1532U &&
              UkeWifi80211DataToEth(dot11, dot11Len, rt, sizeof(rt), &rtLen) == 1 &&
              rtLen == 1514U && memcmp(rt, eth, 1514U) == 0,
              "Stage7 full 1500B MTU EAP-TLS frame round-trips cleanly");
    }

    /* ---- 4 & 5. Mock CE/WMI Loopback: WPA2-Ent + IGTK, WPA3-SAE HnP+AC+Confirm+Assoc, H2E, Timeout, BMISS/Kickout, Positive-RSSI ---- */
    {
        UINT8 *bar    = (UINT8 *)calloc(1, UKE_CE_BAR_MIN_SIZE);
        UINT8 *cePool = (UINT8 *)calloc(1, UKE_CE_DMA_POOL_MIN_SIZE);
        UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1, sizeof(UKE_WMI_CTX));
        UKE_CE_STATE ce;
        MOCK_S7_ENV env;
        MOCK_S7_TIME_CTX tctx;
        UKE_WMI_STA_CONNECT_PARAMS cp;
        UKE_WMI_STA_CONNECT_RESULT cr;
        UKE_WMI_RX_AUTH_FRAME rxAuth;
        UKE_WMI_INSTALL_KEY_PARAMS kp;
        UINT8 saePay[UKE_WMI_SAE_MAX_AUTH_BODY];
        UINT32 saePayLen = 0U;
        UINT32 startPhy = 0U, startCenter1 = 0U;
        UINT32 rc;

        CHECK(bar && cePool && wmi, "Stage7 alloc loopback buffers");
        CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, cePool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK,
              "Stage7 CE init");

        memset(&env, 0, sizeof(env));
        env.Ce = &ce;
        env.StaMac[0] = 0x02; env.StaMac[1] = 0x00; env.StaMac[2] = 0x67; env.StaMac[3] = 0x50; env.StaMac[4] = 0x00; env.StaMac[5] = 0x33;
        env.TargetBssid[0] = 0x50; env.TargetBssid[1] = 0xC7; env.TargetBssid[2] = 0xBF; env.TargetBssid[3] = 0xAA; env.TargetBssid[4] = 0xBB; env.TargetBssid[5] = 0xCC;

        tctx.Env = &env;
        tctx.Wmi = wmi;

        wmi->Ce               = &ce;
        wmi->WmiEpId          = 2U;
        wmi->WmiMaxMsgSize    = 2048U;
        wmi->WmiTxCredits     = 4U;
        wmi->WmiReadyReceived = 1U;
        wmi->VdevCreated      = 1U;
        memcpy(wmi->MacAddr, env.StaMac, 6U);
        wmi->Ops.GetTimeUs    = MockS7GetTimeUs;
        wmi->Ops.DelayUs      = MockS7DelayUs;
        wmi->Ops.OnLinkLost   = MockS7OnLinkLost;
        wmi->Ops.UserCtx      = &tctx;

        /* 4a. Simulated WPA2-Enterprise SHA-256 + PMF + PMKID connect + PTK/GTK/IGTK install */
        memset(&cp, 0, sizeof(cp));
        memset(&cr, 0, sizeof(cr));
        cp.VdevId      = 0U;
        cp.IsProtected = 1U;
        cp.IsMfp       = 1U;
        cp.ChanFreqMhz = 5180U;
        cp.BeaconInterval = 100U;
        cp.CapInfo     = 0x0431U;
        cp.TimeoutMs   = 2000U;
        memcpy(cp.Bssid, env.TargetBssid, 6U);
        cp.SsidLen     = 8U;
        memcpy(cp.Ssid, "Corp-1X!", 8U);
        {
            UKE_WIFI_RSN_BUILD_PARAMS bp;
            UINT32 rLen = 0U;
            memset(&bp, 0, sizeof(bp));
            bp.GroupDataCipher = UKE_WIFI_RSN_CIPHER_CCMP;
            bp.PairwiseCipher  = UKE_WIFI_RSN_CIPHER_CCMP;
            bp.AkmType         = UKE_WIFI_RSN_AKM_1X_SHA256;
            bp.MfpCapable      = 1U;
            bp.MfpRequired     = 1U;
            bp.HasPmkid        = 1U;
            memset(bp.Pmkid, 0x42, 16U);
            bp.GroupMgmtCipher = UKE_WIFI_RSN_CIPHER_BIP_CMAC_128;
            CHECK(UkeWifiBuildRsnIe(&bp, cp.RsnIe, sizeof(cp.RsnIe), &rLen) == 1, "Stage7 build Corp-1X RSN IE");
            cp.RsnIeLen = (UINT16)rLen;
        }
        rc = UkeWmiConnectSta(wmi, &cp, &cr);
        CHECK(rc == UKE_WMI_OK &&
              cr.AssocId == 9U &&
              (env.LastVdevStartFlags & 0x02U) != 0U &&
              (env.LastPeerAssocFlags & (UKE_WMI_PEER_FLAG_PMF | UKE_WMI_PEER_FLAG_NEED_PTK_4_WAY)) ==
                  (UKE_WMI_PEER_FLAG_PMF | UKE_WMI_PEER_FLAG_NEED_PTK_4_WAY),
              "Stage7 WPA2-Enterprise SHA-256 + PMF connect succeeds with exact VDEV/PEER PMF flags");

        /* Install PTK + GTK + IGTK (key_ix 4, AES_CMAC, GROUP|RX_USAGE) + AUTHORIZE */
        memset(&kp, 0, sizeof(kp));
        kp.VdevId = 0U; memcpy(kp.PeerMac, env.TargetBssid, 6U);
        kp.KeyLen = 16U; kp.KeyIndex = 0U; kp.KeyFlags = UKE_WMI_KEY_FLAG_PAIRWISE; kp.KeyCipher = UKE_WMI_CIPHER_AES_CCM;
        memset(kp.KeyData, 0x11, 16U);
        CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK, "Stage7 PTK install");
        CHECK(UkeWmiSendPeerSetParam(wmi, 0U, env.TargetBssid, UKE_WMI_PEER_PARAM_AUTHORIZE, 1U) == UKE_WMI_OK, "Stage7 peer authorize");

        kp.KeyIndex = 1U; kp.KeyFlags = UKE_WMI_KEY_FLAG_GROUP; kp.KeyCipher = UKE_WMI_CIPHER_AES_CCM;
        memset(kp.KeyData, 0x22, 16U);
        CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK, "Stage7 GTK install");

        kp.KeyIndex = 4U; kp.KeyFlags = UKE_WMI_KEY_FLAG_GROUP | UKE_WMI_KEY_FLAG_RX_USAGE; kp.KeyCipher = UKE_WMI_CIPHER_AES_CMAC;
        memset(kp.KeyData, 0x44, 16U);
        CHECK(UkeWmiSendInstallKey(wmi, &kp) == UKE_WMI_OK, "Stage7 IGTK install (AES_CMAC, key_ix 4)");
        MockS7ProcessCe3(&env, wmi);
        CHECK(env.InstallKeySeen == 3U && env.IgtkInstallSeen == 1U && env.PeerAuthSeen == 1U,
              "Stage7 CE3 received PTK + GTK + IGTK + PEER_AUTHORIZE");

        /* 4b. Simulated WPA3-SAE HnP connect: Commit -> Anti-Clogging (76) -> Commit retry -> Confirm -> Assoc -> VDEV_UP */
        {
            UINT8 scalar[32], elem[64], confirm[32];
            memset(scalar, 0x1A, sizeof(scalar));
            memset(elem, 0x2B, sizeof(elem));
            memset(confirm, 0x3C, sizeof(confirm));

            env.SaeCommitTxCount       = 0U;
            env.SaeConfirmTxCount      = 0U;
            env.InjectAntiCloggingOnce = 1U;
            env.ExpectH2eCommit        = 0U;
            memset(&cr, 0, sizeof(cr));
            {
                UKE_WIFI_RSN_BUILD_PARAMS bp;
                UINT32 rLen = 0U;
                memset(&bp, 0, sizeof(bp));
                bp.GroupDataCipher = UKE_WIFI_RSN_CIPHER_CCMP;
                bp.PairwiseCipher  = UKE_WIFI_RSN_CIPHER_CCMP;
                bp.AkmType         = UKE_WIFI_RSN_AKM_SAE;
                bp.MfpCapable      = 1U;
                bp.MfpRequired     = 1U;
                bp.GroupMgmtCipher = UKE_WIFI_RSN_CIPHER_BIP_CMAC_128;
                CHECK(UkeWifiBuildRsnIe(&bp, cp.RsnIe, sizeof(cp.RsnIe), &rLen) == 1, "Stage7 build SAE RSN IE");
                cp.RsnIeLen = (UINT16)rLen;
            }

            CHECK(UkeWmiStaPrepareChannel(wmi, &cp, &startPhy, &startCenter1, &cr) == UKE_WMI_OK,
                  "Stage7 SAE PrepareChannel (VDEV_START + PEER_CREATE)");

            /* Commit #1 (no token) -> AP responds status=76 + 32B Anti-Clogging Token */
            CHECK(UkeWmiBuildSaeCommitPayload(0U, 19U, scalar, 32U, elem, 64U, NULL, 0U, NULL, 0U,
                                              saePay, sizeof(saePay), &saePayLen) == 1 && saePayLen == 98U,
                  "Stage7 build SAE HnP Commit #1 payload (98 B)");
            rc = UkeWmiStaExchangeAuthFrame(wmi, 0U, 5180U, env.TargetBssid,
                                            UKE_WMI_AUTH_ALGO_SAE, 1U, UKE_WMI_AUTH_STATUS_SUCCESS,
                                            saePay, saePayLen, 1U, 1500U, &rxAuth);
            CHECK(rc == UKE_WMI_OK &&
                  rxAuth.AuthAlgo == UKE_WMI_AUTH_ALGO_SAE &&
                  rxAuth.AuthSeq == 1U &&
                  rxAuth.StatusCode == UKE_WMI_AUTH_STATUS_ANTI_CLOG_REQ &&
                  rxAuth.BodyLen == 40U,
                  "Stage7 SAE Commit #1 captures AP Anti-Clogging Token (status=76, 40 B body)");

            /* Commit #2 (echoing 32B token from rxAuth.Body + 8) -> AP responds status=0 */
            CHECK(UkeWmiBuildSaeCommitPayload(0U, 19U, scalar, 32U, elem, 64U,
                                              rxAuth.Body + 8U, rxAuth.BodyLen - 8U,
                                              NULL, 0U,
                                              saePay, sizeof(saePay), &saePayLen) == 1 && saePayLen == 130U,
                  "Stage7 build SAE HnP Commit #2 payload with Anti-Clogging Token (130 B)");
            rc = UkeWmiStaExchangeAuthFrame(wmi, 0U, 5180U, env.TargetBssid,
                                            UKE_WMI_AUTH_ALGO_SAE, 1U, UKE_WMI_AUTH_STATUS_SUCCESS,
                                            saePay, saePayLen, 1U, 1500U, &rxAuth);
            CHECK(rc == UKE_WMI_OK && rxAuth.StatusCode == 0U && rxAuth.BodyLen == 104U,
                  "Stage7 SAE Commit #2 succeeds (status=0, 104 B peer Commit body)");

            /* Confirm -> AP responds status=0 */
            CHECK(UkeWmiBuildSaeConfirmPayload(1U, confirm, 32U, saePay, sizeof(saePay), &saePayLen) == 1 && saePayLen == 34U,
                  "Stage7 build SAE Confirm payload (34 B)");
            rc = UkeWmiStaExchangeAuthFrame(wmi, 0U, 5180U, env.TargetBssid,
                                            UKE_WMI_AUTH_ALGO_SAE, 2U, UKE_WMI_AUTH_STATUS_SUCCESS,
                                            saePay, saePayLen, 2U, 1500U, &rxAuth);
            CHECK(rc == UKE_WMI_OK && rxAuth.AuthSeq == 2U && rxAuth.StatusCode == 0U && rxAuth.BodyLen == 40U,
                  "Stage7 SAE Confirm succeeds (status=0, 40 B peer Confirm body)");

            /* Assoc + PEER_ASSOC + VDEV_UP */
            rc = UkeWmiStaAssocAndUp(wmi, &cp, startPhy, startCenter1, &cr);
            CHECK(rc == UKE_WMI_OK && cr.AssocId == 9U &&
                  env.SaeCommitTxCount == 2U && env.SaeConfirmTxCount == 1U,
                  "Stage7 SAE HnP full handshake + Assoc + VDEV_UP succeeds");
        }

        /* 4c. Simulated WPA3-SAE H2E Commit (status 126 + Ext IE 255/93 & 255/92) + RSNXE in Assoc Req */
        {
            UINT8 scalar[32], elem[64], tok[16], rej[2] = { 20U, 0U };
            UINT32 rsnxeLen = 0U;
            memset(scalar, 0x55, sizeof(scalar));
            memset(elem, 0x66, sizeof(elem));
            memset(tok, 0x77, sizeof(tok));

            env.ExpectH2eCommit = 1U;
            env.SaeCommitTxCount = 0U;
            CHECK(UkeWmiBuildSaeCommitPayload(1U, 19U, scalar, 32U, elem, 64U, tok, 16U, rej, 2U,
                                              saePay, sizeof(saePay), &saePayLen) == 1,
                  "Stage7 build SAE H2E Commit payload with Ext IE 255/93 & 255/92");
            /* Verify Ext IE 255/93 immediately follows Group(2)+Scalar(32)+Element(64) = offset 98 */
            CHECK(saePayLen == 98U + 19U + 5U &&
                  saePay[98] == 255U && saePay[99] == 17U && saePay[100] == 93U &&
                  saePay[117] == 255U && saePay[118] == 3U && saePay[119] == 92U,
                  "Stage7 SAE H2E Commit places Ext IE 255/93 (token) & 255/92 (rejected groups) after Element");

            CHECK(UkeWmiStaPrepareChannel(wmi, &cp, &startPhy, &startCenter1, &cr) == UKE_WMI_OK, "Stage7 H2E PrepareChannel");
            rc = UkeWmiStaExchangeAuthFrame(wmi, 0U, 5180U, env.TargetBssid,
                                            UKE_WMI_AUTH_ALGO_SAE, 1U, UKE_WMI_AUTH_STATUS_SAE_H2E,
                                            saePay, saePayLen, 1U, 1500U, &rxAuth);
            CHECK(rc == UKE_WMI_OK && rxAuth.StatusCode == UKE_WMI_AUTH_STATUS_SAE_H2E,
                  "Stage7 SAE H2E Commit exchange succeeds with status 126");

            CHECK(UkeWifiBuildRsnxeH2eIe(cp.ExtraIes, sizeof(cp.ExtraIes), &rsnxeLen) == 1, "Stage7 build RSNXE for Assoc");
            cp.ExtraIeLen = (UINT16)rsnxeLen;
            rc = UkeWmiStaAssocAndUp(wmi, &cp, startPhy, startCenter1, &cr);
            CHECK(rc == UKE_WMI_OK && env.LastAssocReqLen > 32U &&
                  UkeWifiParseRsnxeH2e(env.LastAssocReq + 28U, env.LastAssocReqLen - 28U) == 1,
                  "Stage7 SAE H2E AssocReq carries exact RSNXE H2E IE");
            cp.ExtraIeLen = 0U;
            env.ExpectH2eCommit = 0U;
        }

        /* 4d. SAE Confirm Timeout + Failure Cleanup (VDEV_STOP + PEER_DELETE) */
        {
            UINT32 prevStop = env.VdevStopSeen;
            UINT32 prevDel  = env.PeerDeleteSeen;
            UINT8 confirm[32];
            memset(confirm, 0x99, sizeof(confirm));

            CHECK(UkeWmiStaPrepareChannel(wmi, &cp, &startPhy, &startCenter1, &cr) == UKE_WMI_OK, "Stage7 timeout PrepareChannel");
            env.DropConfirmOnce = 1U;
            (void)UkeWmiBuildSaeConfirmPayload(1U, confirm, 32U, saePay, sizeof(saePay), &saePayLen);
            rc = UkeWmiStaExchangeAuthFrame(wmi, 0U, 5180U, env.TargetBssid,
                                            UKE_WMI_AUTH_ALGO_SAE, 2U, 0U,
                                            saePay, saePayLen, 2U, 50U, &rxAuth);
            CHECK(rc == UKE_WMI_ERR_AUTH_TIMEOUT && wmi->ConnectCaptureActive == 0U,
                  "Stage7 dropped SAE Confirm returns UKE_WMI_ERR_AUTH_TIMEOUT and clears capture");
            UkeWmiStaCleanupFailedConnect(wmi, 0U, env.TargetBssid, 1U);
            MockS7ProcessCe3(&env, wmi);
            CHECK(env.VdevStopSeen == prevStop + 1U && env.PeerDeleteSeen == prevDel + 1U,
                  "Stage7 SAE failure cleanup sends VDEV_STOP + PEER_DELETE");
        }

        /* 5a. Positive firmware RSSI bug fix in UkeWmiHandleMgmtRxEvent (must use snr-96 instead of clamping to 0 dBm full bars!) */
        {
            UINT8 bcn[64];
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            memset(bcn, 0, sizeof(bcn));
            bcn[0] = 0x80U;
            bcn[16] = 0x10; bcn[17] = 0x20; bcn[18] = 0x30; bcn[19] = 0x40; bcn[20] = 0x50; bcn[21] = 0x60;
            bcn[36] = 0U; bcn[37] = 6U; memcpy(bcn + 38U, "Far_AP", 6U);
            wmi->ApCount = 0U;
            MockS7InjectMgmtRx(&env, bcn, 44U, 2412U, +7, 15U); /* bogus positive rssi=+7, real snr=15 => -81 dBm */
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            CHECK(wmi->ApCount == 1U && wmi->Aps[0].RssiDbm == -81,
                  "Stage7 positive FW RSSI (+7) falls back to snr-96 (-81 dBm) instead of full bars");
        }

        /* 5b. Out-of-range firmware link-lost events: WMI_ROAM_EVENTID (BMISS) & WMI_PEER_STA_KICKOUT_EVENTID */
        {
            UINT8 roamEvt[16];
            UINT8 kickEvt[12];

            /* Non-BMISS roam event (reason=2) must NOT trigger link-lost */
            WriteLe32(roamEvt, 0U, UKE_WMITLV_SET_HDR(0x0010U, 12U));
            WriteLe32(roamEvt, 4U, 0U); /* vdev_id */
            WriteLe32(roamEvt, 8U, 2U); /* non-BMISS reason */
            WriteLe32(roamEvt, 12U, 0U);
            MockS7InjectWmiEvt(&env, UKE_WMI_ROAM_EVENTID, roamEvt, sizeof(roamEvt));
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            CHECK(env.LinkLostCount == 0U, "Stage7 non-BMISS WMI_ROAM_EVENTID ignored");

            /* BMISS roam event (reason=1) MUST trigger OnLinkLost */
            WriteLe32(roamEvt, 8U, UKE_WMI_ROAM_REASON_BMISS);
            MockS7InjectWmiEvt(&env, UKE_WMI_ROAM_EVENTID, roamEvt, sizeof(roamEvt));
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            CHECK(env.LinkLostCount == 1U && env.LastLinkLostReason == UKE_WMI_ROAM_REASON_BMISS,
                  "Stage7 WMI_ROAM_EVENTID BMISS triggers OnLinkLost");

            /* WMI_PEER_STA_KICKOUT_EVENTID MUST trigger OnLinkLost */
            WriteLe32(kickEvt, 0U, UKE_WMITLV_SET_HDR(0x0010U, 8U));
            memcpy(kickEvt + 4U, env.TargetBssid, 6U);
            kickEvt[10] = 0U; kickEvt[11] = 0U;
            MockS7InjectWmiEvt(&env, UKE_WMI_PEER_STA_KICKOUT_EVENTID, kickEvt, sizeof(kickEvt));
            while (UkeWmiPumpRxOnce(wmi) == UKE_CE_OK) {}
            CHECK(env.LinkLostCount == 2U &&
                  wmi->PeerKickoutEventCount == 1U &&
                  wmi->RoamBmissEventCount == 1U,
                  "Stage7 WMI_PEER_STA_KICKOUT_EVENTID triggers OnLinkLost & increments counters");
        }

        /* 5c. 5 GHz HE160 connect encodes center1/center2, phymode=20 and two HE MCS entries */
        {
            const UINT32 kNeedFlags = UKE_WMI_PEER_FLAG_HE | UKE_WMI_PEER_FLAG_VHT |
                                      UKE_WMI_PEER_FLAG_LDPC | UKE_WMI_PEER_FLAG_40MHZ |
                                      UKE_WMI_PEER_FLAG_80MHZ | UKE_WMI_PEER_FLAG_160MHZ;
            memset(&cp, 0, sizeof(cp));
            memset(&cr, 0, sizeof(cr));
            cp.VdevId        = 0U;
            cp.IsProtected   = 1U;
            cp.IsMfp         = 1U;
            cp.ChanFreqMhz   = 5240U;
            cp.BeaconInterval = 100U;
            cp.CapInfo       = 0x0431U;
            cp.TimeoutMs     = 2000U;
            memcpy(cp.Bssid, env.TargetBssid, 6U);
            cp.SsidLen = 7U;
            memcpy(cp.Ssid, "He160AP", 7U);
            cp.ApHasVht      = 1U;
            cp.ApHasHe       = 1U;
            cp.ApBwMhz       = 160U;
            cp.CenterFreq1Mhz = 5210U;
            cp.CenterFreq2Mhz = 5250U;
            cp.ApPhyMode     = UKE_WMI_PHYMODE_11AX_HE160;
            cp.ApVhtCaps     = 0x338A59B2U;
            cp.ApHeMacInfo   = 0x10090B00U;
            cp.ApHeMacInfoExt = 0U;
            cp.ApHePhyInfo[0] = 0x894C300CU;
            cp.ApHePhyInfo[1] = 0xFAFF0000U;
            cp.ApHePhyInfo[2] = 0xFAFFU;
            cp.ApHeOps       = 0x00007FF8U;
            env.InjectAssocRespHeCaps = 1U;
            rc = UkeWmiConnectSta(wmi, &cp, &cr);
            env.InjectAssocRespHeCaps = 0U;
            CHECK(rc == UKE_WMI_OK &&
                  cr.NegotiatedPhyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
                  cr.NegotiatedCenterFreq1Mhz == 5210U &&
                  cr.NegotiatedCenterFreq2Mhz == 5250U &&
                  cr.NegotiatedLinkSpeedKbps == 2401000U,
                  "Stage7 HE160 connect returns phymode=20, center1=5210, center2=5250, link=2401 Mbps");
            CHECK(env.LastVdevStartLen == 168U &&
                  env.LastVdevStartFreq == 5240U &&
                  env.LastVdevStartCenter1 == 5210U &&
                  env.LastVdevStartCenter2 == 5250U &&
                  (env.LastVdevStartChanInfo & 0x3FU) == UKE_WMI_PHYMODE_11AX_HE160 &&
                  (env.LastVdevStartChanInfo & UKE_WMI_CHAN_INFO_DFS) == 0U &&
                  env.LastVdevStartHeOps == 0x00007FF8U,
                  "Stage7 HE160 VDEV_START 168 B: freq=5240 center1=5210 center2=5250 chanmode=20 HE ops");
            CHECK(env.LastPeerAssocLen == 348U &&
                  env.LastPeerAssocPhyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
                  env.LastPeerAssocHeMcsCount == 2U &&
                  (env.LastPeerAssocFlags & kNeedFlags) == kNeedFlags,
                  "Stage7 HE160 PEER_ASSOC 348 B: 160 MHz peer flag, phymode=20, 2 HE-MCS entries");

            /* QCN IE advertises HE-MCS12/13 (4K-QAM): 160MHz -> 2882.3 Mbps */
            memset(&cr, 0, sizeof(cr));
            env.InjectAssocRespHeCaps = 1U;
            env.InjectAssocRespQcnMcs13 = 1U;
            rc = UkeWmiConnectSta(wmi, &cp, &cr);
            env.InjectAssocRespQcnMcs13 = 0U;
            CHECK(rc == UKE_WMI_OK &&
                  cr.NegotiatedPhyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
                  cr.NegotiatedHeMcs1213Map == 0x0303U &&
                  cr.AssocQcnPresent == 1U &&
                  cr.AssocQcnSupp80 == 3U &&
                  cr.AssocQcnSupp160 == 3U &&
                  cr.NegotiatedLinkSpeedKbps == 2882300U,
                  "Stage7 HE160 QCN map=0x303 yields 2882.3 Mbps link");
            CHECK(env.LastAssocReqLen >= 10U &&
                  env.LastAssocReq[env.LastAssocReqLen - 10U] == 0xDDU &&
                  env.LastAssocReq[env.LastAssocReqLen - 9U] == 0x08U &&
                  env.LastAssocReq[env.LastAssocReqLen - 4U] == 0x09U &&
                  env.LastAssocReq[env.LastAssocReqLen - 3U] == 0x02U &&
                  env.LastAssocReq[env.LastAssocReqLen - 2U] == 0x03U &&
                  env.LastAssocReq[env.LastAssocReqLen - 1U] == 0x03U,
                  "Stage7 5G HE AssocReq ends with QCN he_mcs13_attr 03 03");
            CHECK(env.LastPeerAssocLen == 348U &&
                  env.LastPeerAssocHeMcsCount == 2U &&
                  env.LastPeerAssocHeRxMap0 == 0x0003FFFAU &&
                  env.LastPeerAssocHeTxMap0 == 0x0003FFFAU &&
                  env.LastPeerAssocHeRxMap1 == 0x0003FFFAU &&
                  env.LastPeerAssocHeTxMap1 == 0x0003FFFAU,
                  "Stage7 4K HE160 PEER_ASSOC uses 0x3FFFA in both 80/160 entries");

            /* Same QCN capability on 80MHz: 1441.1 Mbps and one HE-MCS entry */
            {
                UKE_WMI_STA_CONNECT_PARAMS cp80 = cp;
                cp80.ApBwMhz = 80U;
                cp80.CenterFreq1Mhz = 5210U;
                cp80.CenterFreq2Mhz = 0U;
                cp80.ApPhyMode = UKE_WMI_PHYMODE_11AX_HE80;
                memset(&cr, 0, sizeof(cr));
                env.InjectAssocRespHeCaps = 1U;
                env.InjectAssocRespQcnMcs13 = 1U;
                rc = UkeWmiConnectSta(wmi, &cp80, &cr);
                env.InjectAssocRespQcnMcs13 = 0U;
                CHECK(rc == UKE_WMI_OK &&
                      cr.NegotiatedPhyMode == UKE_WMI_PHYMODE_11AX_HE80 &&
                      cr.NegotiatedCenterFreq2Mhz == 0U &&
                      cr.NegotiatedHeMcs1213Map == 0x0303U &&
                      cr.NegotiatedLinkSpeedKbps == 1441100U,
                      "Stage7 HE80 QCN map=0x303 yields 1441.1 Mbps link");
                CHECK(env.LastPeerAssocHeMcsCount == 1U &&
                      env.LastPeerAssocHeRxMap0 == 0x0003FFFAU &&
                      env.LastPeerAssocHeTxMap0 == 0x0003FFFAU,
                      "Stage7 4K HE80 PEER_ASSOC uses one 0x3FFFA entry");
            }

            /* AssocResp without HE/VHT caps downgrades to HT40: Center2 must clear. */
            memset(&cr, 0, sizeof(cr));
            env.InjectAssocRespHeCaps = 0U;
            rc = UkeWmiConnectSta(wmi, &cp, &cr);
            CHECK(rc == UKE_WMI_OK &&
                  cr.NegotiatedPhyMode == UKE_WMI_PHYMODE_11NA_HT40 &&
                  cr.NegotiatedCenterFreq1Mhz == 5210U &&
                  cr.NegotiatedCenterFreq2Mhz == 0U,
                  "Stage7 AssocResp downgrade clears NegotiatedCenterFreq2Mhz");
        }

        UkeCeTeardown(&ce);
        free(bar); free(cePool); free(wmi);
    }

    /* ---- 6. Stale BSS Cache Aging, HostTimeStamp, Protected BSSID & Oldest-First Eviction (#23) ---- */
    {
        UKE_WIFI_BSS_CACHE *bc = (UKE_WIFI_BSS_CACHE *)calloc(1U, sizeof(*bc));
        UINT8 bcn[64];
        UINT8 bssidGone[6] = { 0x44, 0xF7, 0x70, 0xAA, 0x00, 0x01 };
        UINT8 bssidLive[6] = { 0x44, 0xF7, 0x70, 0xAA, 0x00, 0x02 };
        UINT8 bssidConn[6] = { 0x44, 0xF7, 0x70, 0xAA, 0x00, 0x03 };
        UINT32 gen, pruned, i;
        CHECK(bc != NULL, "Stage7 alloc BSS cache for aging tests");
        if (bc != NULL) {
            UkeWifiBssCacheReset(bc);
            memset(bcn, 0, sizeof(bcn));
            bcn[0] = 0x80U; bcn[32] = 100U; bcn[34] = 0x31U;
            bcn[36] = 0U; bcn[37] = 6U; memcpy(bcn + 38U, "HomeAP", 6U);

            /* Scan #1 @ t=1s: hear GoneAP (-35 dBm full bars!), LiveAP (-72 dBm), ConnAP (-60 dBm) */
            gen = UkeWifiBssCacheBeginFullScan(bc);
            CHECK(gen == 1U, "Stage7 BeginFullScan increments ScanGen to 1");
            memcpy(bcn + 16U, bssidGone, 6U);
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 5180U, -35, 1000000ULL, 133800000010000000ULL) == 1,
                  "Stage7 upsert GoneAP full-bar in scan 1");
            memcpy(bcn + 16U, bssidLive, 6U);
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 2412U, -72, 1000000ULL, 133800000010000000ULL) == 1,
                  "Stage7 upsert LiveAP in scan 1");
            memcpy(bcn + 16U, bssidConn, 6U);
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 5200U, -60, 1000000ULL, 133800000010000000ULL) == 1,
                  "Stage7 upsert ConnAP in scan 1");
            CHECK(bc->Count == 3U && bc->Entries[0].LastSeenHostTime == 133800000010000000ULL,
                  "Stage7 HostTimeStamp recorded accurately on beacon arrival");

            /* Scan #2 @ t=6s: GoneAP & ConnAP not heard (1 missed scan -> kept; LiveAP refreshed) */
            gen = UkeWifiBssCacheBeginFullScan(bc);
            memcpy(bcn + 16U, bssidLive, 6U);
            (void)UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 2412U, -74, 6000000ULL, 133800000060000000ULL);
            pruned = UkeWifiBssCachePruneStale(bc, 6000000ULL, UKE_WIFI_BSS_DEFAULT_TTL_US, 1U, 2U, bssidConn);
            CHECK(pruned == 0U && bc->Count == 3U, "Stage7 1 missed scan does not prematurely evict");

            /* Scan #3 @ t=12s: GoneAP & ConnAP still not heard (2 missed scans -> GoneAP EVICTED, ConnAP protected!) */
            gen = UkeWifiBssCacheBeginFullScan(bc);
            memcpy(bcn + 16U, bssidLive, 6U);
            (void)UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 2412U, -75, 12000000ULL, 133800000120000000ULL);
            pruned = UkeWifiBssCachePruneStale(bc, 12000000ULL, UKE_WIFI_BSS_DEFAULT_TTL_US, 1U, 2U, bssidConn);
            CHECK(pruned == 1U && bc->Count == 2U,
                  "Stage7 departed full-bar GoneAP evicted after 2 missed full scans; protected ConnAP kept");

            /* Scan #4 @ t=45s (past 30s TTL): ConnAP unprotected -> EVICTED cleanly; LiveAP refreshed -> kept */
            gen = UkeWifiBssCacheBeginFullScan(bc);
            memcpy(bcn + 16U, bssidLive, 6U);
            (void)UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 2412U, -76, 45000000ULL, 133800000450000000ULL);
            pruned = UkeWifiBssCachePruneStale(bc, 45000000ULL, UKE_WIFI_BSS_DEFAULT_TTL_US, 1U, 2U, NULL);
            CHECK(pruned == 1U && bc->Count == 1U &&
                  memcmp(bc->Entries[0].Bssid, bssidLive, 6U) == 0 &&
                  bc->Entries[0].RssiDbm == -76,
                  "Stage7 unprotected stale ConnAP evicted past 30s TTL; live AP retained with updated RSSI");

            /* Cache-full eviction: oldest unseen full-bar (-30 dBm) AP MUST be evicted before newer weaker (-80 dBm) APs */
            UkeWifiBssCacheReset(bc);
            (void)UkeWifiBssCacheBeginFullScan(bc);
            bcn[16] = 0xDE; bcn[17] = 0xAD; bcn[18] = 0x00; bcn[19] = 0x00; bcn[20] = 0x00; bcn[21] = 0x01;
            (void)UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 5180U, -30, 1000ULL, 1000ULL);
            (void)UkeWifiBssCacheBeginFullScan(bc);
            for (i = 0U; i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
                bcn[16] = 0x02; bcn[17] = 0xAA; bcn[18] = 0xBB; bcn[19] = 0x00; bcn[20] = 0x01; bcn[21] = (UINT8)i;
                (void)UkeWifiBssCacheUpsertEx(bc, bcn, 44U, 2412U, -80, 5000000ULL + i * 1000ULL, 5000000ULL + i);
            }
            {
                UINT32 foundDead = 0U;
                for (i = 0U; i < bc->Count; ++i) {
                    if (bc->Entries[i].Bssid[0] == 0xDE && bc->Entries[i].Bssid[1] == 0xAD) {
                        foundDead = 1U;
                    }
                }
                CHECK(bc->Count == UKE_WIFI_BSS_MAX_ENTRIES && foundDead == 0U,
                      "Stage7 cache-full eviction replaces oldest unseen full-bar (-30 dBm) AP before newer weaker APs");
            }
            free(bc);
        }
    }
}

/* =========================================================================
 * Stage 8 Tests: Primary Channel IE, Leakage Rejection, Anti-False-Disconnect,
 * and 802.11h DFS CSA / ECSA Following (v2.0.34)
 * ========================================================================= */

typedef struct _MOCK_S8_ENV {
    UKE_CE_STATE *Ce;
    UINT64        TimeUs;
    UINT32        Ce2InjectSlot;
    UINT32        Ce3TailSlot;
    UINT32        VdevRestartSeen;
    UINT32        LastRestartBodyLen;
    UINT32        LastRestartFreqMhz;
    UINT32        LastRestartCenter1Mhz;
    UINT32        LastRestartCenter2Mhz;
    UINT32        LastRestartChanInfo;
    UINT32        VdevUpSeen;
    UINT32        LastVdevUpAssocId;
    UINT32        PeerPhyModeSeen;
    UINT32        LastPeerPhyMode;
    UINT32        PeerChWidthSeen;
    UINT32        LastPeerChWidth;
    UINT32        VdevStopSeen;
    UINT32        VdevDownSeen;
    UINT32        PeerDeleteSeen;
    UINT32        FailFirstRestartOnce;
} MOCK_S8_ENV;

static void MockS8InjectWmiEvt(MOCK_S8_ENV *env, UINT32 evtId, const UINT8 *body, UINT32 bodyLen)
{
    UINT8 pkt[1024];
    UINT32 total = UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES + bodyLen;
    if (total > sizeof(pkt)) { return; }
    memset(pkt, 0, total);
    pkt[0] = 2U;
    pkt[1] = 0U;
    WriteLe16(pkt, 2U, (UINT16)(UKE_WMI_CMD_HDR_BYTES + bodyLen));
    WriteLe32(pkt, UKE_HTC_HDR_BYTES, evtId & 0x00FFFFFFU);
    if (bodyLen > 0U && body != NULL) {
        memcpy(pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, body, bodyLen);
    }
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, total, 2U);
}

static void MockS8InjectCredit(MOCK_S8_ENV *env, UINT8 credits)
{
    UINT8 pkt[16];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0U;
    pkt[1] = UKE_HTC_FLAG_RECV_TRAILER;
    WriteLe16(pkt, 2U, 8U);
    pkt[4] = 8U;
    pkt[8] = UKE_HTC_RECORD_CREDITS;
    pkt[9] = 4U;
    pkt[12] = 2U;
    pkt[13] = credits;
    MockFwInjectRx(env->Ce, 2U, &env->Ce2InjectSlot, pkt, 16U, 2U);
}

static void MockS8ProcessCe3(MOCK_S8_ENV *env)
{
    UKE_CE_PIPE *p = &env->Ce->Pipes[3];
    UKE_SRNG_RING *src = &p->PrimaryRing;

    while ((env->Ce3TailSlot * src->EntrySizeDwords) % src->RingSizeDwords != src->SwHpDwords) {
        UINT32 slot = env->Ce3TailSlot % p->NumEntries;
        UINT32 descOff = slot * src->EntrySizeDwords;
        UINT32 len = (src->RingVa[descOff + 1U] >> 16U) & 0xFFFFU;
        const UINT8 *pkt = p->BufPoolVa + ((UINT64)slot * (UINT64)p->BufStride);
        UINT32 cmdId;
        const UINT8 *body;
        UINT32 bodyLen;

        env->Ce3TailSlot++;
        src->SwTpDwords = (env->Ce3TailSlot % p->NumEntries) * src->EntrySizeDwords;
        *src->WbPtrVa = src->SwTpDwords;

        if (len < (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES)) { continue; }
        if ((pkt[1] & UKE_HTC_FLAG_NEED_CREDIT_UPDATE) != 0U) {
            MockS8InjectCredit(env, 1U);
        }
        cmdId   = ReadLe32(pkt, UKE_HTC_HDR_BYTES) & 0x00FFFFFFU;
        body    = pkt + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES;
        bodyLen = len - (UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES);

        if (cmdId == UKE_WMI_VDEV_RESTART_REQUEST_CMDID) {
            UINT8 resp[44];
            UINT32 status = 0U;
            env->VdevRestartSeen++;
            env->LastRestartBodyLen = bodyLen;
            if (bodyLen >= 160U) {
                env->LastRestartFreqMhz    = ReadLe32(body, 136U);
                env->LastRestartCenter1Mhz = ReadLe32(body, 140U);
                env->LastRestartCenter2Mhz = ReadLe32(body, 144U);
                env->LastRestartChanInfo   = ReadLe32(body, 148U);
            }
            if (env->FailFirstRestartOnce != 0U) {
                env->FailFirstRestartOnce = 0U;
                status = 1U;
            }
            memset(resp, 0, sizeof(resp));
            WriteLe32(resp, 0U, UKE_WMITLV_SET_HDR(0x0025U, 40U));
            WriteLe32(resp, 4U, 0U);      /* vdev_id */
            WriteLe32(resp, 12U, 1U);     /* resp_type = RESTART */
            WriteLe32(resp, 16U, status); /* status */
            MockS8InjectWmiEvt(env, UKE_WMI_VDEV_START_RESP_EVENTID, resp, sizeof(resp));
        } else if (cmdId == UKE_WMI_VDEV_UP_CMDID) {
            env->VdevUpSeen++;
            if (bodyLen >= 12U) {
                env->LastVdevUpAssocId = ReadLe32(body, 8U);
            }
        } else if (cmdId == UKE_WMI_PEER_SET_PARAM_CMDID && bodyLen >= 24U) {
            UINT32 pid = ReadLe32(body, 16U);
            UINT32 val = ReadLe32(body, 20U);
            if (pid == UKE_WMI_PEER_PARAM_PHYMODE) {
                env->PeerPhyModeSeen++;
                env->LastPeerPhyMode = val;
            } else if (pid == UKE_WMI_PEER_PARAM_CHWIDTH) {
                env->PeerChWidthSeen++;
                env->LastPeerChWidth = val;
            }
        } else if (cmdId == UKE_WMI_VDEV_STOP_CMDID) {
            env->VdevStopSeen++;
        } else if (cmdId == UKE_WMI_VDEV_DOWN_CMDID) {
            env->VdevDownSeen++;
        } else if (cmdId == UKE_WMI_PEER_DELETE_CMDID) {
            env->PeerDeleteSeen++;
        }
    }
}

static UINT64 MockS8GetTimeUs(void *userCtx)
{
    MOCK_S8_ENV *env = (MOCK_S8_ENV *)userCtx;
    MockS8ProcessCe3(env);
    return env->TimeUs;
}

static void MockS8DelayUs(void *userCtx, UINT32 us)
{
    MOCK_S8_ENV *env = (MOCK_S8_ENV *)userCtx;
    MockS8ProcessCe3(env);
    env->TimeUs += (UINT64)us;
}

static void TestStage8DfsCsaAndAntiDisconnect(void)
{
    /* ---- 1. True Primary Channel IE Parsing (DS IE 3 & HT Op IE 61) + Off-Channel Leakage Rejection ---- */
    {
        UKE_WIFI_BSS_CACHE *bc = (UKE_WIFI_BSS_CACHE *)calloc(1U, sizeof(*bc));
        UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1U, sizeof(*wmi));
        UINT8 bcn5g[96];
        UINT8 bcn2g[96];
        UINT32 pos;
        UINT32 pfreq = 0U;
        static const UINT8 kBssid5g[6] = { 0x88, 0xC3, 0x97, 0xF2, 0x9F, 0x52 };
        static const UINT8 kBssid2g[6] = { 0x88, 0xC3, 0x97, 0xF2, 0x9F, 0x24 };

        CHECK(bc != NULL && wmi != NULL, "Stage8 alloc BSS cache & WMI ctx");
        if (bc != NULL && wmi != NULL) {
            UkeWifiBssCacheReset(bc);

            /* Build 5 GHz Beacon for Xiaomi_F29F on primary ch 52 (5260 MHz, HE80 spanning ch 52..64) */
            memset(bcn5g, 0, sizeof(bcn5g));
            bcn5g[0] = 0x80U; /* Beacon */
            memcpy(bcn5g + 10U, kBssid5g, 6U);
            memcpy(bcn5g + 16U, kBssid5g, 6U);
            bcn5g[32] = 100U; bcn5g[34] = 0x31U;
            pos = 36U;
            bcn5g[pos++] = 0U; bcn5g[pos++] = 11U;
            memcpy(bcn5g + pos, "Xiaomi_F29F", 11U); pos += 11U;
            /* HT Operation IE (tag 61, len 22, byte 0 = primary channel 52) */
            bcn5g[pos++] = 61U; bcn5g[pos++] = 22U;
            bcn5g[pos++] = 52U; bcn5g[pos++] = 0x05U; /* sec above + 40MHz */
            pos += 20U;

            CHECK(UkeWifiExtractPrimaryFreqFromIes(bcn5g + 36U, pos - 36U, 5320U, &pfreq) == 1 &&
                  pfreq == 5260U,
                  "Stage8 HT Op IE resolves true primary ch 52 (5260 MHz) despite ch 64 (5320 MHz) leakage RX");

            /* First hear on-channel ch 52 at strong -23 dBm */
            (void)UkeWifiBssCacheBeginFullScan(bc);
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn5g, pos, 5260U, -23, 1000000ULL, 10000000ULL) == 1,
                  "Stage8 upsert on-channel ch 52 beacon (-23 dBm)");
            CHECK(bc->Count == 1U && bc->Entries[0].FreqMhz == 5260U &&
                  bc->Entries[0].Channel == 52U && bc->Entries[0].RssiDbm == -23,
                  "Stage8 ch 52 entry stored with true primary ch 52 and -23 dBm");

            /* Next hear adjacent-channel leakage on ch 64 (5320 MHz) at weak -75 dBm */
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn5g, pos, 5320U, -75, 1100000ULL, 11000000ULL) == 1,
                  "Stage8 process ch 64 leakage beacon");
            CHECK(bc->Entries[0].FreqMhz == 5260U &&
                  bc->Entries[0].Channel == 52U &&
                  bc->Entries[0].RssiDbm == -23 &&
                  bc->Entries[0].LinkQuality == 100U,
                  "Stage8 ch 64 leakage does NOT overwrite ch 52 primary channel or -23 dBm RSSI");

            /* Also verify UkeWmiParseMgmtFrame80211 resolves ch 52 and preserves -23 dBm */
            CHECK(UkeWmiParseMgmtFrame80211(wmi, bcn5g, pos, 5260U, -23) == 1 &&
                  UkeWmiParseMgmtFrame80211(wmi, bcn5g, pos, 5320U, -75) == 1 &&
                  wmi->ApCount == 1U &&
                  wmi->Aps[0].ChannelFreqMhz == 5260U &&
                  wmi->Aps[0].RssiDbm == -23,
                  "Stage8 WMI parser preserves true primary ch 52 (5260 MHz) and -23 dBm against ch 64 leakage");

            /* Build 2.4 GHz Beacon on ch 6 (DS Parameter Set IE tag 3 = 6), leaked on ch 5 (2432 MHz) */
            memset(bcn2g, 0, sizeof(bcn2g));
            bcn2g[0] = 0x80U;
            memcpy(bcn2g + 10U, kBssid2g, 6U);
            memcpy(bcn2g + 16U, kBssid2g, 6U);
            bcn2g[32] = 100U; bcn2g[34] = 0x31U;
            pos = 36U;
            bcn2g[pos++] = 0U; bcn2g[pos++] = 7U;
            memcpy(bcn2g + pos, "Home_2G", 7U); pos += 7U;
            bcn2g[pos++] = 3U; bcn2g[pos++] = 1U; bcn2g[pos++] = 6U; /* DS Param Set ch 6 */

            CHECK(UkeWifiExtractPrimaryFreqFromIes(bcn2g + 36U, pos - 36U, 2432U, &pfreq) == 1 &&
                  pfreq == 2437U,
                  "Stage8 DS Param Set IE resolves true primary ch 6 (2437 MHz) despite ch 5 leakage");
            CHECK(UkeWifiBssCacheUpsertEx(bc, bcn2g, pos, 2437U, -38, 2000000ULL, 20000000ULL) == 1 &&
                  UkeWifiBssCacheUpsertEx(bc, bcn2g, pos, 2432U, -72, 2100000ULL, 21000000ULL) == 1 &&
                  bc->Count == 2U &&
                  bc->Entries[1].FreqMhz == 2437U && bc->Entries[1].Channel == 6U &&
                  bc->Entries[1].RssiDbm == -38,
                  "Stage8 2.4 GHz ch 5 leakage does NOT overwrite ch 6 primary channel or -38 dBm RSSI");

            /* Verify UkeWifiBssCacheUpdateChannel moves Xiaomi_F29F cleanly from ch 52 -> ch 36 */
            CHECK(UkeWifiBssCacheUpdateChannel(bc, kBssid5g, 5180U, 5000000ULL, 50000000ULL) == 1 &&
                  bc->Entries[0].FreqMhz == 5180U &&
                  bc->Entries[0].Channel == 36U &&
                  bc->Entries[0].BandId == UKE_WIFI_BAND_ID_5000 &&
                  bc->Entries[0].MissedScans == 0U,
                  "Stage8 UkeWifiBssCacheUpdateChannel updates connected AP to ch 36 (5180 MHz)");
        }
        free(bc);
        free(wmi);
    }

    /* ---- 2. Anti-False-Disconnect on 5 GHz DFS vs Non-DFS + Unconnected Eviction Preserved ---- */
    {
        UINT32 missed = 0U;
        UINT32 missMax = 0U;

        /* Factory ROM aligned constants check */
        CHECK(UKE_WIFI_BSS_DEFAULT_TTL_US == 30000000ULL &&
              UKE_WIFI_BSS_MAX_MISSED_SCANS == 2U &&
              UKE_WIFI_CONN_MAX_MISSED_SCANS_NON_DFS == 4U &&
              UKE_WIFI_CONN_MAX_MISSED_SCANS_DFS == 5U &&
              UKE_WIFI_CONN_IDLE_LOSS_US == 50000000ULL,
              "Stage8 factory-aligned aging & connected out-of-range thresholds verified");

        CHECK(UkeWifiIsDfsFreqMhz(5260U) == 1 && UkeWifiIsDfsFreqMhz(5320U) == 1 &&
              UkeWifiIsDfsFreqMhz(5500U) == 1 && UkeWifiIsDfsFreqMhz(5720U) == 1 &&
              UkeWifiIsDfsFreqMhz(2412U) == 0 && UkeWifiIsDfsFreqMhz(5180U) == 0 &&
              UkeWifiIsDfsFreqMhz(5745U) == 0,
              "Stage8 UkeWifiIsDfsFreqMhz classifies DFS (ch 52..64, 100..144) accurately");

        /* DFS ch 52 (5260 MHz): 2-3 missed passive scans + 10-30s idle MUST NOT disconnect */
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 0U, 10000000ULL, 0ULL, &missed, &missMax) == 0 && missed == 1U,
              "Stage8 DFS 1 missed scan @ 10s idle stays connected");
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 0U, 20000000ULL, 0ULL, &missed, &missMax) == 0 && missed == 2U,
              "Stage8 DFS 2 missed scans @ 20s idle stays connected (fixes 2.0.33 ch 52 false-disconnect)");
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 0U, 30000000ULL, 0ULL, &missed, &missMax) == 0 && missed == 3U,
              "Stage8 DFS 3 missed scans @ 30s idle stays connected");
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 0U, 55000000ULL, 0ULL, &missed, &missMax) == 0 && missed == 4U,
              "Stage8 DFS 4 missed scans @ 55s idle still waits for 5th miss");
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 0U, 60000000ULL, 0ULL, &missed, &missMax) == 1 &&
              missed == 5U && missMax == 5U,
              "Stage8 DFS 5 missed scans + >=50s zero activity triggers clean software disconnect");

        /* Seeing AP resets missed count while keeping missMax telemetry */
        CHECK(UkeWifiEvalConnectedScanMiss(5260U, 1U, 61000000ULL, 61000000ULL, &missed, &missMax) == 0 &&
              missed == 0U && missMax == 5U,
              "Stage8 hearing connected AP resets missed counter and preserves missMax");

        /* Non-DFS ch 36 (5180 MHz): requires BOTH >=4 missed scans AND >=50s idle */
        missed = 0U; missMax = 0U;
        CHECK(UkeWifiEvalConnectedScanMiss(5180U, 0U, 10000000ULL, 0ULL, &missed, &missMax) == 0, "Stage8 non-DFS miss 1");
        CHECK(UkeWifiEvalConnectedScanMiss(5180U, 0U, 20000000ULL, 0ULL, &missed, &missMax) == 0, "Stage8 non-DFS miss 2");
        CHECK(UkeWifiEvalConnectedScanMiss(5180U, 0U, 30000000ULL, 0ULL, &missed, &missMax) == 0, "Stage8 non-DFS miss 3");
        CHECK(UkeWifiEvalConnectedScanMiss(5180U, 0U, 40000000ULL, 0ULL, &missed, &missMax) == 0 && missed == 4U,
              "Stage8 non-DFS 4 missed scans @ 40s (<50s idle) stays connected");
        CHECK(UkeWifiEvalConnectedScanMiss(5180U, 0U, 50000000ULL, 0ULL, &missed, &missMax) == 1 && missed == 5U,
              "Stage8 non-DFS >=4 missed scans + >=50s idle triggers disconnect");

        /* Verify unconnected Redmi K70E hotspot still evicts fast (2 missed scans / 30s TTL) */
        {
            UKE_WIFI_BSS_CACHE *bc = (UKE_WIFI_BSS_CACHE *)calloc(1U, sizeof(*bc));
            UINT8 bcn[64];
            static const UINT8 kRedmi[6] = { 0xAE, 0x11, 0x22, 0x33, 0x44, 0x55 };
            CHECK(bc != NULL, "Stage8 alloc BSS cache for Redmi K70E check");
            if (bc != NULL) {
                UkeWifiBssCacheReset(bc);
                memset(bcn, 0, sizeof(bcn));
                bcn[0] = 0x80U; memcpy(bcn + 16U, kRedmi, 6U); bcn[32] = 100U;
                bcn[36] = 0U; bcn[37] = 10U; memcpy(bcn + 38U, "Redmi K70E", 10U);
                (void)UkeWifiBssCacheBeginFullScan(bc);
                (void)UkeWifiBssCacheUpsertEx(bc, bcn, 48U, 5180U, -40, 1000000ULL, 10000000ULL);
                (void)UkeWifiBssCacheBeginFullScan(bc);
                CHECK(UkeWifiBssCachePruneStale(bc, 11000000ULL, UKE_WIFI_BSS_DEFAULT_TTL_US, 1U, UKE_WIFI_BSS_MAX_MISSED_SCANS, NULL) == 0U,
                      "Stage8 unconnected Redmi K70E kept after 1 missed scan");
                (void)UkeWifiBssCacheBeginFullScan(bc);
                CHECK(UkeWifiBssCachePruneStale(bc, 21000000ULL, UKE_WIFI_BSS_DEFAULT_TTL_US, 1U, UKE_WIFI_BSS_MAX_MISSED_SCANS, NULL) == 1U &&
                      bc->Count == 0U,
                      "Stage8 unconnected Redmi K70E still evicted cleanly after 2 missed scans");
                free(bc);
            }
        }
    }

    /* ---- 3. 802.11h CSA (IE 37) & ECSA (IE 60) Parsing in Beacons & Action Frames ---- */
    {
        UKE_WIFI_CSA_INFO csa;
        UINT8 frame[128];
        UINT32 pos;

        /* 3a. Beacon with CSA IE (tag 37, mode=1, new_chan=36, count=1) + WBCS IE (tag 194, width=1, seg0=42) */
        memset(frame, 0, sizeof(frame));
        frame[0] = 0x80U; /* Beacon */
        pos = 36U;
        frame[pos++] = 0U; frame[pos++] = 4U; memcpy(frame + pos, "Test", 4U); pos += 4U;
        frame[pos++] = UKE_WIFI_IE_CSA; frame[pos++] = 3U; frame[pos++] = 1U; frame[pos++] = 36U; frame[pos++] = 1U;
        frame[pos++] = UKE_WIFI_IE_WBCS; frame[pos++] = 3U; frame[pos++] = 1U; frame[pos++] = 42U; frame[pos++] = 0U;
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, pos, 5260U, &csa) == 1 &&
              csa.Valid == 1U && csa.IsExtended == 0U && csa.Mode == 1U &&
              csa.NewChannel == 36U && csa.Count == 1U && csa.NewFreqMhz == 5180U &&
              csa.NewBwMhz == 80U && csa.NewCenter1Mhz == 5210U,
              "Stage8 parse Beacon CSA IE (tag 37) + WBCS (tag 194): ch 52 -> ch 36 HE80 (5180/5210 MHz)");

        /* 3b. Beacon with ECSA IE (tag 60, mode=0, op_class=128, new_chan=149, count=2) */
        memset(frame, 0, sizeof(frame));
        frame[0] = 0x80U;
        pos = 36U;
        frame[pos++] = UKE_WIFI_IE_ECSA; frame[pos++] = 4U;
        frame[pos++] = 0U; frame[pos++] = 128U; frame[pos++] = 149U; frame[pos++] = 2U;
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, pos, 5260U, &csa) == 1 &&
              csa.Valid == 1U && csa.IsExtended == 1U && csa.OperatingClass == 128U &&
              csa.NewChannel == 149U && csa.Count == 2U && csa.NewFreqMhz == 5745U,
              "Stage8 parse Beacon ECSA IE (tag 60): ch 52 -> ch 149 (5745 MHz)");

        /* 3b2. ECSA + WBCS 160 MHz: width=2, seg0=50 (5250 MHz) -> target ch 52 HE160 */
        {
            static const UINT8 kEcs160[] = {
                UKE_WIFI_IE_ECSA, 4U, 0U, 128U, 52U, 1U,
                UKE_WIFI_IE_WBCS, 3U, 2U, 50U, 0U
            };
            CHECK(UkeWifiParseCsaFromIeStream(kEcs160, (UINT32)sizeof(kEcs160), 5180U, &csa) == 1 &&
                  csa.Valid == 1U && csa.IsExtended == 1U &&
                  csa.NewChannel == 52U && csa.NewFreqMhz == 5260U &&
                  csa.NewBwMhz == 160U && csa.NewCenter1Mhz == 0U &&
                  csa.NewCenter2Mhz == 5250U,
                  "Stage8 parse ECSA+WBCS width=2 (160 MHz): target 5260 MHz center2=5250 MHz");
        }

        /* 3c. Spectrum Management Action frame (Category 0, Action 4) with CSA IE + Channel Switch Wrapper (196 -> 194) */
        memset(frame, 0, sizeof(frame));
        frame[0] = 0xD0U; /* Mgmt / Action (subtype 13) */
        frame[24] = 0U;   /* Category: Spectrum Management */
        frame[25] = 4U;   /* Action: Channel Switch Announcement */
        pos = 26U;
        frame[pos++] = UKE_WIFI_IE_CSA; frame[pos++] = 3U; frame[pos++] = 1U; frame[pos++] = 149U; frame[pos++] = 1U;
        frame[pos++] = UKE_WIFI_IE_CS_WRAPPER; frame[pos++] = 5U;
        frame[pos++] = UKE_WIFI_IE_WBCS; frame[pos++] = 3U; frame[pos++] = 1U; frame[pos++] = 155U; frame[pos++] = 0U;
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, pos, 5260U, &csa) == 1 &&
              csa.Valid == 1U && csa.IsExtended == 0U && csa.NewChannel == 149U &&
              csa.Count == 1U && csa.NewFreqMhz == 5745U &&
              csa.NewBwMhz == 80U && csa.NewCenter1Mhz == 5775U,
              "Stage8 parse Spectrum Mgmt Action (0/4) CSA + CS Wrapper WBCS: ch 149 HE80 (5745/5775 MHz)");

        /* 3d. Public Action Extended CSA (Category 4, Action 4) fixed 4-byte payload [mode=0, op_class=115, ch=36, cnt=0] */
        memset(frame, 0, sizeof(frame));
        frame[0] = 0xD0U;
        frame[24] = 4U; /* Category: Public Action */
        frame[25] = 4U; /* Action: Extended CSA */
        frame[26] = 0U; frame[27] = 115U; frame[28] = 36U; frame[29] = 0U;
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, 30U, 5260U, &csa) == 1 &&
              csa.Valid == 1U && csa.IsExtended == 1U && csa.OperatingClass == 115U &&
              csa.NewChannel == 36U && csa.Count == 0U && csa.NewFreqMhz == 5180U,
              "Stage8 parse Public Action ECSA (4/4): ch 36 (5180 MHz, count=0)");

        /* 3e. Reject invalid channel / invalid mode / unrelated Action frame */
        frame[28] = 250U;
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, 30U, 5260U, &csa) == 0,
              "Stage8 rejects invalid CSA channel 250");
        frame[24] = 3U; frame[25] = 0U; /* Block Ack Action */
        CHECK(UkeWifiParseCsaFromMgmtFrame(frame, 30U, 5260U, &csa) == 0,
              "Stage8 ignores non-CSA Action frames");
    }

    /* ---- 4. Full Simulated WMI CSA Channel Switch (ch 52 -> ch 36 HE80 & ch 52 -> ch 149 HE80 + 20MHz fallback) ---- */
    {
        UINT8 *bar    = (UINT8 *)calloc(1U, UKE_CE_BAR_MIN_SIZE);
        UINT8 *cePool = (UINT8 *)calloc(1U, UKE_CE_DMA_POOL_MIN_SIZE);
        UKE_WMI_CTX *wmi = (UKE_WMI_CTX *)calloc(1U, sizeof(*wmi));
        UKE_CE_STATE ce;
        MOCK_S8_ENV env;
        UKE_WMI_STA_CSA_PARAMS csaP;
        UKE_WMI_STA_CSA_RESULT csaRes;
        static const UINT8 kApBssid[6] = { 0x88, 0xC3, 0x97, 0xF2, 0x9F, 0x52 };
        UINT32 rc;

        CHECK(bar != NULL && cePool != NULL && wmi != NULL, "Stage8 alloc WMI CSA loopback buffers");
        CHECK(UkeCeInit(&ce, bar, UKE_CE_BAR_MIN_SIZE, cePool, 0xB0000000ULL, UKE_CE_DMA_POOL_MIN_SIZE, 0xC0000040ULL) == UKE_CE_OK,
              "Stage8 CE init");

        memset(&env, 0, sizeof(env));
        env.Ce = &ce;

        wmi->Ce                   = &ce;
        wmi->WmiEpId              = 2U;
        wmi->WmiMaxMsgSize        = 2048U;
        wmi->WmiTxCredits         = 8U;
        wmi->WmiReadyReceived     = 1U;
        wmi->VdevCreated          = 1U;
        wmi->ConnectedChanFreqMhz = 5260U; /* Currently on DFS ch 52 */
        wmi->Ops.GetTimeUs        = MockS8GetTimeUs;
        wmi->Ops.DelayUs          = MockS8DelayUs;
        wmi->Ops.UserCtx          = &env;

        /* 4a. Smooth DFS switch: ch 52 HE80 -> ch 36 HE80 (5180 MHz, center1=5210 MHz) */
        memset(&csaP, 0, sizeof(csaP));
        csaP.VdevId         = 0U;
        memcpy(csaP.Bssid, kApBssid, 6U);
        csaP.AssocId        = 9U;
        csaP.NewChanFreqMhz = 5180U;
        csaP.NewCenter1Mhz  = 5210U;
        csaP.NewBwMhz       = 80U;
        csaP.CurrentPhyMode = UKE_WMI_PHYMODE_11AX_HE80;
        csaP.BeaconInterval = 100U;
        csaP.IsMfp          = 1U;
        csaP.SsidLen        = 11U;
        memcpy(csaP.Ssid, "Xiaomi_F29F", 11U);
        csaP.TimeoutMs      = 2000U;

        rc = UkeWmiStaChannelSwitch(wmi, &csaP, &csaRes);
        CHECK(rc == UKE_WMI_OK &&
              env.VdevRestartSeen == 1U &&
              env.LastRestartBodyLen == 164U &&
              env.LastRestartFreqMhz == 5180U &&
              env.LastRestartCenter1Mhz == 5210U &&
              (env.LastRestartChanInfo & 0x3FU) == UKE_WMI_PHYMODE_11AX_HE80 &&
              (env.LastRestartChanInfo & UKE_WMI_CHAN_INFO_DFS) == 0U,
              "Stage8 CSA ch 52 -> ch 36 sends exact 164 B WMI_VDEV_RESTART_REQUEST (5180/5210 HE80 non-DFS)");
        CHECK(env.PeerPhyModeSeen == 1U && env.LastPeerPhyMode == UKE_WMI_PHYMODE_11AX_HE80 &&
              env.PeerChWidthSeen == 1U && env.LastPeerChWidth == 2U &&
              env.VdevUpSeen == 1U && env.LastVdevUpAssocId == 9U,
              "Stage8 CSA updates peer PHYMODE/CHWIDTH and brings VDEV UP with preserved AssocId=9");
        CHECK(env.VdevStopSeen == 0U && env.VdevDownSeen == 0U && env.PeerDeleteSeen == 0U &&
              wmi->ConnectedChanFreqMhz == 5180U && wmi->CsaSwitchCount == 1U &&
              csaRes.NewLinkSpeedKbps == 1201000U,
              "Stage8 CSA keeps keys & peer intact (0 VDEV_STOP/VDEV_DOWN/PEER_DELETE) at 1201 Mbps");

        /* 4b. Switch to ch 149 (5745 MHz) with wide-BW status-error fallback -> retries cleanly at HE20 */
        env.FailFirstRestartOnce = 1U;
        csaP.NewChanFreqMhz = 5745U;
        csaP.NewCenter1Mhz  = 0U; /* auto -> 5775 MHz HE80 first, then fallback 5745 MHz HE20 */
        csaP.NewBwMhz       = 0U;
        rc = UkeWmiStaChannelSwitch(wmi, &csaP, &csaRes);
        CHECK(rc == UKE_WMI_OK &&
              env.VdevRestartSeen == 3U &&
              env.LastRestartFreqMhz == 5745U &&
              env.LastRestartCenter1Mhz == 5745U &&
              (env.LastRestartChanInfo & 0x3FU) == UKE_WMI_PHYMODE_11AX_HE20 &&
              env.LastPeerChWidth == 0U &&
              env.VdevUpSeen == 2U &&
              wmi->ConnectedChanFreqMhz == 5745U &&
              wmi->CsaSwitchCount == 2U &&
              csaRes.NewPhyMode == UKE_WMI_PHYMODE_11AX_HE20,
              "Stage8 CSA ch 149 gracefully falls back to HE20 if wide-BW VDEV_RESTART is rejected");

        /* 4c. CSA to a 160 MHz channel: restart center1/center2, peer chwidth=3 and 2401 Mbps. */
        csaP.NewChanFreqMhz = 5500U;
        csaP.NewCenter1Mhz  = 5530U;
        csaP.NewCenter2Mhz  = 5570U;
        csaP.NewBwMhz       = 160U;
        csaP.CurrentPhyMode = UKE_WMI_PHYMODE_11AX_HE160;
        rc = UkeWmiStaChannelSwitch(wmi, &csaP, &csaRes);
        CHECK(rc == UKE_WMI_OK &&
              env.VdevRestartSeen == 4U &&
              env.LastRestartBodyLen == 164U &&
              env.LastRestartFreqMhz == 5500U &&
              env.LastRestartCenter1Mhz == 5530U &&
              env.LastRestartCenter2Mhz == 5570U &&
              (env.LastRestartChanInfo & 0x3FU) == UKE_WMI_PHYMODE_11AX_HE160,
              "Stage8 CSA to ch100 HE160 sends restart freq=5500 center1=5530 center2=5570 chanmode=20");
        CHECK(env.LastPeerPhyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
              env.LastPeerChWidth == 3U &&
              csaRes.NewPhyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
              csaRes.NewCenter1Mhz == 5530U && csaRes.NewCenter2Mhz == 5570U &&
              csaRes.NewLinkSpeedKbps == 2401000U,
              "Stage8 HE160 CSA updates peer chwidth=3 and reports 2401 Mbps");

        UkeCeTeardown(&ce);
        free(bar); free(cePool); free(wmi);
    }
}

#include "../../common/include/uke/ipcc_lpass.h"
#include "uke_wpss_poll.h"

#include "uke_wpss_lifecycle.h"

static void TestPowerTransitions(void)
{
    UKE_WIFI_LIFETIME life = {0};
    CHECK(UkeWifiAbortMatches(4U, 0xe4400004U, 22U, 0U, 4U, 22U, 0U),
          "match WiFiCx scan abort with message ID");
    CHECK(UkeWifiAbortMatches(4U, 0xe4400004U, 22U, 0U, 0xe4400004U, 22U, 0U),
          "match WDI task OID");
    CHECK(!UkeWifiAbortMatches(4U, 0xe4400004U, 22U, 0U, 0xf4400004U, 22U, 0U) &&
          !UkeWifiAbortMatches(4U, 0xe4400004U, 22U, 0U, 4U, 23U, 0U) &&
          !UkeWifiAbortMatches(4U, 0xe4400004U, 22U, 0U, 4U, 22U, 1U),
          "wrong OID namespace, transaction or port cannot abort another task");
    {
        UKE_WIFI_LIFETIME cold = {0};
        CHECK(UkeLifeEnter(&cold) && UkeLifeStart(&cold), "initial boot");
        UkeLifeQuiesce(&cold, 0, 15U);
        UkeLifeStopped(&cold, 1, 0);
        CHECK(!UkeLifeClaimRecovery(&cold, cold.Attempt), "never restart failed cold boot");
    }
    {
        UKE_WIFI_PENDING_LOSS pending = {0};
        UKE_WIFI_LOST_LINK peer = {1, 0x1234, {2, 1, 2, 3, 4, 5}};
        UKE_WIFI_LOST_LINK empty = {0}, out = {0};
        UkeWifiSaveLoss(&pending, 7U, &peer);
        UkeWifiSaveLoss(&pending, 7U, &empty);
        UkeWifiSaveLoss(&pending, 7U, &empty);
        CHECK(UkeWifiTakeLoss(&pending, 7U, &out) && out.PortId == peer.PortId &&
              !memcmp(out.Bssid, peer.Bssid, sizeof(peer.Bssid)),
              "interrupted S0 idle to S4 retains original peer");
        CHECK(!UkeWifiTakeLoss(&pending, 7U, &out), "loss consumed only once");
        UkeWifiSaveLoss(&pending, 7U, &peer);
        CHECK(!UkeWifiTakeLoss(&pending, 8U, &out), "adapter replacement discards old loss");
        UkeWifiSaveLoss(&pending, 8U, &peer);
        UkeWifiForgetLoss(&pending);
        CHECK(!UkeWifiTakeLoss(&pending, 8U, &out), "close cancels pending loss");
        UkeWifiSaveLoss(&pending, 8U, &empty);
        CHECK(!UkeWifiTakeLoss(&pending, 8U, &out), "hibernate already notified peer");
    }
    CHECK(!UkeLifeStart(&life), "no boot outside D0");
    for (unsigned int round = 0; round < 4U; ++round) {
        CHECK(UkeLifeEnter(&life) && life.D0 == round + 1U, "new D0");
        CHECK(UkeLifeStart(&life) && !UkeLifeStart(&life), "single firmware owner");
        CHECK(!UkeLifePublish(&life, life.Attempt - 1U), "reject stale readiness");
        CHECK(UkeLifePublish(&life, life.Attempt) && life.Phase == UkeWifiOnline, "publish once");
        CHECK(!UkeLifeStart(&life) && !UkeLifePublish(&life, life.Attempt), "no duplicate publication");
        UkeLifeQuiesce(&life, 1, 0U);
        CHECK(!UkeLifePublish(&life, life.Attempt), "exit revokes publication");
        UkeLifeStopped(&life, 1, 0);
    }
    CHECK(UkeLifeEnter(&life) && UkeLifeStart(&life), "partial boot");
    UkeLifeQuiesce(&life, 0, 13U);
    UkeLifeQuiesce(&life, 0, 22U);
    UkeLifeStopped(&life, 0, 0);
    CHECK(!UkeLifeClaimRecovery(&life, life.Attempt), "no restart during incomplete shutdown");
    CHECK(life.Phase == UkeWifiStopPending && !UkeLifeStart(&life) && life.Fault == 13U,
          "unconfirmed stop prevents reuse and preserves first failure");
    UkeLifeStopped(&life, 1, 0);
    CHECK(!UkeLifeStart(&life), "no implicit retries after a failed start");
    {
        UKE_WIFI_LIFETIME leaving = life;
        UkeLifeQuiesce(&leaving, 1, 0U);
        CHECK(!UkeLifeClaimRecovery(&leaving, leaving.Attempt), "exit owns recovery");
    }
    CHECK(!UkeLifeClaimRecovery(&life, life.Attempt - 1U), "stale failure");
    CHECK(UkeLifeClaimRecovery(&life, life.Attempt), "report rolled back resume failure");
    CHECK(!UkeLifeClaimRecovery(&life, life.Attempt), "no duplicate restart");
    UkeLifeStopped(&life, 1, 1);
    CHECK(UkeLifeStart(&life), "explicit reopen gets a fresh ticket");
    UkeLifeRemove(&life);
    UkeLifeStopped(&life, 1, 1);
    CHECK(!UkeLifeStart(&life) && !UkeLifePublish(&life, life.Attempt) &&
          !UkeLifeEnter(&life) && life.Phase == UkeWifiRemoved, "late completion cannot revive a removed instance");
}

int main(void)
{
    TestPowerTransitions();
    {
        const unsigned int ids[] = {0, 0x00180000U, UKE_IPCC_LPASS_GLINK_ID,
                                     0x00180002U, UKE_IPCC_LPASS_SMP2P_ID, 0xFFFFFFFFU};
        unsigned int pending = 0, i;
        for (i = 0U; i < sizeof(ids) / sizeof(ids[0]) && ids[i] != 0xFFFFFFFFU; ++i) {
            pending |= UkeIpccLpassPending(ids[i]);
        }
        CHECK(i == 5U, "IPCC sentinel terminates the single-owner drain");
        CHECK(pending == (UKE_IPCC_LPASS_GLINK | UKE_IPCC_LPASS_SMP2P), "mixed doorbells coalesce LPASS only");
        CHECK(UkeIpccLpassPending(0x00030001U) == 0U, "unknown LPASS signal stays outside subscription");
        CHECK(UKE_IPCC_DRAIN_BUDGET == 32U, "IPCC bounded drain");
        pending = UkeWpssIpccRoute(UKE_IPCC_LPASS_GLINK_ID, 1);
        pending |= UkeWpssIpccRoute(UKE_IPCC_LPASS_SMP2P_ID, 1);
        CHECK(pending == UKE_WPSS_IPCC_LPASS_MASK && !(pending & UKE_WPSS_IPCC_WIFI),
              "pure DSP activity never wakes Wi-Fi");
        pending |= UkeWpssIpccRoute((UKE_IPCC_CLIENT_WPSS << 16U) | UKE_IPCC_SIG_WPSS_GLINK, 1);
        CHECK((pending & UKE_WPSS_IPCC_LPASS_MASK) == UKE_WPSS_IPCC_LPASS_MASK &&
              (pending & UKE_WPSS_IPCC_WIFI), "coalesced IPCC wakes both consumers");
        CHECK(UkeWpssIpccRoute(UKE_IPCC_LPASS_GLINK_ID, 0) == 0U &&
              UkeWpssIpccRoute(UKE_IPCC_LPASS_SMP2P_ID, 0) == 0U,
              "discard disarmed LPASS without a radio wake");
        CHECK(UkeWpssIpccRoute((UKE_IPCC_CLIENT_WPSS << 16U) | UKE_IPCC_SIG_WPSS_SMP2P, 0) == UKE_WPSS_IPCC_WIFI &&
              UkeWpssIpccRoute(0U, 1) == UKE_WPSS_IPCC_WIFI, "WPSS and AOP retain wake");

    }

    UINT8 *smem = (UINT8 *)malloc(UKE_WPSS_SMEM_SPAN);
    UKE_WPSS_INFO info;
    UKE_WPSS_SMC_REPORT smcRep;
    UKE_SMC_PROBE_DESC descs[UKE_WPSS_SMC_PROBE_COUNT];
    UINT32 err;

    CHECK(smem != NULL, "malloc 2 MiB SMEM test buffer");

    /* 1. ABI / IOCTL / range overlap / safety checks */
    CHECK(sizeof(UKE_SMEM_ITEM_INFO) == 16U, "UKE_SMEM_ITEM_INFO == 16 B");
    CHECK(sizeof(UKE_WPSS_INFO) == 208U, "UKE_WPSS_INFO == 208 B");
    CHECK(sizeof(UKE_SMC_RESULT) == 40U, "UKE_SMC_RESULT == 40 B");
    CHECK(sizeof(UKE_WPSS_SMC_ENTRY) == 80U, "UKE_WPSS_SMC_ENTRY == 80 B");
    CHECK(sizeof(UKE_WPSS_SMC_REPORT) == 440U, "UKE_WPSS_SMC_REPORT == 440 B");
    CHECK(sizeof(UKE_CMDDB_ENTRY) == 64U, "UKE_CMDDB_ENTRY == 64 B");
    CHECK(sizeof(UKE_RSC_TCS_SNAPSHOT) == 24U, "UKE_RSC_TCS_SNAPSHOT == 24 B");
    CHECK(sizeof(UKE_WPSS_F2A_REPORT) == 704U, "UKE_WPSS_F2A_REPORT == 704 B");
    CHECK(sizeof(UKE_WPSS_SMMU_RO_REPORT) == 1712U, "UKE_WPSS_SMMU_RO_REPORT == 1712 B");
    CHECK(sizeof(UKE_WPSS_F2B_POWER_REPORT) == 144U, "UKE_WPSS_F2B_POWER_REPORT == 144 B");
    CHECK(sizeof(UKE_WPSS_F2B_PIL_REPORT) == 256U, "UKE_WPSS_F2B_PIL_REPORT == 256 B");
    CHECK(sizeof(UKE_WPSS_F2B_SMMU_REPORT) == 184U, "UKE_WPSS_F2B_SMMU_REPORT == 184 B");
    CHECK(sizeof(UKE_WPSS_F2B_MISSION_REPORT) == 328U, "UKE_WPSS_F2B_MISSION_REPORT == 328 B");
    CHECK(sizeof(UKE_WPSS_F2B_SHUTDOWN_REPORT) == 48U, "UKE_WPSS_F2B_SHUTDOWN_REPORT == 48 B");
    CHECK(sizeof(UKE_WPSS_F3_WMI_INIT_REPORT) == 448U, "UKE_WPSS_F3_WMI_INIT_REPORT == 448 B");
    CHECK(sizeof(UKE_WPSS_WIFI_AP_INFO) == 64U, "UKE_WPSS_WIFI_AP_INFO == 64 B");
    CHECK(sizeof(UKE_WPSS_F3_SCAN_REPORT) == 4472U, "UKE_WPSS_F3_SCAN_REPORT == 4472 B");

    CHECK(IOCTL_UKE_WPSS_GET_INFO == 0x00226004U, "IOCTL_UKE_WPSS_GET_INFO == 0x00226004");
    CHECK(IOCTL_UKE_WPSS_PROBE_SMC == 0x00226008U, "IOCTL_UKE_WPSS_PROBE_SMC == 0x00226008");
    CHECK(IOCTL_UKE_WPSS_PROBE_F2A == 0x0022600CU, "IOCTL_UKE_WPSS_PROBE_F2A == 0x0022600C");
    CHECK(IOCTL_UKE_WPSS_PROBE_SMMU_RO == 0x00226010U, "IOCTL_UKE_WPSS_PROBE_SMMU_RO == 0x00226010");
    CHECK(IOCTL_UKE_WPSS_F2B_POWER_ON == 0x0022E014U, "IOCTL_UKE_WPSS_F2B_POWER_ON == 0x0022E014");
    CHECK(IOCTL_UKE_WPSS_F2B_PIL_BOOT == 0x0022E018U, "IOCTL_UKE_WPSS_F2B_PIL_BOOT == 0x0022E018");
    CHECK(IOCTL_UKE_WPSS_F2B_SMMU_INIT == 0x0022E01CU, "IOCTL_UKE_WPSS_F2B_SMMU_INIT == 0x0022E01C");
    CHECK(IOCTL_UKE_WPSS_F2B_QMI_MISSION == 0x0022E020U, "IOCTL_UKE_WPSS_F2B_QMI_MISSION == 0x0022E020");
    CHECK(IOCTL_UKE_WPSS_F2B_SHUTDOWN == 0x0022E024U, "IOCTL_UKE_WPSS_F2B_SHUTDOWN == 0x0022E024");
    CHECK(IOCTL_UKE_WPSS_F3_WMI_INIT == 0x0022E028U, "IOCTL_UKE_WPSS_F3_WMI_INIT == 0x0022E028");
    CHECK(IOCTL_UKE_WPSS_F3_WIFI_SCAN == 0x0022E02CU, "IOCTL_UKE_WPSS_F3_WIFI_SCAN == 0x0022E02C");

    /* 1b. UkeWpssRangesOverlap64 edge cases */
    CHECK(UkeWpssRangesOverlap64(0x80000000ULL, 0x1BB00000ULL, 0x9BB00000ULL, 0x01900000ULL) == 0,
          "touching-below ranges do not overlap");
    CHECK(UkeWpssRangesOverlap64(0x9D400000ULL, 0x09000000ULL, 0x9BB00000ULL, 0x01900000ULL) == 0,
          "touching-above ranges do not overlap");
    CHECK(UkeWpssRangesOverlap64(0x9D3FF000ULL, 0x00002000ULL, 0x9BB00000ULL, 0x01900000ULL) == 1,
          "partial upper overlap detected");
    CHECK(UkeWpssRangesOverlap64(0x80000000ULL, 0x40000000ULL, 0x9BB00000ULL, 0x01900000ULL) == 1,
          "full containment overlap detected");
    CHECK(UkeWpssRangesOverlap64(0xA6400000ULL, 0x00100000ULL, 0xA6400000ULL, 0x00C00000ULL) == 1,
          "MSA overlap detected");
    CHECK(UkeWpssRangesOverlap64(0xA7000000ULL, 0x10000000ULL, 0xA6400000ULL, 0x00C00000ULL) == 0,
          "above MSA does not overlap");
    CHECK(UkeWpssRangesOverlap64(0x9BB00000ULL, 0ULL, 0x9BB00000ULL, 0x01900000ULL) == 0,
          "zero-length range does not overlap");
    CHECK(UkeWpssRangesOverlap64(0xFFFFFFFFFFFFF000ULL, 0x2000ULL, 0x9BB00000ULL, 0x01900000ULL) == 1,
          "overflow range rejected fail-safely");

    /* 1c. Forbidden physical windows & SMMU RO map guard */
    CHECK(UkeWpssIsForbiddenPhysRange(0x00406000ULL, 0x1000U) == 0, "IPCC 0x00406000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x81D00000ULL, 0x200000U) == 0, "SMEM 0x81D00000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x81C60000ULL, 0x20000U) == 0, "CmdDb 0x81C60000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x17A20000ULL, 0x10000U) == 0, "APPS RSC drv-2 0x17A20000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x0C300000ULL, 0x1000U) == 0, "AOSS QMP 0x0C300000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x01F43000ULL, 0x1000U) == 0, "TCSR lock 3 0x01F43000 allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x15000000ULL, 0x80000U) == 0, "SMMU resource record allowed");
    CHECK(UkeWpssIsForbiddenPhysRange(0x9BB00000ULL, 0x10000U) == 1, "WPSS 0x9BB00000 forbidden");
    CHECK(UkeWpssIsForbiddenPhysRange(0x9C000000ULL, 0x1000U) == 1, "WPSS interior forbidden");
    CHECK(UkeWpssIsForbiddenPhysRange(0x9BAFF000ULL, 0x2000U) == 1, "WPSS overlapping window forbidden");
    CHECK(UkeWpssIsForbiddenPhysRange(0xA6400000ULL, 0x1000U) == 1, "MSA 0xA6400000 forbidden");

    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15000000ULL, 0x2000U) == 1, "SMMU RO 0x2000 map allowed");
    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15000000ULL, 0x1000U) == 1, "SMMU RO 0x1000 map allowed");
    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15000000ULL, 0x2004U) == 0, "SMMU RO > 0x2000 rejected");
    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15000000ULL, 0x80000U) == 0, "SMMU full 512 KiB map rejected in F2a");
    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15002000ULL, 0x1000U) == 0, "SMMU non-base CB map rejected");
    CHECK(UkeWpssIsValidSmmuRoMapRange(0x15000000ULL, 0U) == 0, "SMMU 0-byte map rejected");

    /* 2. Full SMEM TOC + WPSS (0,13) + FIXED SMP2P directions (0x268=OUT, 0x269=IN) */
    BuildSyntheticSmemImage(smem, 0, 64U);
    memset(&info, 0, sizeof(info));
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_NONE, "valid SMEM scan succeeds");
    CHECK(info.SmemTocOffset == 0x001FF000U, "TOC offset == 0x1FF000");
    CHECK(info.SmemTocMagic == 0x434F5424U, "TOC magic == $TOC");
    CHECK(info.SmemTocVersion == 1U, "TOC version == 1");
    CHECK(info.SmemTocNumEntries == 3U, "TOC entries == 3");
    CHECK(info.SmemTocValid == 1U, "TOC valid == 1");
    CHECK(info.WpssPartFound == 1U, "WPSS pid=13 found");
    CHECK(info.WpssPartOffset == 0x00100000U, "WPSS offset == 0x100000");
    CHECK(info.WpssPartSize == 0x00010000U, "WPSS size == 0x10000");
    CHECK(info.WpssPartCacheline == 64U, "WPSS cacheline == 64");
    CHECK(info.WpssHdrMagic == 0x54525024U, "WPSS header magic == $PRT");
    CHECK(info.WpssHdrValid == 1U, "WPSS header valid == 1");
    CHECK(info.WpssUncachedItemsScanned == 3U, "3 uncached entries scanned");
    CHECK(info.WpssCachedItemsScanned == 2U, "2 cached entries scanned");

    CHECK(info.GlinkDesc.Found == 1U && info.GlinkDesc.Cached == 0U, "GLINK 0x1DE found uncached");
    CHECK(info.GlinkDesc.SmemOffset == (0x00100000U + 0x20U + 48U + 16U), "GLINK 0x1DE offset");
    CHECK(info.GlinkDesc.DataSize == 56U, "GLINK 0x1DE size == 64 - 8 == 56");

    /* Spec 02 verified: 0x268 = outbound APPS->WPSS ("master-kernel"), 0x269 = inbound WPSS->APPS ("slave-kernel") */
    CHECK(UKE_SMEM_ITEM_SMP2P_OUT == 0x0268U, "SMP2P_OUT == 0x268 (APPS->WPSS master-kernel)");
    CHECK(UKE_SMEM_ITEM_SMP2P_IN == 0x0269U, "SMP2P_IN == 0x269 (WPSS->APPS slave-kernel)");
    CHECK(info.Smp2pOut.Found == 1U && info.Smp2pOut.Cached == 0U, "SMP2P_OUT 0x268 found uncached");
    CHECK(info.Smp2pOut.DataSize == 340U, "SMP2P_OUT 0x268 size == 344 - 4 == 340");

    CHECK(info.GlinkFifo.Found == 1U && info.GlinkFifo.Cached == 1U, "GLINK 0x1DF found cached");
    CHECK(info.GlinkFifo.SmemOffset == (0x00100000U + 0x00010000U - 64U - 0x4000U), "GLINK 0x1DF cached offset");
    CHECK(info.GlinkFifo.DataSize == 0x4000U, "GLINK 0x1DF size == 0x4000");

    CHECK(info.Smp2pIn.Found == 1U && info.Smp2pIn.Cached == 1U, "SMP2P_IN 0x269 found cached");
    CHECK(info.Smp2pIn.DataSize == 340U, "SMP2P_IN 0x269 size == 352 - 12 == 340");

    /* 3. Swapped host ordering (host0=13, host1=0) and cacheline=128 */
    BuildSyntheticSmemImage(smem, 1, 128U);
    memset(&info, 0, sizeof(info));
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_NONE, "swapped (13,0) cacheline=128 scan succeeds");
    CHECK(info.WpssPartHost0 == 13U && info.WpssPartHost1 == 0U, "host0=13 host1=0 recorded");
    CHECK(info.GlinkDesc.Found == 1U && info.GlinkFifo.Found == 1U, "GLINK found with cl=128");
    CHECK(info.Smp2pOut.Found == 1U && info.Smp2pIn.Found == 1U, "SMP2P found with cl=128");
    CHECK(info.GlinkFifo.SmemOffset == (0x00100000U + 0x00010000U - 128U - 0x4000U), "cl=128 cached offset");

    /* 4. Corrupt / truncated TOC & partition rejection tests */
    err = UkeSmemParseAndScan(smem, 0x1000U, &info);
    CHECK(err == UKE_SMEM_ERR_BAD_SIZE && info.SmemTocValid == 0U, "reject truncated smemSize");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 0x00U, 0xDEADBEEFU);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_TOC_MAGIC && info.SmemTocValid == 0U, "reject bad TOC magic");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 0x04U, 2U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_TOC_VERSION && info.SmemTocValid == 0U, "reject bad TOC version");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 0x08U, 999U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_TOC_ENTRIES && info.SmemTocValid == 0U, "reject num_entries > 84");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 32U + 2U * 48U + 0x00U, 0x001F8000U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 32U + 2U * 48U + 0x04U, 0x00010000U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_PART_BOUNDS && info.WpssHdrValid == 0U, "reject partition overlapping TOC");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 32U + 2U * 48U + 0x00U, 0xFFFF0000U);
    WriteLe32(smem, UKE_SMEM_TOC_OFFSET + 32U + 2U * 48U + 0x04U, 0x00020000U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_PART_BOUNDS, "reject 32-bit wraparound partition bounds");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, 0x00100000U, 0x11223344U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_HDR_MAGIC && info.WpssHdrValid == 0U, "reject bad $PRT magic");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, 0x00100000U + 0x0CU, 0x0000F000U);
    WriteLe32(smem, 0x00100000U + 0x10U, 0x00008000U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_HDR_FREE_OFFSETS && info.WpssHdrValid == 0U, "reject crossed free offsets");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe16(smem, 0x00100000U + 0x20U, 0xBEEFU);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_UNCACHED_CANARY, "reject corrupt uncached canary");

    BuildSyntheticSmemImage(smem, 0, 64U);
    WriteLe32(smem, 0x00100000U + 0x00010000U - 64U + 4U, 0x00020000U);
    err = UkeSmemParseAndScan(smem, UKE_WPSS_SMEM_SPAN, &info);
    CHECK(err == UKE_SMEM_ERR_CACHED_BOUNDS, "reject oversized cached entry");

    /* 5. SMC64 / SMC32 ID & param_id packing */
    CHECK(UkeSmcMakeFnId64(0x06U, 0x01U) == 0x42000601ULL, "SMC64 IS_CALL_AVAIL == 0x42000601");
    CHECK(UkeSmcMakeFnId32(0x06U, 0x01U) == 0x02000601ULL, "SMC32 IS_CALL_AVAIL == 0x02000601");
    CHECK(UkeSmcMakeFnId64(0x02U, 0x07U) == 0x42000207ULL, "SMC64 PAS_IS_SUPPORTED == 0x42000207");
    CHECK(UkeSmcMakeFnId32(0x02U, 0x07U) == 0x02000207ULL, "SMC32 PAS_IS_SUPPORTED == 0x02000207");
    CHECK(UkeSmcMakeFnId32(0x02U, 0x01U) == 0x02000201ULL, "SMC32 PAS_INIT_IMAGE == 0x02000201");
    CHECK(UkeSmcMakeParamId(1U, UKE_SCM_ARG_VAL, 0U, 0U, 0U) == 0x1ULL, "param_id(1 VAL) == 0x1");
    CHECK(UkeSmcMakeParamId(2U, UKE_SCM_ARG_VAL, UKE_SCM_ARG_RW, 0U, 0U) == 0x82ULL, "param_id(VAL,RW) == 0x82");

    UkeSmcGetProbeDescriptors(descs);
    CHECK(descs[0].SvcId == 0x06U && descs[0].CmdId == 0x01U && descs[0].ParamId == 1ULL && descs[0].Arg0 == 0x02000207ULL, "probe[0]");
    CHECK(descs[1].SvcId == 0x06U && descs[1].CmdId == 0x01U && descs[1].ParamId == 1ULL && descs[1].Arg0 == 0x02000201ULL, "probe[1]");
    CHECK(descs[2].SvcId == 0x02U && descs[2].CmdId == 0x07U && descs[2].ParamId == 1ULL && descs[2].Arg0 == 6ULL, "probe[2] WPSS=6");
    CHECK(descs[3].SvcId == 0x02U && descs[3].CmdId == 0x07U && descs[3].ParamId == 1ULL && descs[3].Arg0 == 1ULL, "probe[3] ADSP=1");
    CHECK(descs[4].SvcId == 0x02U && descs[4].CmdId == 0x07U && descs[4].ParamId == 1ULL && descs[4].Arg0 == 18ULL, "probe[4] CDSP=18");

    /* 6. SMC64 direct & SMC32 fallback */
    g_MockSmcCalls = 0;
    UkeSmcExecuteProbeSet(MockSmc64AllSupported, 1U, &smcRep);
    CHECK(g_MockSmcCalls == 5, "SMC64 path calls invoker exactly 5 times");
    CHECK(smcRep.EntryCount == 5U && smcRep.ProbeCount == 1U, "report metadata");
    CHECK(smcRep.AvailPasSup == 1U && smcRep.AvailPasInit == 1U, "IS_CALL_AVAIL results");
    CHECK(smcRep.WpssSupported == 1U && smcRep.AdspSupported == 1U && smcRep.CdspSupported == 0U, "PAS_IS_SUPPORTED results");
    CHECK(smcRep.Entries[2].ModeUsed == UKE_WPSS_SMC_MODE_SMC64 && smcRep.Entries[2].FallbackUsed == 0U, "WPSS used SMC64");
    CHECK(smcRep.Entries[2].Retries == 2U, "retries propagated");

    g_MockSmcCalls = 0;
    UkeSmcExecuteProbeSet(MockSmcFallbackTo32, 2U, &smcRep);
    CHECK(g_MockSmcCalls == 10, "fallback path calls invoker 10 times (5 SMC64 + 5 SMC32)");
    CHECK(smcRep.AvailPasSup == 1U && smcRep.AvailPasInit == 1U, "SMC32 fallback avail");
    CHECK(smcRep.WpssSupported == 1U && smcRep.AdspSupported == 1U && smcRep.CdspSupported == 1U, "SMC32 fallback PAS");
    CHECK(smcRep.Entries[2].ModeUsed == UKE_WPSS_SMC_MODE_SMC32 && smcRep.Entries[2].FallbackUsed == 1U, "WPSS fell back to SMC32");
    CHECK(smcRep.Entries[2].FnIdUsed == 0x02000207ULL, "WPSS fallback fn_id == 0x02000207");
    CHECK(smcRep.Entries[2].Smc64Retries == 1U && smcRep.Entries[2].Retries == 3U, "fallback retry counts");

    /* 7. Gate F2a: CmdDb, APPS RSC drv-2, AOSS QMP, and SMMUv500 RO tests */
    TestCmdDb();
    TestRscAndQmp();
    TestSmmuRo();

    /* 8. Gate F2b: RSC/QMP Power, SMEM/SMP2P/ELF32/PAS PIL, GLINK/QRTR/QMI, SMMU LPAE, CE SRNG */
    TestF2bPowerAndPil();
    TestF2bQmiAndQrtr();
    TestF2bSmmuLpae();
    TestF2bCeSrng();

    /* 9. Gate F3 / F3b: Dynamic SMMU Map, CE4/CE7, HTC Credits/Trailers, WMI Boot + Scan, UMAC SRNG + HTT */
    TestF3SmmuDynamicAndCe7();
    TestF3HtcWmiScanLoopback();
    TestF3ZeroReadyMacFallback();
    TestF3bDpUmacAndHtt();
    TestF3DbglogCfgAndCapture();

    /* 10. Stage 1: QCA6750 STA WMI Connect/Auth/Assoc/Key/Mgmt-TX + DP TCL TX/REO RX/PeerMap */
    TestStage1StaWmiAndDp();

    /* 11. Stage 2: WiFiCx 1.2 + NetAdapterCx 2.5 BSS Cache, RSN IE, RX Ring, TX Exemption */
    TestStage2WifiCxHelpers();
    TestStage6Wifi6He80();
    TestStage7Wpa3EapAndBssAging();
    TestStage8DfsCsaAndAntiDisconnect();

    /* 12. P1-W4: H2 is exercised through the arbiter in UkeTestPowerLifecycle. */
    {
        UKE_WPSS_SMMU_RO_REPORT ro;
        UINT32 i;
        memset(&ro, 0, sizeof(ro));
        ro.SmmuValid = 1U;
        ro.NumSmrg = 4U; ro.SmrCount = 4U;
        ro.NumCb = 4U;   ro.CbCount = 4U;
        ro.PageSizeBytes = 4096U;
        ro.CbarReadable = 1U;
        /* SMR 0 points to Display CB 0; SMR 1 points to CB 1; all CBARs are EL2-sticky non-zero */
        ro.Smr[0]  = 0x80000400U; ro.S2cr[0] = 0U; /* CB 0 */
        ro.Smr[1]  = 0x80001400U; ro.S2cr[1] = 1U; /* CB 1 */
        for (i = 0U; i < 4U; ++i) { ro.Cbar[i] = 0x00030000U; }
        UkeSmmuAnalyzeSlots(&ro);
        CHECK(ro.FirstFreeCb == 2U, "P1-W4 H3: EL2 sticky CBAR fallback reclaims unused CB 2");
    }

    {
        unsigned int empty = 0;
        for (unsigned int i = 1U; i <= 30U; ++i) {
            unsigned int expected = i < 4U ? 15000U : (i < 12U ? 40000U : (i < 24U ? 100000U : 200000U));
            CHECK(UkeWpssPollDelay(&empty, 1, 0, 0, 0, 0) == expected, "connected idle tier");
        }
        CHECK(empty == 24U, "idle tier saturates");
        CHECK(UkeWpssPollDelay(&empty, 1, 0, 1, 0, 0) == UKE_WPSS_POLL_IMMEDIATE && empty == 0U,
              "TX/IRQ/control activity uses immediate poll");
        empty = 24U;
        CHECK(UkeWpssPollDelay(&empty, 1, 0, 0, 1, 0) == UKE_WPSS_POLL_IMMEDIATE && empty == 0U,
              "pending TX or CSA keeps immediate completion polling");
        empty = 24U;
        CHECK(UkeWpssPollDelay(&empty, 1, 1, 0, 0, 0) == 2000U && empty == 0U,
              "data work gets prompt follow-up");
        CHECK(UkeWpssPollDelay(&empty, 0, 0, 0, 0, 0) == 0U, "healthy disconnected parks");
        CHECK(UkeWpssPollDelay(&empty, 0, 0, 0, 0, 1) == 100000U, "disconnected error retries");
        empty = 24U;
        CHECK(UkeWpssPollDelayEx(&empty, 1, 0, 0, 0, 0, 0, 1) == UKE_WPSS_POLL_DISPLAY_OFF,
              "display-off connected idle backs off to coalescable 2 s poll");
        CHECK(UkeWpssPollDelayEx(&empty, 1, 0, 1, 0, 0, 0, 1) == UKE_WPSS_POLL_IMMEDIATE && empty == 0U,
              "display-off activity keeps immediate poll");
        empty = 24U;
        CHECK(UkeWpssPollDelayEx(&empty, 1, 1, 0, 0, 0, 0, 1) == UKE_WPSS_POLL_IMMEDIATE && empty == 0U,
              "display-off data work stays immediate");
        CHECK(UkeWpssPollDelayEx(&empty, 0, 0, 0, 0, 0, 0, 1) == 0U,
              "display-off disconnected still parks");
        empty = 0U;
        CHECK(UkeWpssPollDelayEx(&empty, 1, 0, 1, 0, 1, 0, 0) == UKE_WPSS_POLL_ACTIVE,
              "control-busy suppresses immediate polling despite activity");
        empty = 0U;
        CHECK(UkeWpssPollDelayEx(&empty, 1, 0, 0, 1, 1, 0, 0) == UKE_WPSS_POLL_ACTIVE,
              "control-busy suppresses immediate polling despite tx outstanding");
        empty = 0U;
        CHECK(UkeWpssPollDelayEx(&empty, 0, 0, 1, 0, 0, 1, 0) == 100000U,
              "disconnected control retry keeps 100 ms cadence");
        empty = 0U;
        CHECK(UkeWpssPollDelayEx(&empty, 1, 0, 1, 0, 0, 0, 0) == UKE_WPSS_POLL_IMMEDIATE && empty == 0U,
              "connected activity without control-busy stays immediate");
    }

    {
        /* D3 contiguous DMA pool retention policy */
        CHECK(UkeWpssShouldRetainDmaPools(0, 1, 0) == 1,
              "S0Idle D3 exit retains DMA/PT pools");
        CHECK(UkeWpssShouldRetainDmaPools(1, 1, 0) == 0,
              "unconfirmed DMA quarantine never retains pools");
        CHECK(UkeWpssShouldRetainDmaPools(0, 0, 0) == 0,
              "ReleaseHardware/close without D0Exited frees pools");
        CHECK(UkeWpssShouldRetainDmaPools(0, 1, 1) == 0,
              "surprise removal never retains pools");

        /* Deferred resume boot policy during screen-off D3->D0 bounce */
        CHECK(UkeWifiShouldDeferResumeBoot(1, 1) == 1,
              "screen-off resume bounce defers PIL/SMMU boot");
        CHECK(UkeWifiShouldDeferResumeBoot(1, 0) == 0,
              "screen-on resume boots immediately");
        CHECK(UkeWifiShouldDeferResumeBoot(0, 1) == 0,
              "no pending resume does not set deferred boot");
        CHECK(UkeWifiShouldDeferResumeBoot(0, 0) == 0,
              "idle screen-on does not defer");

        /* Resume cold-boot calibration skip policy */
        CHECK(UkeWpssShouldSkipColdCal(1, 1, 0, 1) == 1,
              "enabled resume after cold cal skips calibration");
        CHECK(UkeWpssShouldSkipColdCal(0, 1, 0, 1) == 0,
              "registry opt-out forces cold calibration");
        CHECK(UkeWpssShouldSkipColdCal(1, 0, 0, 1) == 0,
              "must complete cold cal once before skipping");
        CHECK(UkeWpssShouldSkipColdCal(1, 1, 1, 1) == 0,
              "fallback latch forces cold calibration");
        CHECK(UkeWpssShouldSkipColdCal(1, 1, 0, 0) == 0,
              "initial boot always runs cold calibration");

        /* Adaptive QMI wait polling backoff */
        CHECK(UkeQmiPollStepUs(0ULL, 500U, 5000U, 50000ULL) == 500U,
              "QMI poll starts fast");
        CHECK(UkeQmiPollStepUs(49999ULL, 500U, 5000U, 50000ULL) == 500U,
              "QMI poll stays fast before backoff threshold");
        CHECK(UkeQmiPollStepUs(50000ULL, 500U, 5000U, 50000ULL) == 5000U,
              "QMI poll backs off at threshold");
        CHECK(UkeQmiPollStepUs(5000000ULL, 500U, 5000U, 50000ULL) == 5000U,
              "QMI poll stays backed off during long wait");

        TestQmiSkipCalAndBackoff(1U);
        TestQmiSkipCalAndBackoff(0U);
    }

    free(smem);
    printf("UKE_WPSS_HOST_TEST=PASS (%d assertions passed)\n", g_AssertCount);
    return 0;
}
