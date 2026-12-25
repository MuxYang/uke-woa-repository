// SPDX-License-Identifier: MIT
#include "uke_wpss_qmi_internal.h"
#include "uke_wpss_lifecycle.h"

/* =========================================================================
 * Layer 3: QMI TLV Codec & Pad 7 WLFW Encoders/Decoders (Spec 02 Sec 5)
 * ========================================================================= */

void UkeQmiTlvWriterInit(UKE_QMI_TLV_WRITER *w, UINT8 *buf, UINT32 cap)
{
    if (w == 0) {
        return;
    }
    w->Buf      = buf;
    w->Cap      = cap;
    w->Pos      = 0U;
    w->Overflow = 0U;
}

void UkeQmiTlvPutRaw(UKE_QMI_TLV_WRITER *w, UINT8 tag, const UINT8 *val, UINT16 len)
{
    UINT32 need;

    if (w == 0 || w->Buf == 0 || w->Overflow != 0U) {
        return;
    }
    need = UKE_QMI_TLV_HDR_SIZE + (UINT32)len;
    if (need > (w->Cap - w->Pos)) {
        w->Overflow = 1U;
        return;
    }
    w->Buf[w->Pos + 0U] = tag;
    UkeWrLe16(w->Buf + w->Pos + 1U, len);
    if (len > 0U && val != 0) {
        UkeQmiCopyMem(w->Buf + w->Pos + UKE_QMI_TLV_HDR_SIZE, val, (UINT32)len);
    }
    w->Pos += need;
}

void UkeQmiTlvPutU8(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT8 val)
{
    UkeQmiTlvPutRaw(w, tag, &val, 1U);
}

void UkeQmiTlvPutU16(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT16 val)
{
    UINT8 b[2];
    UkeWrLe16(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 2U);
}

void UkeQmiTlvPutU32(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT32 val)
{
    UINT8 b[4];
    UkeWrLe32(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 4U);
}

void UkeQmiTlvPutU64(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT64 val)
{
    UINT8 b[8];
    UkeWrLe64(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 8U);
}

void UkeQmiTlvPutString(UKE_QMI_TLV_WRITER *w, UINT8 tag, const char *str, UINT32 maxLen)
{
    UINT32 len = UkeQmiStrLen(str, maxLen);
    if (len > 0xFFFFU) {
        len = 0xFFFFU;
    }
    UkeQmiTlvPutRaw(w, tag, (const UINT8 *)str, (UINT16)len);
}

void UkeQmiTlvIterInit(UKE_QMI_TLV_ITER *it, const UINT8 *buf, UINT32 len)
{
    if (it == 0) {
        return;
    }
    it->Buf = buf;
    it->Len = len;
    it->Pos = 0U;
}

int UkeQmiTlvIterNext(UKE_QMI_TLV_ITER *it, UKE_QMI_TLV_VIEW *outView)
{
    UINT8 tag;
    UINT16 len;

    if (it == 0 || outView == 0 || it->Buf == 0) {
        return 0;
    }
    if ((it->Len - it->Pos) < UKE_QMI_TLV_HDR_SIZE) {
        return 0;
    }

    tag = it->Buf[it->Pos + 0U];
    len = UkeRdLe16(it->Buf + it->Pos + 1U);
    if ((UINT32)len > (it->Len - it->Pos - UKE_QMI_TLV_HDR_SIZE)) {
        it->Pos = it->Len;
        return 0;
    }

    outView->Tag   = tag;
    outView->Len   = len;
    outView->Value = it->Buf + it->Pos + UKE_QMI_TLV_HDR_SIZE;
    it->Pos += UKE_QMI_TLV_HDR_SIZE + (UINT32)len;
    return 1;
}

void UkeQmiDecodeRespResult(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_RESP_STATUS *outStatus)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outStatus == 0) {
        return;
    }
    UkeQmiZeroMem(outStatus, (UINT32)sizeof(*outStatus));
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        if (v.Tag == 0x02U && v.Len >= 4U) {
            outStatus->Found  = 1U;
            outStatus->Result = UkeRdLe16(v.Value + 0U);
            outStatus->Error  = UkeRdLe16(v.Value + 2U);
            return;
        }
    }
}

void UkeQmiGetDefaultWlanCfgQca6750(UKE_QMI_WLAN_CFG_PARAMS *outCfg)
{
    /* Exact target_ce_config_wlan_qca6750 from Pad 7 qca_cld3_qca6750.ko (.data+0x3498) */
    static const UKE_QMI_CE_TGT_PIPE_CFG kTgtCfg[UKE_QMI_QCA6750_CE_TGT_COUNT] = {
        { 0U, 2,  32U,  2048U, 0x0U }, /* CE0: Host->Target HTC_CTRL */
        { 1U, 1,  32U,  2048U, 0x0U }, /* CE1: Target->Host HTT_DATA */
        { 2U, 1,  32U,  3520U, 0x0U }, /* CE2: Target->Host HTC/WMI */
        { 3U, 2,  32U,  3520U, 0x0U }, /* CE3: Host->Target WMI */
        { 4U, 2, 256U,   256U, 0x8U }, /* CE4: Host->Target HTT (DIS_INTR) */
        { 5U, 1,   2U,  2048U, 0x0U }, /* CE5: Target->Host PKTLOG/IPA */
        { 6U, 3,  32U, 16384U, 0x0U }, /* CE6: Target autonomous */
        { 7U, 1,  32U,  2048U, 0x0U }, /* CE7: Target->Host WMI_WMAC/Diag */
        { 8U, 3,  32U, 16384U, 0x0U }  /* CE8: Target autonomous */
    };

    /* Exact target_service_to_ce_map_qca6750 from Pad 7 qca_cld3_qca6750.ko (.data+0x3fb4) */
    static const UKE_QMI_CE_SVC_PIPE_CFG kSvcCfg[UKE_QMI_QCA6750_CE_SVC_COUNT] = {
        { 0x0104U, 2, 3U },
        { 0x0104U, 1, 2U },
        { 0x0102U, 2, 3U },
        { 0x0102U, 1, 2U },
        { 0x0101U, 2, 3U },
        { 0x0101U, 1, 2U },
        { 0x0103U, 2, 3U },
        { 0x0103U, 1, 2U },
        { 0x0100U, 2, 3U },
        { 0x0100U, 1, 2U },
        { 0x0001U, 2, 0U },
        { 0x0001U, 1, 2U },
        { 0x0300U, 2, 4U },
        { 0x0300U, 1, 1U },
        { 0x0600U, 1, 5U },
        { 0x0107U, 1, 7U },
        { 0x0000U, 0, 0U }
    };

    /*
     * Exact 29 shadow_reg_v2 HP/TP addresses computed by Pad 7 qca_cld3_qca6750.ko:
     * hal_construct_srng_shadow_regs (hw_srng_table_6750) +
     * ce_prepare_shadow_register_v2_cfg_srng (host_ce_config_wlan_qca6750).
     */
    static const UINT32 kShadowV2[UKE_QMI_QCA6750_SHADOW_V2_COUNT] = {
        0x00A3B02CU, 0x00A3B034U, 0x00A3B03CU, 0x00A3B044U, /* REO_DST[0..3] TP */
        0x00A3B05CU,                                        /* REO_EXCEPTION TP */
        0x00A3B018U,                                        /* REO_REINJECT HP */
        0x00A3B010U,                                        /* REO_CMD HP */
        0x00A3B074U,                                        /* REO_STATUS TP */
        0x00A46000U, 0x00A46008U, 0x00A46010U,              /* TCL_DATA[0..2] HP */
        0x00A46018U,                                        /* TCL_CMD_CREDIT HP */
        0x00A46034U,                                        /* TCL_STATUS TP */
        0x00A370B0U,                                        /* WBM_IDLE_LINK HP */
        0x00A37018U,                                        /* SW2WBM_RELEASE HP */
        0x00A370C4U, 0x00A370CCU, 0x00A370D4U, 0x00A370DCU, 0x00A370E4U, /* WBM2SW[0..4] TP */
        0x01B80400U,                                        /* CE0 SRC HP */
        0x01B83400U, 0x01B8340CU,                           /* CE1 DST HP + DST_STATUS TP */
        0x01B85400U, 0x01B8540CU,                           /* CE2 DST HP + DST_STATUS TP */
        0x01B86400U,                                        /* CE3 SRC HP */
        0x01B88400U,                                        /* CE4 SRC HP */
        0x01B8F400U, 0x01B8F40CU                            /* CE7 DST HP + DST_STATUS TP */
    };
    static const char kHostVer[] = "uke_wpss_f2b";
    UINT32 i;

    if (outCfg == 0) {
        return;
    }
    UkeQmiZeroMem(outCfg, (UINT32)sizeof(*outCfg));
    for (i = 0U; i < 16U && kHostVer[i] != '\0'; ++i) {
        outCfg->HostVersion[i] = kHostVer[i];
    }

    outCfg->TgtCfgCount = UKE_QMI_QCA6750_CE_TGT_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_CE_TGT_COUNT; ++i) {
        outCfg->TgtCfg[i] = kTgtCfg[i];
    }

    outCfg->SvcCfgCount = UKE_QMI_QCA6750_CE_SVC_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_CE_SVC_COUNT; ++i) {
        outCfg->SvcCfg[i] = kSvcCfg[i];
    }

    outCfg->ShadowRegV2Count = UKE_QMI_QCA6750_SHADOW_V2_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_SHADOW_V2_COUNT; ++i) {
        outCfg->ShadowRegV2[i] = kShadowV2[i];
    }
}

UINT32 UkeQmiEncodeIndRegisterReq(UINT8 *outTlv, UINT32 outCap, UINT32 *outLen)
{
    UKE_QMI_TLV_WRITER w;

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5A (exact WCN6750 TLVs; TLV 0x13 msa_ready omitted for 0x6750!) */
    UkeQmiTlvPutU8(&w, 0x10U, 1U);  /* fw_ready_enable */
    UkeQmiTlvPutU8(&w, 0x14U, 1U);  /* pin_connect_result_enable */
    UkeQmiTlvPutU32(&w, 0x15U, UKE_QMI_WLFW_CLIENT_ID_LENK); /* client_id "LENK" */
    UkeQmiTlvPutU8(&w, 0x18U, 1U);  /* fw_init_done_enable */
    UkeQmiTlvPutU8(&w, 0x1BU, 1U);  /* qdss_trace_req_mem_enable */
    UkeQmiTlvPutU8(&w, 0x1CU, 1U);  /* qdss_trace_save_enable */
    UkeQmiTlvPutU8(&w, 0x1DU, 1U);  /* qdss_trace_free_enable */
    UkeQmiTlvPutU8(&w, 0x1EU, 1U);  /* respond_get_info_enable */
    UkeQmiTlvPutU8(&w, 0x1FU, 1U);  /* m3_dump_upload_req_enable */
    UkeQmiTlvPutU8(&w, 0x23U, 1U);  /* m3_dump_upload_segments_req_enable */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeHostCapReqEx(
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 calDone,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;
    UINT8 ddrRanges[48]; /* STATIC_ARR[3] of {u64 start, u64 size} */

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiZeroMem(ddrRanges, (UINT32)sizeof(ddrRanges));
    UkeWrLe64(ddrRanges + 0U,  iovaStart);
    UkeWrLe64(ddrRanges + 8U,  iovaSize);
    UkeWrLe64(ddrRanges + 16U, msaStart);
    UkeWrLe64(ddrRanges + 24U, msaSize);
    /* [2] = { 0, 0 } */

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5B (WCN6750 skips 0x2D/0x2E and sends IOVA+MSA via TLV 0x1F) */
    UkeQmiTlvPutU32(&w, 0x10U, 1U);                         /* num_clients = 1 */
    UkeQmiTlvPutU8(&w, 0x14U, 1U);                          /* ddr_range_support = 1 */
    UkeQmiTlvPutU8(&w, 0x1AU, (calDone != 0U) ? 1U : 0U);   /* cal_done */
    UkeQmiTlvPutRaw(&w, 0x1FU, ddrRanges, 48U);             /* host_ddr_range[3] */
    UkeQmiTlvPutU32(&w, 0x20U, UKE_QMI_HOST_BUILD_PRIMARY); /* host_build_type = 2 */
    UkeQmiTlvPutU32(&w, 0x2CU, 8U);                         /* ddr_type = 8 (LPDDR5, /memory/ddr_device_type on SM7675 uke) */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeHostCapReq(
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    return UkeQmiEncodeHostCapReqEx(iovaStart, iovaSize, msaStart, msaSize, 0U, outTlv, outCap, outLen);
}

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
)
{
    UKE_QMI_TLV_WRITER w;
    UINT32 dataTlvNeed;

    if (outTlv == 0 || outLen == 0 || chunkData == 0 || chunkLen == 0U || chunkLen > UKE_QMI_BDF_MAX_CHUNK) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5F (exact WLFW_BDF_DOWNLOAD TLVs from icnss_wlfw_bdf_dnld_send_sync) */
    UkeQmiTlvPutU8(&w, 0x01U, 1U);          /* valid = 1 (mandatory) */
    UkeQmiTlvPutU32(&w, 0x10U, boardId);    /* file_id = board_id */
    UkeQmiTlvPutU32(&w, 0x11U, totalSize);  /* total_size */
    UkeQmiTlvPutU32(&w, 0x12U, segId);      /* seg_id */

    /* TLV 0x13: QMI_DATA_LEN (u16 data_len, esz=2!) + raw data[data_len] */
    dataTlvNeed = UKE_QMI_TLV_HDR_SIZE + 2U + (UINT32)chunkLen;
    if (w.Overflow == 0U && dataTlvNeed <= (w.Cap - w.Pos)) {
        w.Buf[w.Pos + 0U] = 0x13U;
        UkeWrLe16(w.Buf + w.Pos + 1U, (UINT16)(2U + chunkLen));
        UkeWrLe16(w.Buf + w.Pos + 3U, chunkLen);
        UkeQmiCopyMem(w.Buf + w.Pos + 5U, chunkData, (UINT32)chunkLen);
        w.Pos += dataTlvNeed;
    } else {
        w.Overflow = 1U;
    }

    UkeQmiTlvPutU8(&w, 0x14U, isEnd);       /* end (0 or 1) */
    UkeQmiTlvPutU8(&w, 0x15U, bdfType);     /* bdf_type (4=REGDB, 1=ELF) */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeWlanCfgReq(
    const UKE_QMI_WLAN_CFG_PARAMS *cfg,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;
    UINT32 i;

    if (cfg == 0 || outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (cfg->TgtCfgCount > UKE_QMI_WLAN_CFG_MAX_CE_TGT ||
        cfg->SvcCfgCount > UKE_QMI_WLAN_CFG_MAX_CE_SVC ||
        cfg->ShadowRegV2Count > UKE_QMI_WLAN_CFG_MAX_SHADOW_V2) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);

    /* TLV 0x10: host_version (QMI_STRING, <= 16 bytes, no NUL) */
    if (cfg->HostVersion[0] != '\0') {
        UkeQmiTlvPutString(&w, 0x10U, cfg->HostVersion, 16U);
    }

    /* TLV 0x11: u8 count + count * 20B wlfw_ce_tgt_pipe_cfg_s */
    if (cfg->TgtCfgCount > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->TgtCfgCount * 20U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x11U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->TgtCfgCount;
            p += 4U;
            for (i = 0U; i < cfg->TgtCfgCount; ++i) {
                UkeWrLe32(p + 0U,  cfg->TgtCfg[i].PipeNum);
                UkeWrLe32(p + 4U,  (UINT32)cfg->TgtCfg[i].PipeDir);
                UkeWrLe32(p + 8U,  cfg->TgtCfg[i].Nentries);
                UkeWrLe32(p + 12U, cfg->TgtCfg[i].NbytesMax);
                UkeWrLe32(p + 16U, cfg->TgtCfg[i].Flags);
                p += 20U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    /* TLV 0x12: u8 count + count * 12B wlfw_ce_svc_pipe_cfg_s */
    if (cfg->SvcCfgCount > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->SvcCfgCount * 12U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x12U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->SvcCfgCount;
            p += 4U;
            for (i = 0U; i < cfg->SvcCfgCount; ++i) {
                UkeWrLe32(p + 0U, cfg->SvcCfg[i].ServiceId);
                UkeWrLe32(p + 4U, (UINT32)cfg->SvcCfg[i].PipeDir);
                UkeWrLe32(p + 8U, cfg->SvcCfg[i].PipeNum);
                p += 12U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    /* TLV 0x14: u8 count + count * 4B wlfw_shadow_reg_v2_cfg_s (WCN6750 0x6750 branch) */
    if (cfg->ShadowRegV2Count > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->ShadowRegV2Count * 4U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x14U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->ShadowRegV2Count;
            p += 4U;
            for (i = 0U; i < cfg->ShadowRegV2Count; ++i) {
                UkeWrLe32(p, cfg->ShadowRegV2[i]);
                p += 4U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeWlanModeReq(
    UINT32 mode,
    UINT8 hwDebug,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    UkeQmiTlvPutU32(&w, 0x01U, mode);   /* mandatory mode: 0=MISSION, 4=OFF */
    UkeQmiTlvPutU8(&w, 0x10U, hwDebug); /* optional hw_debug */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

void UkeQmiDecodeCapResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_CAP_INFO *outCap)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outCap == 0) {
        return;
    }
    UkeQmiZeroMem(outCap, (UINT32)sizeof(*outCap));
    /* Default board_id to 0xFF when TLV 0x11 is omitted (matches stock QCA6750/SM7675 icnss2) */
    outCap->BoardId = 0xFFU;
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        switch (v.Tag) {
        case 0x10U: /* wlfw_rf_chip_info_s (8B) */
            if (v.Len >= 8U) {
                outCap->ChipId     = UkeRdLe32(v.Value + 0U);
                outCap->ChipFamily = UkeRdLe32(v.Value + 4U);
            }
            break;
        case 0x11U: /* wlfw_rf_board_info_s (4B) */
            if (v.Len >= 4U) {
                outCap->BoardId = UkeRdLe32(v.Value);
            }
            break;
        case 0x12U: /* wlfw_soc_info_s (4B) */
            if (v.Len >= 4U) {
                outCap->SocId = UkeRdLe32(v.Value);
            }
            break;
        case 0x13U: /* wlfw_fw_version_info_s: u32 fw_version + u8 ts_len + char[] */
            if (v.Len >= 4U) {
                outCap->FwVersion = UkeRdLe32(v.Value);
                if (v.Len >= 5U) {
                    UINT32 tsLen = (UINT32)v.Value[4];
                    UINT32 maxAvail = (UINT32)v.Len - 5U;
                    if (tsLen > maxAvail) {
                        tsLen = maxAvail;
                    }
                    if (tsLen >= (UINT32)sizeof(outCap->FwBuildTimestamp)) {
                        tsLen = (UINT32)sizeof(outCap->FwBuildTimestamp) - 1U;
                    }
                    UkeQmiCopyMem(outCap->FwBuildTimestamp, v.Value + 5U, tsLen);
                    outCap->FwBuildTimestamp[tsLen] = '\0';
                }
            }
            break;
        case 0x14U: { /* fw_build_id ASCII string */
            UINT32 n = (UINT32)v.Len;
            if (n >= (UINT32)sizeof(outCap->FwBuildId)) {
                n = (UINT32)sizeof(outCap->FwBuildId) - 1U;
            }
            UkeQmiCopyMem(outCap->FwBuildId, v.Value, n);
            outCap->FwBuildId[n] = '\0';
            break;
        }
        case 0x15U:
            if (v.Len >= 1U) {
                outCap->NumMacs = v.Value[0];
            }
            break;
        case 0x16U: /* cpr_info.voltage (mV), verified in icnss2.ko:0xeeb8..0xeed0 */
            if (v.Len >= 4U) {
                outCap->CprVoltageMv = UkeRdLe32(v.Value);
            }
            break;
        case 0x1AU:
            if (v.Len >= 8U) {
                outCap->FwCaps = UkeRdLe64(v.Value);
            }
            break;
        case 0x1EU:
            if (v.Len >= 4U) {
                outCap->BdfSupport = UkeRdLe32(v.Value);
            }
            break;
        case 0x1FU:
            if (v.Len >= 2U) {
                outCap->RegdbSupport = UkeRdLe16(v.Value);
            }
            break;
        default:
            break;
        }
    }
}

void UkeQmiDecodeDeviceInfoResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_DEVICE_INFO *outDev)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outDev == 0) {
        return;
    }
    UkeQmiZeroMem(outDev, (UINT32)sizeof(*outDev));
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        switch (v.Tag) {
        case 0x10U:
            if (v.Len >= 8U) {
                outDev->BarAddr = UkeRdLe64(v.Value);
            }
            break;
        case 0x11U:
            if (v.Len >= 4U) {
                outDev->BarSize = UkeRdLe32(v.Value);
            }
            break;
        case 0x12U:
            if (v.Len >= 8U) {
                outDev->MhiStateInfoAddr = UkeRdLe64(v.Value);
            }
            break;
        case 0x13U:
            if (v.Len >= 4U) {
                outDev->MhiStateInfoSize = UkeRdLe32(v.Value);
            }
            break;
        default:
            break;
        }
    }
}

/* =========================================================================
 * QMI WLFW Session Engine & Step-by-Step + Orchestrated APIs
 * ========================================================================= */

static UINT32 UkeQmiFail(UKE_QMI_CTX *qmi, UINT32 step, UINT32 err)
{
    if (qmi != 0) {
        qmi->Diag.LastStep  = step;
        qmi->Diag.LastError = err;
    }
    return err;
}

static void UkeQmiOnQrtrData(
    void *callbackCtx,
    const UKE_QRTR_HDR *hdr,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UKE_QMI_CTX *qmi = (UKE_QMI_CTX *)callbackCtx;
    UINT8 qmiType;
    UINT16 txnId;
    UINT16 msgId;
    UINT16 msgLen;
    const UINT8 *tlvBuf;
    UINT32 tlvLen;

    if (qmi == 0 || hdr == 0 || payload == 0 || payloadLen < UKE_QMI_HDR_SIZE) {
        return;
    }
    if (!qmi->Qrtr.WlfwFound || qmi->Qrtr.RemoteByeSeen ||
        hdr->DstNodeId != qmi->Qrtr.LocalNodeId || hdr->DstPortId != qmi->Qrtr.LocalPortId ||
        hdr->SrcNodeId != qmi->Qrtr.WlfwNode || hdr->SrcPortId != qmi->Qrtr.WlfwPort) {
        ++qmi->RejectedEndpoints;
        qmi->LastRejectedNode = hdr->SrcNodeId;
        qmi->LastRejectedPort = hdr->SrcPortId;
        qmi->LastRejectedDst = hdr->DstNodeId;
        return;
    }

    qmiType = payload[0];
    txnId   = UkeRdLe16(payload + 1U);
    msgId   = UkeRdLe16(payload + 3U);
    msgLen  = UkeRdLe16(payload + 5U);
    if ((UKE_QMI_HDR_SIZE + (UINT32)msgLen) > payloadLen) {
        return;
    }
    tlvBuf = payload + UKE_QMI_HDR_SIZE;
    tlvLen = (UINT32)msgLen;

    if (qmiType == UKE_QMI_TYPE_INDICATION) {
        switch (msgId) {
        case UKE_QMI_WLFW_FW_INIT_DONE_IND: {
            UKE_QMI_TLV_ITER it;
            UKE_QMI_TLV_VIEW v;
            qmi->Diag.FwInitDoneReceived = 1U;
            UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);
            while (UkeQmiTlvIterNext(&it, &v) != 0) {
                if (v.Tag == 0x10U && v.Len >= 4U) {
                    qmi->Diag.HangEventOffset = UkeRdLe32(v.Value);
                } else if (v.Tag == 0x11U && v.Len >= 2U) {
                    qmi->Diag.HangEventLength = UkeRdLe16(v.Value);
                }
            }
            break;
        }
        case UKE_QMI_WLFW_FW_READY_IND:
            qmi->Diag.FwReadyReceived = 1U;
            break;
        case UKE_QMI_WLFW_CAL_DONE_IND:
            qmi->Diag.CalDoneReceived = 1U;
            break;
        case UKE_QMI_WLFW_PIN_CONNECT_IND:
            qmi->Diag.PinConnectIndReceived = 1U;
            break;
        default:
            break;
        }
        return;
    }

    if (qmiType == UKE_QMI_TYPE_RESPONSE && !qmi->RespReceived && txnId != 0U &&
        msgId == qmi->PendingMsgId &&
        txnId == qmi->PendingTxnId) {
        UINT32 copyLen = (tlvLen > (UINT32)sizeof(qmi->QmiRespBuf))
            ? (UINT32)sizeof(qmi->QmiRespBuf)
            : tlvLen;
        if (copyLen > 0U) {
            UkeQmiCopyMem(qmi->QmiRespBuf, tlvBuf, copyLen);
        }
        qmi->RespLen      = copyLen;
        qmi->RespReceived = 1U;
    }
}

static UINT32 UkeQmiTransactSync(
    UKE_QMI_CTX *qmi,
    UINT16 msgId,
    UINT32 tlvLen,
    UKE_QMI_RESP_STATUS *outStatus
)
{
    UINT16 txnId;
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs;
    UINT32 err;
    UKE_QMI_RESP_STATUS st;

    if (qmi == 0 || qmi->Qrtr.WlfwFound == 0U) {
        return UKE_QMI_ERR_SERVER_TIMEOUT;
    }
    if ((UKE_QMI_HDR_SIZE + tlvLen) > (UINT32)sizeof(qmi->QmiTxBuf)) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }

    txnId = qmi->NextTxnId++;
    if (txnId == 0U) {
        txnId = qmi->NextTxnId++;
    }

    qmi->QmiTxBuf[0] = UKE_QMI_TYPE_REQUEST;
    UkeWrLe16(qmi->QmiTxBuf + 1U, txnId);
    UkeWrLe16(qmi->QmiTxBuf + 3U, msgId);
    UkeWrLe16(qmi->QmiTxBuf + 5U, (UINT16)tlvLen);

    qmi->PendingTxnId   = txnId;
    qmi->PendingMsgId   = msgId;
    qmi->RespReceived   = 0U;
    qmi->RespLen        = 0U;
    qmi->Diag.LastMsgId = msgId;
    qmi->Diag.LastTxnId = txnId;

    effMs = (qmi->TimeoutMs == 0U) ? UKE_QMI_DEFAULT_TIMEOUT_MS : qmi->TimeoutMs;
    deadlineUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);
    err = UkeQrtrSendData(
        &qmi->Qrtr,
        qmi->Qrtr.WlfwNode,
        qmi->Qrtr.WlfwPort,
        qmi->QmiTxBuf,
        UKE_QMI_HDR_SIZE + tlvLen,
        effMs
    );
    while (err == UKE_QMI_OK) {
        err = UkeQrtrPoll(&qmi->Qrtr);
        if (err != UKE_QMI_OK || qmi->RespReceived) {
            break;
        }
        if (UkeGlinkNowUs(&qmi->Glink, fallbackUs) >= deadlineUs) {
            err = UKE_QMI_ERR_RESP_TIMEOUT;
            break;
        }
        UkeGlinkDelayStep(&qmi->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
    qmi->PendingTxnId = 0U;
    qmi->PendingMsgId = 0U;
    if (err != UKE_QMI_OK) {
        return err;
    }

    UkeQmiDecodeRespResult(qmi->QmiRespBuf, qmi->RespLen, &st);
    qmi->Diag.LastQmiResult = st.Result;
    qmi->Diag.LastQmiError  = st.Error;
    if (outStatus != 0) {
        *outStatus = st;
    }
    if (st.Found == 0U || st.Result != 0U) {
        return UKE_QMI_ERR_QMI_RESULT_FAIL;
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiInit(
    UKE_QMI_CTX *qmi,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_GLINK_OPS *ops
)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    UkeQmiZeroMem(qmi, (UINT32)sizeof(*qmi));
    qmi->TimeoutMs = UKE_QMI_DEFAULT_TIMEOUT_MS;
    qmi->NextTxnId = 1U;

    err = UkeGlinkInit(
        &qmi->Glink,
        smemBase,
        smemSize,
        tcsrLockBase,
        tcsrLockSize,
        ipccBase,
        ipccSize,
        ops,
        0,
        0
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 1U, err);
    }

    UkeQrtrInit(&qmi->Qrtr, &qmi->Glink, UkeQmiOnQrtrData, qmi);
    return UKE_QMI_OK;
}

UINT32 UkeQmiOpenAndDiscover(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT32 effMs;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;

    err = UkeGlinkOpenIpcrtr(&qmi->Glink, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 2U, err);
    }

    err = UkeQrtrSendHello(&qmi->Qrtr, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 3U, err);
    }

    err = UkeQrtrWaitForWlfw(&qmi->Qrtr, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 4U, err);
    }

    return UKE_QMI_OK;
}

UINT32 UkeQmiSendIndRegister(UKE_QMI_CTX *qmi)
{
    UINT32 tlvLen = 0U;
    UINT32 err;
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeIndRegisterReq(
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 10U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_IND_REGISTER, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 11U, err);
    }

    UkeQmiTlvIterInit(&it, qmi->QmiRespBuf, qmi->RespLen);
    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        if (v.Tag == 0x10U && v.Len >= 8U) {
            qmi->Diag.IndRegFwStatus = UkeRdLe64(v.Value);
        }
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendHostCapEx(
    UKE_QMI_CTX *qmi,
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 calDone
)
{
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeHostCapReqEx(
        (iovaStart != 0ULL) ? iovaStart : UKE_QMI_DEFAULT_IOVA_START,
        (iovaSize != 0ULL)  ? iovaSize  : UKE_QMI_DEFAULT_IOVA_SIZE,
        (msaStart != 0ULL)  ? msaStart  : UKE_QMI_DEFAULT_MSA_START,
        (msaSize != 0ULL)   ? msaSize   : UKE_QMI_DEFAULT_MSA_SIZE,
        calDone,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 12U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_HOST_CAP, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 13U, err);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendHostCap(
    UKE_QMI_CTX *qmi,
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize
)
{
    return UkeQmiSendHostCapEx(qmi, iovaStart, iovaSize, msaStart, msaSize, 0U);
}

UINT32 UkeQmiSendCap(UKE_QMI_CTX *qmi, UKE_QMI_CAP_INFO *outCap)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_CAP, 0U, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 14U, err);
    }

    UkeQmiDecodeCapResp(qmi->QmiRespBuf, qmi->RespLen, &qmi->CapInfo);
    if (outCap != 0) {
        *outCap = qmi->CapInfo;
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendDeviceInfo(UKE_QMI_CTX *qmi, UKE_QMI_DEVICE_INFO *outDev)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_DEVICE_INFO, 0U, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 15U, err);
    }

    UkeQmiDecodeDeviceInfoResp(qmi->QmiRespBuf, qmi->RespLen, &qmi->DeviceInfo);
    if (outDev != 0) {
        *outDev = qmi->DeviceInfo;
    }

    /* icnss2.ko:0xe188 enforces bar_size >= 0x200000 (2 MiB) */
    if (qmi->DeviceInfo.BarAddr == 0ULL || qmi->DeviceInfo.BarSize < UKE_QMI_MIN_BAR_SIZE) {
        return UkeQmiFail(qmi, 16U, UKE_QMI_ERR_BAD_BAR_SIZE);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendBdfDownload(
    UKE_QMI_CTX *qmi,
    UINT8 bdfType,
    UINT32 boardId,
    const UINT8 *data,
    UINT32 dataSize,
    UINT32 *outChunksSent
)
{
    UINT32 offset = 0U;
    UINT32 segId  = 0U;

    if (outChunksSent != 0) {
        *outChunksSent = 0U;
    }
    if (qmi == 0 || data == 0 || dataSize == 0U) {
        return UkeQmiFail(qmi, 17U, UKE_QMI_ERR_INVALID_PARAM);
    }

    while (offset < dataSize) {
        UINT32 remain   = dataSize - offset;
        UINT16 chunkLen = (remain > UKE_QMI_BDF_MAX_CHUNK) ? (UINT16)UKE_QMI_BDF_MAX_CHUNK : (UINT16)remain;
        UINT8  isEnd    = (remain <= UKE_QMI_BDF_MAX_CHUNK) ? 1U : 0U;
        UINT32 tlvLen   = 0U;
        UINT32 err;

        err = UkeQmiEncodeBdfDownloadChunk(
            boardId,
            dataSize,
            segId,
            data + offset,
            chunkLen,
            isEnd,
            bdfType,
            qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
            (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
            &tlvLen
        );
        if (err != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 18U, err);
        }

        err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_BDF_DOWNLOAD, tlvLen, 0);
        if (err != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 19U, err);
        }

        offset += (UINT32)chunkLen;
        segId++;
        if (outChunksSent != 0) {
            *outChunksSent = segId;
        }
    }

    return UKE_QMI_OK;
}

static UINT32 UkeQmiWaitFwInitDone(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 startUs;
    UINT64 deadlineUs;
    UINT32 effMs;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;
    startUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
    deadlineUs = startUs + ((UINT64)effMs * 1000ULL);

    for (;;) {
        UINT64 nowUs;
        UINT64 elapsedUs;
        UINT32 stepUs;
        UINT32 pollError = UkeQrtrPoll(&qmi->Qrtr);
        if (pollError != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 20U, pollError);
        }
        if (qmi->Diag.FwInitDoneReceived != 0U || qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }
        nowUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
        if (nowUs >= deadlineUs) {
            return UkeQmiFail(qmi, 21U, UKE_QMI_ERR_FW_READY_TIMEOUT);
        }
        elapsedUs = (nowUs >= startUs) ? (nowUs - startUs) : 0ULL;
        stepUs = UkeQmiPollStepUs(
            elapsedUs,
            UKE_QMI_POLL_STEP_US,
            UKE_QMI_CAL_POLL_STEP_US,
            UKE_QMI_POLL_BACKOFF_AFTER_US
        );
        UkeGlinkDelayStep(&qmi->Glink, stepUs, &fallbackUs);
    }
}

UINT32 UkeQmiRunColdBootCal(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 startUs;
    UINT64 deadlineUs;
    UINT64 calDoneUs = 0ULL;
    UINT32 effMs;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_CALIBRATION, 0U);
    if (err != UKE_QMI_OK) {
        return err;
    }

    effMs = (timeoutMs == 0U) ? UKE_QMI_COLD_CAL_TIMEOUT_MS : timeoutMs;
    startUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
    deadlineUs = startUs + ((UINT64)effMs * 1000ULL);

    for (;;) {
        UINT64 nowUs;
        UINT64 elapsedUs;
        UINT32 stepUs;

        UINT32 pollError = UkeQrtrPoll(&qmi->Qrtr);
        if (pollError != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 26U, pollError);
        }
        if (qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }

        nowUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
        if (qmi->Diag.CalDoneReceived != 0U) {
            if (calDoneUs == 0ULL) {
                calDoneUs = nowUs;
            } else if ((nowUs - calDoneUs) >= ((UINT64)UKE_QMI_CAL_READY_GRACE_MS * 1000ULL)) {
                return UKE_QMI_OK;
            }
        }

        if (nowUs >= deadlineUs) {
            return UkeQmiFail(qmi, 27U, UKE_QMI_ERR_COLD_CAL_TIMEOUT);
        }

        elapsedUs = (nowUs >= startUs) ? (nowUs - startUs) : 0ULL;
        stepUs = UkeQmiPollStepUs(
            elapsedUs,
            UKE_QMI_POLL_STEP_US,
            UKE_QMI_CAL_POLL_STEP_US,
            UKE_QMI_POLL_BACKOFF_AFTER_US
        );
        UkeGlinkDelayStep(&qmi->Glink, stepUs, &fallbackUs);
    }
}

static UINT32 UkeQmiWaitFwReadyInternal(UKE_QMI_CTX *qmi, UINT32 timeoutMs, int requireFwReadyInd)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 startUs;
    UINT64 deadlineUs;
    UINT64 initDoneUs = 0ULL;
    UINT32 effMs;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;
    startUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
    deadlineUs = startUs + ((UINT64)effMs * 1000ULL);

    for (;;) {
        UINT64 nowUs;
        UINT64 elapsedUs;
        UINT32 stepUs;

        UINT32 pollError = UkeQrtrPoll(&qmi->Qrtr);
        if (pollError != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 20U, pollError);
        }

        if (qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }

        nowUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);

        /*
         * When requireFwReadyInd == 0 (legacy/non-cal_done path), preserve the
         * 500 ms grace window after FW_INIT_DONE_IND. On the cal_done=1 warm
         * resume path, wait strictly for WLFW_FW_READY_IND (0x0021) so a
         * timeout reliably triggers in-place cold-boot calibration fallback.
         */
        if (!requireFwReadyInd && qmi->Diag.FwInitDoneReceived != 0U) {
            if (initDoneUs == 0ULL) {
                initDoneUs = nowUs;
            } else if ((nowUs - initDoneUs) >= ((UINT64)UKE_QMI_FW_READY_GRACE_MS * 1000ULL)) {
                return UKE_QMI_OK;
            }
        }

        if (nowUs >= deadlineUs) {
            return UkeQmiFail(qmi, 21U, UKE_QMI_ERR_FW_READY_TIMEOUT);
        }

        elapsedUs = (nowUs >= startUs) ? (nowUs - startUs) : 0ULL;
        stepUs = UkeQmiPollStepUs(
            elapsedUs,
            UKE_QMI_POLL_STEP_US,
            UKE_QMI_CAL_POLL_STEP_US,
            UKE_QMI_POLL_BACKOFF_AFTER_US
        );
        UkeGlinkDelayStep(&qmi->Glink, stepUs, &fallbackUs);
    }
}

UINT32 UkeQmiWaitFwReady(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    return UkeQmiWaitFwReadyInternal(qmi, timeoutMs, 0);
}

UINT32 UkeQmiSendWlanCfg(UKE_QMI_CTX *qmi, const UKE_QMI_WLAN_CFG_PARAMS *cfgOrNull)
{
    UKE_QMI_WLAN_CFG_PARAMS defaultCfg;
    const UKE_QMI_WLAN_CFG_PARAMS *cfg;
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    if (cfgOrNull != 0) {
        cfg = cfgOrNull;
    } else {
        UkeQmiGetDefaultWlanCfgQca6750(&defaultCfg);
        cfg = &defaultCfg;
    }

    err = UkeQmiEncodeWlanCfgReq(
        cfg,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 22U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_WLAN_CFG, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 23U, err);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendWlanMode(UKE_QMI_CTX *qmi, UINT32 mode, UINT8 hwDebug)
{
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeWlanModeReq(
        mode,
        hwDebug,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 24U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_WLAN_MODE, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 25U, err);
    }

    qmi->Diag.MissionModeActive = (mode == UKE_QMI_WLAN_MODE_MISSION) ? 1U : 0U;
    return UKE_QMI_OK;
}

UINT32 UkeQmiRunMissionBringup(
    UKE_QMI_CTX *qmi,
    const UKE_QMI_MISSION_PARAMS *params,
    const UKE_QMI_MISSION_HOOKS *hooks
)
{
    UINT32 err;

    if (qmi == 0 || params == 0) {
        return UkeQmiFail(qmi, 30U, UKE_QMI_ERR_INVALID_PARAM);
    }

    /* 0. GLINK "IPCRTR" + QRTR HELLO + NEW_SERVER(0x45, 0x0301) */
    err = UkeQmiOpenAndDiscover(qmi, qmi->TimeoutMs);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 1. WLFW_IND_REGISTER (0x0020) */
    err = UkeQmiSendIndRegister(qmi);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 2. WLFW_HOST_CAP (0x0034) with TLV 0x1F host_ddr_range[0..1] */
    if (params->CalDone != 0U && hooks != 0 && hooks->OnBootPhase != 0) {
        hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_HOST_CAP_CALDONE);
    }
    err = UkeQmiSendHostCapEx(
        qmi,
        params->HostIovaStart,
        params->HostIovaSize,
        params->MsaStart,
        params->MsaSize,
        params->CalDone
    );
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 3. WLFW_CAP (0x0024) -> cpr_info.voltage, board_id, chip_id */
    err = UkeQmiSendCap(qmi, 0);
    if (err != UKE_QMI_OK) {
        return err;
    }
    if (hooks != 0 && hooks->OnCapReceived != 0) {
        if (hooks->OnCapReceived(hooks->HookCtx, &qmi->CapInfo) != 0U) {
            return UkeQmiFail(qmi, 31U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 4. WLFW_DEVICE_INFO (0x004C) -> bar_addr, bar_size */
    err = UkeQmiSendDeviceInfo(qmi, 0);
    if (err != UKE_QMI_OK) {
        return err;
    }
    if (hooks != 0 && hooks->OnDeviceInfo != 0) {
        if (hooks->OnDeviceInfo(hooks->HookCtx, &qmi->DeviceInfo) != 0U) {
            return UkeQmiFail(qmi, 32U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 5a. WLFW_BDF_DOWNLOAD (0x0025): bdf_type=4 (REGDB) regdb_xiaomi.bin */
    if (params->RegdbData != 0 && params->RegdbSize > 0U) {
        err = UkeQmiSendBdfDownload(
            qmi,
            UKE_QMI_BDF_TYPE_REGDB,
            qmi->CapInfo.BoardId,
            params->RegdbData,
            params->RegdbSize,
            &qmi->Diag.RegdbChunksSent
        );
        if (err != UKE_QMI_OK) {
            return err;
        }
    }

    /* 5b. WLFW_BDF_DOWNLOAD (0x0025): bdf_type=1 (ELF) bd_o82.elf */
    if (params->BdfData != 0 && params->BdfSize > 0U) {
        err = UkeQmiSendBdfDownload(
            qmi,
            UKE_QMI_BDF_TYPE_ELF,
            qmi->CapInfo.BoardId,
            params->BdfData,
            params->BdfSize,
            &qmi->Diag.BdfChunksSent
        );
        if (err != UKE_QMI_OK) {
            return err;
        }
    }

    /* 6. Await WLFW_FW_INIT_DONE_IND (0x0038) */
    err = UkeQmiWaitFwInitDone(qmi, (qmi->TimeoutMs > 10000U) ? qmi->TimeoutMs : 10000U);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /*
     * 7. WCN6750 Cold-Boot RF Calibration (icnss_driver_event_work @ 0x74f8..0x7534):
     *    - Cold boot (SkipColdBootCal == 0): after FW_INIT_DONE (0x0038), send
     *      WLFW_WLAN_MODE(7 = CALIBRATION) and await CAL_DONE + FW_READY (~6.5s).
     *    - Warm resume (SkipColdBootCal != 0 && CalDone != 0): hardware does not
     *      spontaneously emit FW_READY_IND after FW_INIT_DONE on cal_done=1, so
     *      proceed directly to WLAN_CFG + WLAN_MODE(MISSION); if the firmware
     *      rejects either command, fall back in-place to MODE(CALIBRATION) once.
     */
    {
        UINT32 directMission = (params->SkipColdBootCal != 0U && params->CalDone != 0U) ? 1U : 0U;

        if (qmi->Diag.FwReadyReceived == 0U) {
            if (params->SkipColdBootCal == 0U) {
                err = UkeQmiRunColdBootCal(qmi, UKE_QMI_COLD_CAL_TIMEOUT_MS);
                if (err == UKE_QMI_OK && hooks != 0 && hooks->OnBootPhase != 0) {
                    hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_COLD_CAL_DONE);
                }
            } else if (directMission != 0U) {
                if (hooks != 0 && hooks->OnBootPhase != 0) {
                    hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_WARM_READY_OK);
                }
                err = UKE_QMI_OK;
            } else {
                err = UkeQmiWaitFwReadyInternal(qmi, (qmi->TimeoutMs > 10000U) ? qmi->TimeoutMs : 10000U, 0);
            }
            if (err != UKE_QMI_OK) {
                return err;
            }
        } else if (params->SkipColdBootCal != 0U && hooks != 0 && hooks->OnBootPhase != 0) {
            hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_WARM_READY_OK);
        }
        if (hooks != 0 && hooks->OnFwReady != 0) {
            if (hooks->OnFwReady(hooks->HookCtx, &qmi->CapInfo, &qmi->DeviceInfo) != 0U) {
                return UkeQmiFail(qmi, 33U, UKE_QMI_ERR_HOOK_FAILED);
            }
        }

        /* 8. WLFW_WLAN_CFG (0x0023): CE pipes + svc map + shadow_reg_v2 */
        err = UkeQmiSendWlanCfg(qmi, params->WlanCfgOverride);
        if (err != UKE_QMI_OK && directMission != 0U &&
            err != UKE_QMI_ERR_CANCELLED && err != UKE_QMI_ERR_REMOTE_BYE) {
            directMission = 0U;
            qmi->Diag.ColdCalFallbackUsed = 1U;
            if (hooks != 0 && hooks->OnBootPhase != 0) {
                hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_FALLBACK_COLD);
            }
            err = UkeQmiRunColdBootCal(qmi, UKE_QMI_COLD_CAL_TIMEOUT_MS);
            if (err == UKE_QMI_OK) {
                if (hooks != 0 && hooks->OnBootPhase != 0) {
                    hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_COLD_CAL_DONE);
                }
                err = UkeQmiSendWlanCfg(qmi, params->WlanCfgOverride);
            }
        }
        if (err != UKE_QMI_OK) {
            return err;
        }

        /* Allow driver to configure CE0..CE3 SRNG & MSI1 right before MISSION */
        if (hooks != 0 && hooks->OnPreMissionMode != 0) {
            if (hooks->OnPreMissionMode(hooks->HookCtx, &qmi->DeviceInfo) != 0U) {
                return UkeQmiFail(qmi, 34U, UKE_QMI_ERR_HOOK_FAILED);
            }
        }

        /* 9. WLFW_WLAN_MODE (0x0022): MISSION = 0 */
        err = UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_MISSION, params->HwDebug);
        if (err != UKE_QMI_OK && directMission != 0U &&
            err != UKE_QMI_ERR_CANCELLED && err != UKE_QMI_ERR_REMOTE_BYE) {
            directMission = 0U;
            qmi->Diag.ColdCalFallbackUsed = 1U;
            if (hooks != 0 && hooks->OnBootPhase != 0) {
                hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_FALLBACK_COLD);
            }
            err = UkeQmiRunColdBootCal(qmi, UKE_QMI_COLD_CAL_TIMEOUT_MS);
            if (err == UKE_QMI_OK) {
                if (hooks != 0 && hooks->OnBootPhase != 0) {
                    hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_COLD_CAL_DONE);
                }
                err = UkeQmiSendWlanCfg(qmi, params->WlanCfgOverride);
            }
            if (err == UKE_QMI_OK && hooks != 0 && hooks->OnPreMissionMode != 0) {
                if (hooks->OnPreMissionMode(hooks->HookCtx, &qmi->DeviceInfo) != 0U) {
                    return UkeQmiFail(qmi, 34U, UKE_QMI_ERR_HOOK_FAILED);
                }
            }
            if (err == UKE_QMI_OK) {
                err = UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_MISSION, params->HwDebug);
            }
        }
        if (err != UKE_QMI_OK) {
            return err;
        }
        if (hooks != 0 && hooks->OnBootPhase != 0) {
            hooks->OnBootPhase(hooks->HookCtx, UKE_QMI_BOOT_PHASE_MISSION_OK);
        }
    }

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /* Best-effort QMI_WLFW_INI_REQ_V01 (0x002F, enablefwlog=1) to capture Q6 logs on CE7/CE2 */
    {
        UKE_QMI_TLV_WRITER iniW;
        UkeQmiTlvWriterInit(
            &iniW,
            qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
            (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE
        );
        UkeQmiTlvPutU8(&iniW, 0x10U, 0U); /* enablefwlog = 0 (stock Android default, avoid RX ISR dbglog flood) */
        if (iniW.Overflow == 0U) {
            (void)UkeQmiTransactSync(qmi, 0x002FU, iniW.Pos, 0);
        }
    }
#endif

    qmi->Diag.LastError = UKE_QMI_OK;
    return UKE_QMI_OK;
}

UINT32 UkeQmiShutdownMission(UKE_QMI_CTX *qmi)
{
    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (!qmi->Diag.MissionModeActive) {
        return UKE_QMI_OK;
    }
    if (!qmi->Qrtr.WlfwFound || qmi->Qrtr.RemoteByeSeen) {
        return UKE_QMI_ERR_REMOTE_BYE;
    }
    return UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_OFF, 0U);
}
