// SPDX-License-Identifier: MIT
#include "uke_audio_proto.h"

static UINT32 RdLe32(const UINT8 *p)
{
    return ((UINT32)p[0]) | (((UINT32)p[1]) << 8U) |
           (((UINT32)p[2]) << 16U) | (((UINT32)p[3]) << 24U);
}

/* =========================================================================
 * AudioReach GPR Packet Builder (Xiaomi Pad 7 VA TDM + Codec DMA Capture)
 * ========================================================================= */

#define GPR_HDR_BYTES          24U
#define GPR_DOMAIN_ADSP        2U
#define GPR_DOMAIN_APPS        3U
#define AR_PARAM_HDR           16U
#define AR_CMD_HDR             16U

#define AR_PARAM_CONT_CFG      0x08001000U
#define AR_PARAM_SG_CFG        0x08001001U
#define AR_PARAM_MOD_LIST      0x08001002U
#define AR_PARAM_MOD_PROP      0x08001003U
#define AR_PARAM_MOD_CONN      0x08001004U
#define AR_PARAM_SG_LIST       0x08001005U
#define AR_PARAM_RD_SH_MEM_CFG 0x08001007U
#define AR_PARAM_PCM_OUT       0x08001008U
#define AR_PARAM_MEDIA_FMT     0x0800100CU
#define AR_PROP_SG_PERF        0x0800100EU
#define AR_PROP_SG_DIR         0x0800100FU
#define AR_PROP_SG_SCENARIO    0x08001010U
#define AR_PROP_CONT_CAPS      0x08001011U
#define AR_PROP_CONT_POS       0x08001012U
#define AR_PROP_CONT_STACK     0x08001013U
#define AR_PROP_CONT_DOMAIN    0x08001014U
#define AR_PROP_PORT_INFO      0x08001015U
#define AR_PARAM_HW_EP_MF      0x08001017U
#define AR_PARAM_FS_FACTOR     0x08001018U
#define AR_PARAM_TDM_INTF      0x0800101BU
#define AR_PARAM_CODEC_DMA     0x08001063U
#define AR_PARAM_TDM_LANE      0x0800106AU
#define AR_PARAM_HW_EP_CLK     0x0800113CU
#define AR_PARAM_HW_EP_PWR     0x08001176U

#define AR_CONT_GC             0x0B001001U
#define AR_MEDIA_PCM           0x09001000U

typedef struct _AR_WR {
    UINT8  *Buf;
    UINT32  Pos;
    UINT32  Cap;
    UINT32  Bad;
} AR_WR;

static void Wr8(AR_WR *w, UINT32 v)
{
    if (w->Bad != 0U || w->Buf == 0 || w->Pos + 1U > w->Cap) { w->Bad = 1U; return; }
    w->Buf[w->Pos++] = (UINT8)(v & 0xFFU);
}
static void Wr16(AR_WR *w, UINT32 v) { Wr8(w, v); Wr8(w, v >> 8U); }
static void Wr32(AR_WR *w, UINT32 v) { Wr16(w, v); Wr16(w, v >> 16U); }
static void PadTo(AR_WR *w, UINT32 end) { while (!w->Bad && w->Pos < end) { Wr8(w, 0U); } }
static UINT32 Align8(UINT32 v) { return (v + 7U) & ~7U; }
static void Patch32(AR_WR *w, UINT32 at, UINT32 v)
{
    if (w->Bad == 0U && w->Buf != 0 && at + 4U <= w->Pos) {
        w->Buf[at + 0U] = (UINT8)(v & 0xFFU);
        w->Buf[at + 1U] = (UINT8)((v >> 8U) & 0xFFU);
        w->Buf[at + 2U] = (UINT8)((v >> 16U) & 0xFFU);
        w->Buf[at + 3U] = (UINT8)((v >> 24U) & 0xFFU);
    }
}

static void BeginGpr(AR_WR *w, UINT8 *out, UINT32 cap, UINT32 srcPort, UINT32 dstPort, UINT32 token, UINT32 opcode)
{
    w->Buf = out;
    w->Pos = 0U;
    w->Cap = (cap < UKE_AR_MAX_PKT) ? cap : UKE_AR_MAX_PKT;
    w->Bad = (out == 0) ? 1U : 0U;
    Wr32(w, 0U);
    Wr32(w, GPR_DOMAIN_ADSP | (GPR_DOMAIN_APPS << 8U));
    Wr32(w, srcPort);
    Wr32(w, dstPort);
    Wr32(w, token);
    Wr32(w, opcode);
}

static UINT32 EndGpr(AR_WR *w)
{
    if (w->Bad != 0U) { return 0U; }
    Patch32(w, 0U, ((GPR_HDR_BYTES / 4U) << 4U) | (w->Pos << 8U));
    return w->Pos;
}

static UINT32 CmdStart(AR_WR *w)
{
    UINT32 at = w->Pos;
    Wr32(w, 0U); Wr32(w, 0U); Wr32(w, 0U); Wr32(w, 0U);
    return at;
}
static void CmdEnd(AR_WR *w, UINT32 at) { Patch32(w, at + 12U, w->Pos - at - AR_CMD_HDR); }

static UINT32 ParamStart(AR_WR *w, UINT32 iid, UINT32 pid)
{
    UINT32 at = w->Pos;
    Wr32(w, iid); Wr32(w, pid); Wr32(w, 0U); Wr32(w, 0U);
    return at;
}
static void ParamEnd(AR_WR *w, UINT32 at)
{
    PadTo(w, at + Align8(w->Pos - at));
    Patch32(w, at + 8U, w->Pos - at - AR_PARAM_HDR);
}

typedef struct _AR_MOD_DEF { UINT32 ModId, Iid, InPorts, OutPorts; } AR_MOD_DEF;
typedef struct _AR_LINK_DEF { UINT32 FromIid, ToIid; } AR_LINK_DEF;

static UINT32 BuildGraphOpen(
    UINT8 *out, UINT32 cap, UINT32 port, UINT32 token,
    UINT32 sgId, UINT32 perf, UINT32 dir, UINT32 scenario,
    UINT32 contId, UINT32 contPos, UINT32 stackSz,
    const AR_MOD_DEF *mods, UINT32 modCnt,
    const AR_LINK_DEF *links, UINT32 linkCnt
)
{
    AR_WR w;
    UINT32 cmd, at, i;

    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_GRAPH_OPEN);
    cmd = CmdStart(&w);

    at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_SG_CFG);
    Wr32(&w, 1U); Wr32(&w, sgId); Wr32(&w, 3U);
    Wr32(&w, AR_PROP_SG_PERF);     Wr32(&w, 4U); Wr32(&w, perf);
    Wr32(&w, AR_PROP_SG_DIR);      Wr32(&w, 4U); Wr32(&w, dir);
    Wr32(&w, AR_PROP_SG_SCENARIO); Wr32(&w, 4U); Wr32(&w, scenario);
    ParamEnd(&w, at);

    at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_CONT_CFG);
    Wr32(&w, 1U); Wr32(&w, contId); Wr32(&w, 4U);
    Wr32(&w, AR_PROP_CONT_CAPS);   Wr32(&w, 8U); Wr32(&w, 1U); Wr32(&w, AR_CONT_GC);
    Wr32(&w, AR_PROP_CONT_POS);    Wr32(&w, 4U); Wr32(&w, contPos);
    Wr32(&w, AR_PROP_CONT_STACK);  Wr32(&w, 4U); Wr32(&w, stackSz);
    Wr32(&w, AR_PROP_CONT_DOMAIN); Wr32(&w, 4U); Wr32(&w, GPR_DOMAIN_ADSP);
    ParamEnd(&w, at);

    at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_MOD_LIST);
    Wr32(&w, 1U); Wr32(&w, sgId); Wr32(&w, contId); Wr32(&w, modCnt);
    for (i = 0U; i < modCnt; ++i) { Wr32(&w, mods[i].ModId); Wr32(&w, mods[i].Iid); }
    ParamEnd(&w, at);

    at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_MOD_PROP);
    Wr32(&w, modCnt);
    for (i = 0U; i < modCnt; ++i) {
        Wr32(&w, mods[i].Iid); Wr32(&w, 1U);
        Wr32(&w, AR_PROP_PORT_INFO); Wr32(&w, 8U);
        Wr32(&w, mods[i].InPorts); Wr32(&w, mods[i].OutPorts);
    }
    ParamEnd(&w, at);

    if (linkCnt > 0U && links != 0) {
        at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_MOD_CONN);
        Wr32(&w, linkCnt);
        for (i = 0U; i < linkCnt; ++i) {
            Wr32(&w, links[i].FromIid); Wr32(&w, 1U); /* OUT_PORT=1 */
            Wr32(&w, links[i].ToIid);   Wr32(&w, 2U); /* IN_PORT=2 */
        }
        ParamEnd(&w, at);
    }

    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArOpenSpeakerDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token)
{
    static const AR_MOD_DEF mods[] = { { UKE_AR_MOD_TDM_SINK, UKE_AR_IID_SPK_TDM, 1U, 0U } };
    return BuildGraphOpen(out, cap, port, token,
                          UKE_AR_SG_SPK_DEVICE, 2U, 1U, 1U,
                          UKE_AR_CONT_SPK_DEVICE, 4U, 8192U,
                          mods, 1U, 0, 0U);
}

UINT32 UkeArConfigSpeakerDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels)
{
    AR_WR w;
    UINT32 cmd, at;

    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_SET_CFG);
    cmd = CmdStart(&w);

    /* PARAM_ID_TDM_INTF_CFG (0x0800101B): VA LPAIF(3), idx=0, 4x32-bit slots, mask 0xF */
    at = ParamStart(&w, UKE_AR_IID_SPK_TDM, AR_PARAM_TDM_INTF);
    Wr32(&w, 3U);   /* lpaif_type = LPAIF_VA */
    Wr32(&w, 0U);   /* intf_idx = 0 */
    Wr16(&w, 1U);   /* sync_src = internal */
    Wr16(&w, 1U);   /* ctrl_data_out_enable = 1 */
    Wr32(&w, 0xFU); /* active_slot_mask = 4 slots */
    Wr16(&w, 4U);   /* nslots_per_frame = 4 */
    Wr16(&w, 32U);  /* slot_width = 32 */
    Wr16(&w, 0U);   /* sync_mode = 0 */
    Wr16(&w, 0U);   /* invert_sync_pulse = 0 */
    Wr16(&w, 1U);   /* sync_data_delay = 1 */
    Wr16(&w, 0U);   /* reserved */
    ParamEnd(&w, at);

    /* PARAM_ID_TDM_LANE_CFG (0x0800106A): active_lane_mask = 2 (SD1) */
    at = ParamStart(&w, UKE_AR_IID_SPK_TDM, AR_PARAM_TDM_LANE);
    Wr32(&w, 2U);
    ParamEnd(&w, at);

    /* PARAM_ID_HW_EP_MF_CFG (0x08001017) */
    at = ParamStart(&w, UKE_AR_IID_SPK_TDM, AR_PARAM_HW_EP_MF);
    Wr32(&w, rate); Wr16(&w, bits); Wr16(&w, channels); Wr32(&w, 1U);
    ParamEnd(&w, at);

    /* PARAM_ID_HW_EP_FRAME_SIZE_FACTOR (0x08001018) */
    at = ParamStart(&w, UKE_AR_IID_SPK_TDM, AR_PARAM_FS_FACTOR);
    Wr32(&w, 1U);
    ParamEnd(&w, at);

    /* PARAM_ID_HW_EP_CLK_ATTR_CFG (0x0800113C): clock_attribute = 4 */
    at = ParamStart(&w, UKE_AR_IID_SPK_TDM, AR_PARAM_HW_EP_CLK);
    Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 4U); Wr32(&w, 0U);
    ParamEnd(&w, at);

    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArOpenPlaybackStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token)
{
    static const AR_MOD_DEF mods[] = {
        { UKE_AR_MOD_WR_SHMEM, UKE_AR_IID_SPK_SHMEM, 0U, 1U },
        { UKE_AR_MOD_PCM_DEC,  UKE_AR_IID_SPK_DEC,   1U, 1U },
        { UKE_AR_MOD_PCM_CNV,  UKE_AR_IID_SPK_CNV,   1U, 1U },
    };
    static const AR_LINK_DEF links[] = {
        { UKE_AR_IID_SPK_SHMEM, UKE_AR_IID_SPK_DEC },
        { UKE_AR_IID_SPK_DEC,   UKE_AR_IID_SPK_CNV },
        { UKE_AR_IID_SPK_CNV,   UKE_AR_IID_SPK_TDM },
    };
    return BuildGraphOpen(out, cap, port, token,
                          UKE_AR_SG_SPK_STREAM, 2U, 2U, 1U,
                          UKE_AR_CONT_SPK_STREAM, 1U, 4096U,
                          mods, 3U, links, 3U);
}

static void WritePcmOutput(AR_WR *w, UINT32 iid, UINT16 bits, UINT16 ch, UINT32 interleave)
{
    UINT32 at = ParamStart(w, iid, AR_PARAM_PCM_OUT);
    UINT16 i;
    Wr32(w, 1U); Wr32(w, AR_MEDIA_PCM); Wr32(w, 16U + (UINT32)ch);
    Wr16(w, bits); Wr16(w, 1U); Wr16(w, bits); Wr16(w, (UINT16)(bits - 1U));
    Wr16(w, 1U); Wr16(w, interleave); Wr16(w, 0U); Wr16(w, ch);
    if (ch == 1U) {
        Wr8(w, 3U); /* PCM_CHANNEL_C (OS4 libagm.so 0x22404) */
    } else {
        for (i = 0U; i < ch; ++i) { Wr8(w, i + 1U); }
    }
    ParamEnd(w, at);
}

UINT32 UkeArConfigPlaybackStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels)
{
    AR_WR w;
    UINT32 cmd;
    (void)rate;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_SET_CFG);
    cmd = CmdStart(&w);
    WritePcmOutput(&w, UKE_AR_IID_SPK_DEC, bits, channels, 1U /* INTERLEAVED */);
    WritePcmOutput(&w, UKE_AR_IID_SPK_CNV, bits, channels, 3U /* DEINTERLEAVED_UNPACKED */);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArConfigPlaybackShmem(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels)
{
    AR_WR w;
    UINT32 cmd, at, body;
    UINT16 i;
    BeginGpr(&w, out, cap, port, UKE_AR_IID_SPK_SHMEM, token, UKE_AR_OP_SET_CFG);
    cmd = CmdStart(&w);
    at = ParamStart(&w, UKE_AR_IID_SPK_SHMEM, AR_PARAM_MEDIA_FMT);
    body = Align8(12U + 16U + channels);
    Wr32(&w, 1U); Wr32(&w, AR_MEDIA_PCM); Wr32(&w, body + AR_PARAM_HDR - 12U);
    Wr32(&w, rate); Wr16(&w, bits); Wr16(&w, 1U); Wr16(&w, bits); Wr16(&w, (UINT16)(bits - 1U));
    Wr16(&w, 1U); Wr16(&w, channels);
    for (i = 0U; i < channels; ++i) { Wr8(&w, i + 1U); }
    ParamEnd(&w, at);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArOpenMicDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token)
{
    static const AR_MOD_DEF mods[] = { { UKE_AR_MOD_CODEC_DMA_SRC, UKE_AR_IID_MIC_DMA, 0U, 1U } };
    return BuildGraphOpen(out, cap, port, token,
                          UKE_AR_SG_MIC_DEVICE, 2U, 1U, 2U,
                          UKE_AR_CONT_MIC_DEVICE, 4U, 8192U,
                          mods, 1U, 0, 0U);
}

UINT32 UkeArConfigMicDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels, UINT32 chMask)
{
    AR_WR w;
    UINT32 cmd, at;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_SET_CFG);
    cmd = CmdStart(&w);
    at = ParamStart(&w, UKE_AR_IID_MIC_DMA, AR_PARAM_HW_EP_MF);
    Wr32(&w, rate); Wr16(&w, bits); Wr16(&w, channels); Wr32(&w, 1U);
    ParamEnd(&w, at);
    at = ParamStart(&w, UKE_AR_IID_MIC_DMA, AR_PARAM_FS_FACTOR);
    Wr32(&w, 1U);
    ParamEnd(&w, at);
    at = ParamStart(&w, UKE_AR_IID_MIC_DMA, AR_PARAM_CODEC_DMA);
    Wr32(&w, 1U /* LPAIF_RXTX */); Wr32(&w, 4U /* CODEC_TX3 */); Wr32(&w, chMask);
    ParamEnd(&w, at);
    at = ParamStart(&w, UKE_AR_IID_MIC_DMA, AR_PARAM_HW_EP_PWR);
    Wr32(&w, 0U);
    ParamEnd(&w, at);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArOpenCaptureStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token)
{
    static const AR_MOD_DEF mods[] = {
        { UKE_AR_MOD_PCM_CNV,  UKE_AR_IID_MIC_CNV,   1U, 1U },
        { UKE_AR_MOD_PCM_ENC,  UKE_AR_IID_MIC_ENC,   1U, 1U },
        { UKE_AR_MOD_RD_SHMEM, UKE_AR_IID_MIC_SHMEM, 1U, 0U },
    };
    static const AR_LINK_DEF links[] = {
        { UKE_AR_IID_MIC_DMA, UKE_AR_IID_MIC_CNV },
        { UKE_AR_IID_MIC_CNV, UKE_AR_IID_MIC_ENC },
        { UKE_AR_IID_MIC_ENC, UKE_AR_IID_MIC_SHMEM },
    };
    return BuildGraphOpen(out, cap, port, token,
                          UKE_AR_SG_MIC_STREAM, 2U, 1U, 2U,
                          UKE_AR_CONT_MIC_STREAM, 1U /* STREAM */, 8192U,
                          mods, 3U, links, 3U);
}

UINT32 UkeArConfigCaptureStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels)
{
    AR_WR w;
    UINT32 cmd, at;
    (void)rate;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_SET_CFG);
    cmd = CmdStart(&w);
    WritePcmOutput(&w, UKE_AR_IID_MIC_CNV, bits, channels, 3U /* DEINTERLEAVED_UNPACKED */);
    WritePcmOutput(&w, UKE_AR_IID_MIC_ENC, bits, channels, 1U /* INTERLEAVED */);
    at = ParamStart(&w, UKE_AR_IID_MIC_SHMEM, AR_PARAM_RD_SH_MEM_CFG);
    Wr32(&w, 10U); /* Pack 10 x 1 ms frames = exact 10.000 ms (960 B) per READ_DONE (fixes 192 B / 500 Hz flood). */
    Wr32(&w, 0U); /* No metadata buffer is requested. */
    ParamEnd(&w, at);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArGraphCmd(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 opcode, UINT32 sgId)
{
    AR_WR w;
    UINT32 cmd, at;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, opcode);
    cmd = CmdStart(&w);
    at = ParamStart(&w, UKE_AR_APM_IID, AR_PARAM_SG_LIST);
    Wr32(&w, 1U); Wr32(&w, sgId);
    ParamEnd(&w, at);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArMemMap(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 bytes)
{
    AR_WR w;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_MEM_MAP);
    Wr16(&w, 3U); Wr16(&w, 1U); Wr32(&w, 0U);
    Wr32(&w, (UINT32)physAddr);
    Wr32(&w, (UINT32)(physAddr >> 32U));
    Wr32(&w, (bytes + 4095U) & ~4095U);
    PadTo(&w, w.Pos + AR_CMD_HDR);
    return EndGpr(&w);
}

UINT32 UkeArMemUnmap(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 handle)
{
    AR_WR w;
    BeginGpr(&w, out, cap, port, UKE_AR_APM_IID, token, UKE_AR_OP_MEM_UNMAP);
    Wr32(&w, handle);
    PadTo(&w, w.Pos + AR_CMD_HDR);
    return EndGpr(&w);
}

UINT32 UkeArWriteBuf(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 handle, UINT32 bytes)
{
    AR_WR w;
    BeginGpr(&w, out, cap, port, UKE_AR_IID_SPK_SHMEM, token, UKE_AR_OP_WRITE);
    Wr32(&w, (UINT32)physAddr); Wr32(&w, (UINT32)(physAddr >> 32U));
    Wr32(&w, handle); Wr32(&w, bytes);
    Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 0U);
    Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 0U);
    return EndGpr(&w);
}

UINT32 UkeArReadBuf(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 handle, UINT32 bytes)
{
    AR_WR w;
    BeginGpr(&w, out, cap, port, UKE_AR_IID_MIC_SHMEM, token, UKE_AR_OP_READ);
    Wr32(&w, (UINT32)physAddr); Wr32(&w, (UINT32)(physAddr >> 32U));
    Wr32(&w, handle); Wr32(&w, bytes);
    Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 0U); Wr32(&w, 0U);
    return EndGpr(&w);
}

UINT32 UkeArPrmClock(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 clockId, UINT32 hz)
{
    AR_WR w;
    UINT32 cmd, at;
    BeginGpr(&w, out, cap, port, UKE_AR_PRM_IID, token, hz ? UKE_AR_OP_PRM_REQUEST : UKE_AR_OP_PRM_RELEASE);
    cmd = CmdStart(&w);
    at = ParamStart(&w, UKE_AR_PRM_IID, 0x0800102CU);
    Wr32(&w, 1U); Wr32(&w, clockId);
    if (hz != 0U) { Wr32(&w, hz); Wr32(&w, 1U /* COUPLE_NO */); Wr32(&w, 0U); }
    Patch32(&w, at + 8U, w.Pos - at - AR_PARAM_HDR);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

UINT32 UkeArPrmVote(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 block, UINT32 enable)
{
    AR_WR w;
    UINT32 cmd, at;
    BeginGpr(&w, out, cap, port, UKE_AR_PRM_IID, token, enable ? UKE_AR_OP_PRM_REQUEST : UKE_AR_OP_PRM_RELEASE);
    cmd = CmdStart(&w);
    at = ParamStart(&w, UKE_AR_PRM_IID, 0x08001032U);
    Wr32(&w, block);
    Patch32(&w, at + 8U, w.Pos - at - AR_PARAM_HDR);
    CmdEnd(&w, cmd);
    return EndGpr(&w);
}

int UkeArParseAnswer(const UINT8 *inBuf, UINT32 inLen, UKE_AR_ANSWER *outAns)
{
    UINT32 w0, hdrBytes, pktSize, payloadLen, i;
    const UINT8 *d;

    if (inBuf == 0 || outAns == 0 || inLen < GPR_HDR_BYTES) {
        return -1;
    }
    for (i = 0U; i < (UINT32)sizeof(*outAns); ++i) { ((UINT8 *)outAns)[i] = 0U; }

    w0 = RdLe32(inBuf + 0U);
    hdrBytes = ((w0 >> 4U) & 0xFU) * 4U;
    pktSize  = w0 >> 8U;
    if ((w0 & 0xFU) != 0U || hdrBytes < GPR_HDR_BYTES || pktSize < hdrBytes || pktSize > inLen) {
        return -1;
    }

    outAns->SrcPort = RdLe32(inBuf + 8U);
    outAns->Token   = RdLe32(inBuf + 16U);
    outAns->Opcode  = RdLe32(inBuf + 20U);
    d               = inBuf + hdrBytes;
    payloadLen      = pktSize - hdrBytes;

    switch (outAns->Opcode) {
    case UKE_AR_OP_BASIC_RESULT:
        if (payloadLen < 8U) { return -1; }
        outAns->ResultOpcode = RdLe32(d + 0U);
        outAns->Status       = RdLe32(d + 4U);
        return 1;
    case UKE_AR_OP_MEM_MAP_DONE:
        if (payloadLen < 4U) { return -1; }
        outAns->Handle = RdLe32(d + 0U);
        return 2;
    case UKE_AR_OP_WRITE_DONE:
        if (payloadLen < 16U) { return -1; }
        outAns->Address = (UINT64)RdLe32(d + 0U) | ((UINT64)RdLe32(d + 4U) << 32U);
        outAns->Handle  = RdLe32(d + 8U);
        outAns->Status  = RdLe32(d + 12U);
        return 3;
    case UKE_AR_OP_READ_DONE:
        /* AudioReach SPF READ_DONE V2 (rd_sh_mem_ep_api.h), without a data offset. */
        if (payloadLen != 56U) { return -1; }
        outAns->Status    = RdLe32(d + 0U);
        outAns->Address   = (UINT64)RdLe32(d + 4U) | ((UINT64)RdLe32(d + 8U) << 32U);
        outAns->Handle    = RdLe32(d + 12U);
        outAns->DataBytes = RdLe32(d + 16U);
        outAns->TimestampLow = RdLe32(d + 20U);
        return 4;
    case UKE_AR_OP_PRM_REQUEST_DONE:
    case UKE_AR_OP_PRM_RELEASE_DONE:
        if (payloadLen < 4U) { return -1; }
        /* PRM_CMD_RSP_REQUEST_HW_RSC returns { param_id (4), status (4) } on live SPF */
        outAns->Status = (payloadLen >= 8U) ? RdLe32(d + 4U) : RdLe32(d + 0U);
        return 6;
    default:
        return 0;
    }
}

int UkeArReplyMatches(UINT32 opcode, const UKE_AR_ANSWER *answer)
{
    if (answer == 0) { return 0; }
    switch (answer->Opcode) {
    case UKE_AR_OP_BASIC_RESULT:
        return answer->ResultOpcode == opcode &&
               (opcode != UKE_AR_OP_MEM_MAP || answer->Status != 0U);
    case UKE_AR_OP_MEM_MAP_DONE:
        return opcode == UKE_AR_OP_MEM_MAP && answer->Handle != 0U;
    case UKE_AR_OP_PRM_REQUEST_DONE:
        return opcode == UKE_AR_OP_PRM_REQUEST;
    case UKE_AR_OP_PRM_RELEASE_DONE:
        return opcode == UKE_AR_OP_PRM_RELEASE;
    default:
        return 0;
    }
}

/* Undo only acknowledged transitions. Stop the stream before its device,
 * then close the two subgraphs before unmapping their shared memory. */
UINT32 UkeAudioGraphCleanupPlan(UKE_AUDIO_GRAPH_STAGE stage, UINT32 device, UINT32 stream,
                                UKE_AUDIO_GRAPH_CMD plan[UKE_AUDIO_GRAPH_STEPS])
{
    UINT32 n = 0U;
    if (stage >= UkeGraphStreamStarted) {
        plan[n].Opcode = UKE_AR_OP_GRAPH_STOP;
        plan[n++].Subgraph = stream;
    }
    if (stage >= UkeGraphDeviceStarted) {
        plan[n].Opcode = UKE_AR_OP_GRAPH_STOP;
        plan[n++].Subgraph = device;
    }
    if (stage >= UkeGraphStreamOpen) {
        plan[n].Opcode = UKE_AR_OP_GRAPH_CLOSE;
        plan[n++].Subgraph = stream;
    }
    if (stage >= UkeGraphDeviceOpen) {
        plan[n].Opcode = UKE_AR_OP_GRAPH_CLOSE;
        plan[n++].Subgraph = device;
    }
    return n;
}

void UkeAudioSubmitSlot(UKE_AUDIO_DMA_PENDING *pending, UINT32 slot, UINT32 token)
{
    pending->Tokens[slot] = token;
    pending->Mask |= 1U << slot;
}

int UkeAudioCompleteSlot(UKE_AUDIO_DMA_PENDING *pending, UINT64 base, UINT32 stride,
                         UINT32 handle, const UKE_AR_ANSWER *answer)
{
    UINT64 offset;
    UINT32 slot;
    if (handle == 0U || answer->Handle != handle || answer->Address < base || stride == 0U) {
        return 0;
    }
    offset = answer->Address - base;
    if (offset >= (UINT64)stride * UKE_AUDIO_DMA_RING_CHUNKS || offset % stride != 0U) {
        return 0;
    }
    slot = (UINT32)(offset / stride);
    if ((pending->Mask & (1U << slot)) == 0U || pending->Tokens[slot] != answer->Token) {
        return 0;
    }
    pending->Mask &= ~(1U << slot);
    return 1;
}
