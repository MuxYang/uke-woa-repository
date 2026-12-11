// SPDX-License-Identifier: MIT
#include "uke_qup_spi_hw.h"

static const UKE_SPI_HW_CONFIG g_UkeSpiInstances[] = {
    /* QUPv3_0 SE4 -> SPI4 @ 0x00A90000 (NT36532 Touch), GPIO 16..19 func 1, 6mA, GSI SE=4 proto=1(SPI) */
    {
        0x00A90000ULL,
        0x52008U,
        (1U << 18) | (1U << 19) | (1U << 20) | (1U << 21) | (1U << 26),
        0x183BCU,
        0x183C8U,
        4U,
        UKE_GSI_SE_INDEX_SPI4,
        UKE_GSI_PROTO_SPI,
        UKE_GSI_DEFAULT_GPII,
        0U,
        {
            { 16U, 1U, 0U, 2U },
            { 17U, 1U, 0U, 2U },
            { 18U, 1U, 0U, 2U },
            { 19U, 1U, 0U, 2U },
        }
    }
};

static uke_u16 ReadLe16(const uke_u8 *p)
{
    return (uke_u16)((uke_u16)p[0] | ((uke_u16)p[1] << 8));
}

static uke_u32 ReadLe32(const uke_u8 *p)
{
    return (uke_u32)p[0] |
           ((uke_u32)p[1] << 8) |
           ((uke_u32)p[2] << 16) |
           ((uke_u32)p[3] << 24);
}

int UkeSpiLookupHardwareConfig(uke_u64 sePhysBase, UKE_SPI_HW_CONFIG *outCfg)
{
    uke_u32 i;

    if (outCfg == 0) {
        return 0;
    }

    for (i = 0U; i < (uke_u32)(sizeof(g_UkeSpiInstances) / sizeof(g_UkeSpiInstances[0])); ++i) {
        if (g_UkeSpiInstances[i].SePhysBase == sePhysBase) {
            *outCfg = g_UkeSpiInstances[i];
            return 1;
        }
    }
    return 0;
}

uke_u32 UkeSpiCalcClkCfg(uke_u32 srcClkHz, uke_u32 targetHz, uke_u32 oversampling, uke_u32 *outDiv)
{
    uke_u64 reqHz;
    uke_u32 div;

    if (targetHz == 0U) {
        targetHz = 1000000U;
    }
    if (oversampling == 0U) {
        oversampling = 1U;
    }

    reqHz = (uke_u64)targetHz * (uke_u64)oversampling;
    div = (uke_u32)(((uke_u64)srcClkHz + reqHz - 1ULL) / reqHz);
    if (div == 0U) {
        div = 1U;
    }
    if (div > 0xFFFU) {
        div = 0xFFFU;
    }
    if (outDiv != 0) {
        *outDiv = div;
    }

    return (div << 4) | 1U;
}

uke_u32 UkeSpiCalcWordLenReg(uke_u8 bitsPerWord)
{
    if (bitsPerWord < 4U) {
        bitsPerWord = 8U;
    }
    if (bitsPerWord > 32U) {
        bitsPerWord = 32U;
    }
    return ((uke_u32)bitsPerWord - 4U) & 0x3FFU;
}

static uke_u32 BuildPackVec(uke_u32 startBit, uke_u32 wordLen, uke_u32 stop)
{
    return ((startBit & 0x1FU) << 5) |
           (1U << 4) | /* MSB to LSB */
           (((wordLen - 1U) & 0x7U) << 1) |
           (stop & 1U);
}

void UkeSpiCalcPacking(
    uke_u8 bitsPerWord,
    uke_u32 *outTxCfg0,
    uke_u32 *outTxCfg1,
    uke_u32 *outRxCfg0,
    uke_u32 *outRxCfg1
)
{
    uke_u32 cfg0;
    uke_u32 cfg1;

    if (bitsPerWord == 8U || bitsPerWord < 4U || bitsPerWord > 32U) {
        /* 4 x 8-bit MSB-first vectors filling one 32-bit FIFO word */
        cfg0 = UKE_PACKING_8BIT_CFG0;
        cfg1 = UKE_PACKING_8BIT_CFG1;
    } else if (bitsPerWord < 8U) {
        /* Pack 4 words per 32-bit FIFO entry (each word occupies an 8-bit lane) */
        uke_u32 v0 = BuildPackVec(bitsPerWord - 1U, bitsPerWord, 0U);
        uke_u32 v1 = BuildPackVec(8U + bitsPerWord - 1U, bitsPerWord, 0U);
        uke_u32 v2 = BuildPackVec(16U + bitsPerWord - 1U, bitsPerWord, 0U);
        uke_u32 v3 = BuildPackVec(24U + bitsPerWord - 1U, bitsPerWord, 1U);
        cfg0 = v0 | (v1 << 10);
        cfg1 = v2 | (v3 << 10);
    } else if (bitsPerWord <= 16U) {
        /* 1 word per 16-bit lane (2 words per 32-bit FIFO entry): high (bpw-8) bits then low 8 bits */
        uke_u32 hiBits = (uke_u32)bitsPerWord - 8U;
        uke_u32 v0 = BuildPackVec((uke_u32)bitsPerWord - 1U, hiBits, 0U);
        uke_u32 v1 = BuildPackVec(7U, 8U, 0U);
        uke_u32 v2 = BuildPackVec(16U + (uke_u32)bitsPerWord - 1U, hiBits, 0U);
        uke_u32 v3 = BuildPackVec(23U, 8U, 1U);
        cfg0 = v0 | (v1 << 10);
        cfg1 = v2 | (v3 << 10);
    } else {
        /* 17..32 bits: 1 word per 32-bit FIFO entry, split into 3 or 4 MSB-first vectors (<= 8 bits each) */
        uke_u32 rem = (uke_u32)bitsPerWord;
        uke_u32 vecs[4] = { 0U, 0U, 0U, 0U };
        uke_u32 idx = 0U;
        while (rem > 0U && idx < 4U) {
            uke_u32 chunk = (rem > 8U) ? 8U : rem;
            uke_u32 stop = (rem <= 8U) ? 1U : 0U;
            vecs[idx++] = BuildPackVec(rem - 1U, chunk, stop);
            rem -= chunk;
        }
        cfg0 = vecs[0] | (vecs[1] << 10);
        cfg1 = vecs[2] | (vecs[3] << 10);
    }

    if (outTxCfg0) *outTxCfg0 = cfg0;
    if (outTxCfg1) *outTxCfg1 = cfg1;
    if (outRxCfg0) *outRxCfg0 = cfg0;
    if (outRxCfg1) *outRxCfg1 = cfg1;
}

uke_u32 UkeSpiBuildCpolReg(uke_u32 oldVal, uke_u8 cpolHigh)
{
    /* Verified in spi-msm-geni.ko: CPOL sits at bit 2 (0x4), not bit 0 */
    if (cpolHigh) {
        return oldVal | UKE_SPI_CPOL_BIT;
    }
    return oldVal & ~UKE_SPI_CPOL_BIT;
}

uke_u32 UkeSpiBuildCphaReg(uke_u8 cphaSecondEdge)
{
    return cphaSecondEdge ? UKE_SPI_CPHA_BIT : 0U;
}

uke_u32 UkeSpiBuildDemuxInv(uke_u16 cs, uke_u8 csActiveHigh)
{
    if (csActiveHigh && cs < 4U) {
        return 1U << cs;
    }
    return 0U;
}

uke_u32 UkeSpiBuildDemuxSel(uke_u16 cs)
{
    return (uke_u32)(cs & 0x3U);
}

uke_u32 UkeSpiBuildMCmd0(uke_u8 mCmd, uke_u8 fragmentation)
{
    uke_u32 param = fragmentation ? UKE_SPI_M_PARAM_FRAGMENTATION : 0U;
    return (((uke_u32)(mCmd & 0x1FU)) << 27) | param;
}

uke_u32 UkeSpiBytesToTransLen(uke_u32 byteLen, uke_u8 bitsPerWord)
{
    uke_u32 bytesPerWord;

    if (bitsPerWord <= 8U) {
        return byteLen;
    }
    bytesPerWord = ((uke_u32)bitsPerWord + 7U) / 8U;
    return (byteLen + bytesPerWord - 1U) / bytesPerWord;
}

uke_u32 UkeSpiPackFifoWord(const uke_u8 *buf, uke_u32 availBytes)
{
    uke_u32 w = 0U;
    uke_u32 i;
    uke_u32 n = (availBytes < 4U) ? availBytes : 4U;

    for (i = 0U; i < n; ++i) {
        w |= ((uke_u32)buf[i]) << (i * 8U);
    }
    return w;
}

void UkeSpiUnpackFifoWord(uke_u32 word, uke_u8 *buf, uke_u32 wantBytes)
{
    uke_u32 i;
    uke_u32 n = (wantBytes < 4U) ? wantBytes : 4U;

    for (i = 0U; i < n; ++i) {
        buf[i] = (uke_u8)((word >> (i * 8U)) & 0xFFU);
    }
}

uke_u32 UkeSpiDecodeFifoDepth(uke_u32 qupHwVer, uke_u32 hwParamVal)
{
    uke_u32 major = (qupHwVer >> 28) & 0xFU;
    uke_u32 stepField = (qupHwVer >> 17) & 0x7FFU;
    uke_u32 mask = 0x3FU;
    uke_u32 depth;

    /* Per spi_geni_mas_setup disassembly: QUP >= 3.x / specific versions widen FIFO depth mask to 0xFF */
    if ((major > 3U && (stepField == 0x48U || (qupHwVer >> 30) != 0U)) || (qupHwVer >= 0x30900000U)) {
        mask = 0xFFU;
    }
    depth = (hwParamVal >> 16) & mask;
    if (depth < 4U) {
        depth = 16U;
    }
    return depth;
}

uke_u32 UkeSpiBuildTlmmCtl(uke_u32 oldCtl, const UKE_QUP_PIN_SPEC *pin)
{
    uke_u32 ctl = oldCtl;

    /* Preserve EGPIO bit behavior while setting pinmux func, pull, drive, and OE=0 */
    ctl &= ~((0x3U << 0) | (0xFU << 2) | (0x7U << 6) | (1U << 9));
    ctl |= ((uke_u32)(pin->Pull & 0x3U) << 0);
    ctl |= ((uke_u32)(pin->Func & 0xFU) << 2);
    ctl |= ((uke_u32)(pin->DriveIdx & 0x7U) << 6);
    if ((ctl & (1U << 11)) != 0U) {
        ctl |= (1U << 12);
    }
    return ctl;
}

int UkeSpiParseAcpiConnectionDescriptor(
    const uke_u8 *buf,
    uke_u32 len,
    UKE_SPI_TARGET_PARAMS *outParams
)
{
    uke_u16 typeFlags;
    uke_u16 typeDataLen;

    if (buf == 0 || outParams == 0 || len < 21U) {
        return 0;
    }
    if (buf[0] != UKE_ACPI_SERIAL_BUS_TAG || buf[5] != UKE_ACPI_SERIAL_BUS_SPI) {
        return 0;
    }

    typeFlags = ReadLe16(buf + 7);
    typeDataLen = ReadLe16(buf + 10);
    if (typeDataLen < 9U || len < (uke_u32)(12U + typeDataLen)) {
        return 0;
    }

    outParams->ConnectionSpeed = ReadLe32(buf + 12);
    outParams->DataBitLength = buf[16];
    outParams->ClockPhase = buf[17];
    outParams->ClockPolarity = buf[18];
    outParams->DeviceSelection = ReadLe16(buf + 19);
    outParams->ThreeWire = (uke_u8)(typeFlags & 0x1U);
    outParams->CsActiveHigh = (uke_u8)((typeFlags >> 1) & 0x1U);

    if (outParams->ConnectionSpeed == 0U) {
        outParams->ConnectionSpeed = 1000000U;
    }
    if (outParams->DataBitLength < 4U || outParams->DataBitLength > 32U) {
        outParams->DataBitLength = 8U;
    }
    return 1;
}

/* Unwrap SpbCx RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER (Version + PropertiesLength + ConnectionProperties[]). */
int UkeSpiParseRhConnectionProperties(
    const uke_u8 *rhBuf,
    uke_u32 rhBufBytes,
    UKE_SPI_TARGET_PARAMS *outParams
)
{
    uke_u32 version;
    uke_u32 propLen;

    if (rhBuf == 0 || outParams == 0 || rhBufBytes < 20U) {
        return 0;
    }

    version = ReadLe32(rhBuf);
    propLen = ReadLe32(rhBuf + 4U);
    if (version < 1U || propLen < 12U || propLen > (rhBufBytes - 8U)) {
        return 0;
    }

    return UkeSpiParseAcpiConnectionDescriptor(rhBuf + 8U, propLen, outParams);
}

uke_u32 UkeGsiChRegOffset(uke_u32 gpii, uke_u32 ch, uke_u32 regOff)
{
    return UKE_GSI_CH_BASE_OFF + (gpii * UKE_GSI_GPII_STRIDE) + (ch * UKE_GSI_CH_STRIDE) + regOff;
}

uke_u32 UkeGsiEvRegOffset(uke_u32 gpii, uke_u32 regOff)
{
    return UKE_GSI_EV_BASE_OFF + (gpii * UKE_GSI_GPII_STRIDE) + regOff;
}

uke_u32 UkeGsiChDoorbellOffset(uke_u32 gpii, uke_u32 ch, uke_u8 isMsb)
{
    return UKE_GSI_CH_DB_BASE_OFF + (gpii * UKE_GSI_GPII_STRIDE) + (ch * 8U) + (isMsb ? 4U : 0U);
}

uke_u32 UkeGsiEvDoorbellOffset(uke_u32 gpii, uke_u8 isMsb)
{
    return UKE_GSI_EV_DB_BASE_OFF + (gpii * UKE_GSI_GPII_STRIDE) + (isMsb ? 4U : 0U);
}

uke_u32 UkeGsiCmdRegOffset(uke_u32 gpii, uke_u32 regOff)
{
    return UKE_GSI_CMD_BASE_OFF + (gpii * UKE_GSI_GPII_STRIDE) + regOff;
}

uke_u32 UkeGsiBuildChConfig(uke_u8 dirTx, uke_u32 erIndex)
{
    /* element_size=16 (bits 31:24), ERINDEX (bits 19:14), DIR bit 3, CH_PROTOCOL_GPI=2 (bits 2:0) */
    return ((uke_u32)UKE_GSI_TRE_SIZE << 24) |
           ((erIndex & 0x3FU) << 14) |
           ((dirTx ? 1U : 0U) << 3) |
           2U;
}

uke_u32 UkeGsiBuildEvConfig(void)
{
    /* element_size=16 (bits 31:24), INBOUND_IRQ/MODE=1 (bit 16), INTYPE=2 (bits 3:0) */
    return ((uke_u32)UKE_GSI_TRE_SIZE << 24) | (1U << 16) | 2U;
}

uke_u32 UkeGsiBuildChScratch1(uke_u8 dirTx, uke_u8 seIdx, uke_u8 proto, uke_u8 irqMode)
{
    /* Verified from msm_gpi.ko gpi_alloc_chan (L4211/L4310) & GpiDxe (0x61e4..0x61f8):
     * bits [3:0] = SEID, bits [7:4] = PROTOCOL, bit 15 = IRQ_MODE, bit 16 = DIR (1=TX, 0=RX).
     */
    return ((dirTx ? 1U : 0U) << 16) |
           ((irqMode ? 1U : 0U) << 15) |
           (((uke_u32)proto & 0xFU) << 4) |
           ((uke_u32)seIdx & 0xFU);
}

uke_u32 UkeGsiBuildCmd(uke_u8 opcode, uke_u8 chOrEvId)
{
    return (((uke_u32)opcode) << 24) | ((uke_u32)chOrEvId & 0xFFU);
}

uke_u32 UkeGsiExtractState(uke_u32 cfgRegVal)
{
    return (cfgRegVal >> UKE_GSI_STATE_SHIFT) & UKE_GSI_STATE_MASK;
}

void UkeGsiBuildConfig0Tre(
    uke_u8 bitsPerWord,
    uke_u8 cpolHigh,
    uke_u8 cphaSecondEdge,
    uke_u8 loopback,
    uke_u8 csClkDelay,
    uke_u8 interWordDelay,
    uke_u16 dfsIdx,
    uke_u16 clkDiv,
    UKE_GSI_TRE *outTre
)
{
    uke_u32 wordLenField;
    uke_u32 flags;

    if (outTre == 0) {
        return;
    }

    if (bitsPerWord < 4U) {
        bitsPerWord = 8U;
    } else if (bitsPerWord > 32U) {
        bitsPerWord = 32U;
    }
    wordLenField = ((uke_u32)bitsPerWord - 4U) & 0xFFU;

    /* Verified in spi-msm-geni.ko 0x2ce4..0x2d34: bits[13:12]=CPOL|CPHA, bit8=LOOPBACK, bits[25:24]=3 (TX/RX pack) */
    flags = (loopback ? 1U : 0U) |
            ((cphaSecondEdge ? 1U : 0U) << 4) |
            ((cpolHigh ? 1U : 0U) << 5);

    outTre->Dw[0] = 0x03000000U | (flags << 8) | wordLenField;
    outTre->Dw[1] = (uke_u32)csClkDelay | (((uke_u32)interWordDelay) << 8);
    outTre->Dw[2] = (((uke_u32)dfsIdx) << 16) | ((uke_u32)clkDiv & 0xFFFU);
    outTre->Dw[3] = UKE_GSI_TRE_DW3_CONFIG0;
}

void UkeGsiBuildGoTre(
    uke_u8 cmd,
    uke_u16 cs,
    uke_u8 fragment,
    uke_u32 transLenWords,
    uke_u8 hasTx,
    uke_u8 hasRx,
    UKE_GSI_TRE *outTre
)
{
    uke_u32 dw3;

    if (outTre == 0) {
        return;
    }

    /* Verified in spi-msm-geni.ko 0x2ed4..0x2f34 */
    outTre->Dw[0] = (fragment ? (1U << 26) : 0U) |
                    (((uke_u32)cs & 0xFFU) << 8) |
                    ((uke_u32)cmd & 0xFFU);
    outTre->Dw[1] = 0U;
    outTre->Dw[2] = transLenWords;

    dw3 = UKE_GSI_TRE_DW3_GO_BASE;
    if (hasRx) {
        dw3 |= UKE_GSI_TRE_FLAG_LINK_RX;
    }
    if (hasTx) {
        dw3 |= UKE_GSI_TRE_FLAG_CHAIN;
    } else {
        dw3 |= UKE_GSI_TRE_FLAG_IEOB;
    }
    outTre->Dw[3] = dw3;
}

void UkeGsiBuildDmaTre(
    uke_u64 bufPhysAddr,
    uke_u32 byteLen,
    uke_u8 isTx,
    UKE_GSI_TRE *outTre
)
{
    if (outTre == 0) {
        return;
    }

    /* Verified in spi-msm-geni.ko 0x3068..0x3084 (RX) and 0x31b8..0x31d8 (TX) */
    outTre->Dw[0] = (uke_u32)(bufPhysAddr & 0xFFFFFFFFULL);
    outTre->Dw[1] = (uke_u32)((bufPhysAddr >> 32) & 0xFFFFFFFFULL);
    outTre->Dw[2] = byteLen & 0x00FFFFFFU;
    outTre->Dw[3] = isTx ? UKE_GSI_TRE_DW3_DMA_TX : UKE_GSI_TRE_DW3_DMA_RX;
}

int UkeGsiEventProducerIndex(uke_u64 ringPa, uke_u64 producerPa, uke_u32 *producerIndex)
{
    uke_u64 offset = producerPa - ringPa;
    if (producerPa < ringPa || offset >= UKE_GSI_RING_BYTES || offset % UKE_GSI_TRE_SIZE != 0U) {
        return 0;
    }
    *producerIndex = (uke_u32)(offset / UKE_GSI_TRE_SIZE);
    return 1;
}

void UkeGsiDecodeEv(const UKE_GSI_TRE *rawEv, UKE_GSI_EV_INFO *outInfo)
{
    if (rawEv == 0 || outInfo == 0) {
        return;
    }

    /* Verified in msm_gpi.ko 0x7320..0x7374 & 0x76dc..0x7700 */
    outInfo->TrePtr = (uke_u64)rawEv->Dw[0] | (((uke_u64)rawEv->Dw[1]) << 32);
    outInfo->XferLen = rawEv->Dw[2] & 0x000FFFFFU;
    outInfo->Code = (uke_u8)((rawEv->Dw[2] >> 24) & 0xFFU);
    outInfo->Status = (uke_u16)(rawEv->Dw[3] & 0xFFFFU);
    outInfo->Type = (uke_u8)((rawEv->Dw[3] >> 16) & 0xFFU);
    outInfo->ChId = (uke_u8)((rawEv->Dw[3] >> 24) & 0xFFU);
}

int UkeGsiIsHlosGpiiAllowed(uke_u32 gpii)
{
    return (gpii < 32U && ((UKE_GSI_HLOS_GPII_MASK & (1U << gpii)) != 0U)) ? 1 : 0;
}

int UkeGsiIsHlosOffsetSafe(uke_u32 offset)
{
    if (offset < UKE_GSI_HLOS_MIN_OFF || offset > (UKE_GSI_HLOS_MAX_OFF - 4U)) {
        return 0;
    }
    if ((offset & 3U) != 0U) {
        return 0;
    }
    return 1;
}

int UkeSpiIsBranchClockReady(uke_u32 cbcrVal, int allowHwCtl)
{
    if ((cbcrVal & UKE_GCC_CBCR_CLK_OFF) == 0U) {
        return 1;
    }
    if (allowHwCtl != 0 && (cbcrVal & UKE_GCC_CBCR_HW_CTL) != 0U) {
        return 1;
    }
    return 0;
}

int UkeSpiIsEngineUsable(uke_u32 fwRevisionRo)
{
    /* Only bits 15:8 (protocol ID) gate engine readiness; bit 0 is not an IF-disable flag here */
    return (((fwRevisionRo >> 8) & 0xFFU) == UKE_GENI_PROTO_SPI) ? 1 : 0;
}

int UkeSpiRcgSrcNeedsGpll0(uke_u32 cfgRcgr)
{
    uke_u32 srcSel = (cfgRcgr >> 8) & 0x7U;
    return (srcSel == 1U || srcSel == 6U) ? 1 : 0;
}

uke_u32 UkeSpiEstimateFreqFromRcg(uke_u32 cfgRcgr, uke_u32 mReg, uke_u32 nReg)
{
    uke_u32 srcSel = (cfgRcgr >> 8) & 0x7U;
    uke_u32 hidDiv = cfgRcgr & 0x1FU;
    uke_u32 mode = (cfgRcgr >> 12) & 0x3U;
    uke_u64 parentHz = 0ULL;
    uke_u64 rate;

    if (srcSel == 0U) {
        parentHz = (uke_u64)UKE_SM7675_XO_HZ;
    } else if (srcSel == 1U) {
        parentHz = UKE_SM7675_GPLL0_HZ;
    } else if (srcSel == 6U) {
        parentHz = UKE_SM7675_GPLL0_EVEN_HZ;
    } else {
        return 0U;
    }

    /* RCG2 half-integer divider: hidDiv <= 1 means bypass (/1); otherwise (hidDiv + 1) / 2 */
    rate = (hidDiv <= 1U) ? parentHz : ((parentHz * 2ULL) / (uke_u64)(hidDiv + 1U));

    if (mode != 0U) {
        uke_u32 m = mReg & 0xFFFFU;
        uke_u32 nMinusM = (~nReg) & 0xFFFFU;
        uke_u32 n = m + nMinusM;
        if (m > 0U && n > 0U) {
            rate = (rate * (uke_u64)m) / (uke_u64)n;
        }
    }

    return (uke_u32)rate;
}

int UkeSpiSelectDfsSlot(
    const UKE_SPI_DFS_SLOT *slots,
    uke_u32 slotCount,
    uke_u32 targetHz,
    UKE_SPI_DFS_SELECTION *outSel
)
{
    uke_u32 n;
    uke_u32 pass;

    if (slots == 0 || slotCount == 0U || outSel == 0) {
        return 0;
    }

    if (targetHz == 0U) {
        targetHz = 1000000U;
    }
    n = (slotCount > UKE_RCG2_DFS_SLOTS) ? UKE_RCG2_DFS_SLOTS : slotCount;

    for (pass = 0U; pass < 2U; ++pass) {
        int found = 0;
        uke_u32 bestDiff = 0xFFFFFFFFU;
        uke_u32 bestRate = 0xFFFFFFFFU;
        uke_u32 i;

        for (i = 0U; i < n; ++i) {
            uke_u32 coreHz = slots[i].RateHz;
            uke_u32 div = 1U;
            uke_u32 actualHz;
            uke_u32 diff;

            if (coreHz == 0U) {
                continue;
            }
            if (pass == 0U && coreHz > UKE_SPI_MAX_VALID_CORE_HZ) {
                continue;
            }

            (void)UkeSpiCalcClkCfg(coreHz, targetHz, 1U, &div);
            actualHz = coreHz / div;
            diff = (targetHz >= actualHz) ? (targetHz - actualHz) : (actualHz - targetHz);

            if (!found || diff < bestDiff || (diff == bestDiff && coreHz < bestRate)) {
                found = 1;
                bestDiff = diff;
                bestRate = coreHz;
                outSel->Slot = i;
                outSel->CoreHz = coreHz;
                outSel->ClkDiv = div;
                outSel->ActualHz = actualHz;
            }
        }

        if (found) {
            return 1;
        }
    }

    return 0;
}

uke_u32 UkeSmmuBuildSmr(uke_u32 sid)
{
    return UKE_SMMU_SMR_VALID | (sid & UKE_SMMU_SMR_ID_MASK);
}

uke_u32 UkeSmmuBuildS2crTranslate(uke_u32 bank)
{
    return bank & 0xFFU;
}

int UkeSmmuDecodeGeometry(
    uke_u32 idr0,
    uke_u32 idr1,
    uke_u32 *outNumSmrg,
    uke_u32 *outNumCb,
    uke_u32 *outPageSize,
    uke_u32 *outGlobalSize
)
{
    uke_u32 numSmrg = idr0 & 0xFFU;
    uke_u32 numCb = idr1 & 0xFFU;
    uke_u32 pageSize = ((idr1 >> 31) & 1U) ? 0x10000U : 0x1000U;
    uke_u32 numPageNdxb = (idr1 >> 28) & 7U;
    uke_u32 globalSize;

    if (numSmrg == 0U || numSmrg > 128U || numCb == 0U || numCb > 128U || numPageNdxb > 6U) {
        return 0;
    }

    globalSize = pageSize << (numPageNdxb + 1U);
    if (outNumSmrg != 0) {
        *outNumSmrg = numSmrg;
    }
    if (outNumCb != 0) {
        *outNumCb = numCb;
    }
    if (outPageSize != 0) {
        *outPageSize = pageSize;
    }
    if (outGlobalSize != 0) {
        *outGlobalSize = globalSize;
    }
    return 1;
}
