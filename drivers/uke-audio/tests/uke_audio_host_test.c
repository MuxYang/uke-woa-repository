// SPDX-License-Identifier: MIT
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "uke_audio_proto.h"

static int gPass = 0, gFail = 0;
#define CHECK(c, m) do { if (c) gPass++; else { gFail++; fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, m); } } while (0)

static double MeasureDspSineDb(double freqHz, UINT32 volumePct, int leftOnly, double *outRightRatioDb)
{
    UKE_AUDIO_DSP_STATE dsp;
    static INT16 inBuf[9600 * 2];
    static INT16 outBuf[9600 * 4];
    const double fs = 48000.0;
    const double pi2 = 6.28318530717958647692;
    const double amp = 4000.0; /* well below soft-knee limiter threshold */
    UINT32 i, start = 4800U, n = 4800U;
    double reL = 0.0, imL = 0.0, reR = 0.0, imR = 0.0;
    double magL, magR;

    for (i = 0U; i < 9600U; ++i) {
        double v = amp * sin((pi2 * freqHz * (double)i) / fs);
        inBuf[i * 2U + 0U] = (INT16)(v >= 0.0 ? (v + 0.5) : (v - 0.5));
        inBuf[i * 2U + 1U] = leftOnly ? 0 : inBuf[i * 2U + 0U];
    }
    UkeAudioDspReset(&dsp);
    dsp.VolumePct = volumePct;
    UkeAudioStereoToQuadDspS16(inBuf, outBuf, 9600U, &dsp);

    for (i = 0U; i < n; ++i) {
        /* Sum TL + BL and TR + BR coherent axis response */
        double sL = 0.5 * ((double)outBuf[(start + i) * 4U + 2U] + (double)outBuf[(start + i) * 4U + 3U]);
        double sR = 0.5 * ((double)outBuf[(start + i) * 4U + 0U] + (double)outBuf[(start + i) * 4U + 1U]);
        double ph = (pi2 * freqHz * (double)i) / fs;
        reL += sL * cos(ph);
        imL += sL * sin(ph);
        reR += sR * cos(ph);
        imR += sR * sin(ph);
    }
    magL = sqrt((reL * reL) + (imL * imL)) / ((double)n * 0.5);
    magR = sqrt((reR * reR) + (imR * imR)) / ((double)n * 0.5);
    if (outRightRatioDb != NULL) {
        *outRightRatioDb = 20.0 * log10((magR + 1e-6) / (magL + 1e-6));
    }
    return 20.0 * log10((magL + 1e-6) / amp);
}

static void CheckQuadraticVirtualBassPurity(void)
{
    UKE_AUDIO_DSP_STATE dsp;
    static INT16 inBuf[9600 * 2];
    static INT16 outBuf[9600 * 4];
    const double fs = 48000.0;
    const double pi2 = 6.28318530717958647692;
    UINT32 i, h;
    double p75 = 0.0, p150 = 0.0, hiHarmMax = 0.0;

    for (i = 0U; i < 9600U; ++i) {
        /* 80 Hz = exact 8.0 cycles in 4800 frames (zero DFT window leakage) */
        INT16 s = (INT16)(8000.0 * sin((pi2 * 80.0 * (double)i) / fs));
        inBuf[i * 2U + 0U] = s;
        inBuf[i * 2U + 1U] = s;
    }
    UkeAudioDspReset(&dsp);
    dsp.VolumePct = 80U;
    UkeAudioStereoToQuadDspS16(inBuf, outBuf, 9600U, &dsp);

    for (h = 1U; h <= 20U; ++h) {
        double re = 0.0, im = 0.0, mag;
        double f = 80.0 * (double)h;
        for (i = 0U; i < 4800U; ++i) {
            double s = 0.5 * ((double)outBuf[(4800U + i) * 4U + 2U] + (double)outBuf[(4800U + i) * 4U + 3U]);
            double ph = (pi2 * f * (double)i) / fs;
            re += s * cos(ph);
            im += s * sin(ph);
        }
        mag = sqrt((re * re) + (im * im)) / 2400.0;
        if (h == 1U) p75 = mag;
        if (h == 2U) p150 = mag;
        if (h >= 7U && mag > hiHarmMax) hiHarmMax = mag; /* >= 560 Hz grit check */
    }
    {
        double upperThdDb = 20.0 * log10((hiHarmMax + 1e-6) / (p150 + 1e-6));
        double harm2RatioDb = 20.0 * log10((p150 + 1e-6) / (p75 + 1e-6));
        printf("Vbass 80Hz: H2/H1=%+.1f dB, upper>=560Hz/H2=%.1f dB\n", harm2RatioDb, upperThdDb);
        CHECK(p150 > 400.0 && upperThdDb < -40.0,
              "Quadratic virtual bass produces clean 2nd harmonic with <-40 dB upper spill");
    }
}

static void CheckPcmChunkStats(void)
{
    UKE_AUDIO_PCM_STATS st;
    const INT16 zeros[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    const INT16 constant[8] = { 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234, 0x1234 };
    const INT16 pattern[4] = { -32768, 32767, 0, 1 };

    UkeAudioAnalyzePcmChunk(zeros, 8U, &st);
    CHECK(st.Samples == 8U && st.ZeroSamples == 8U && st.NonZeroSamples == 0U,
          "PCM stats: all-zero chunk counts 8 zeros");
    CHECK(st.MinSample == 0 && st.MaxSample == 0 && st.FirstPair == 0U && st.SecondPair == 0U,
          "PCM stats: all-zero chunk has zero range/pairs");

    UkeAudioAnalyzePcmChunk(constant, 8U, &st);
    CHECK(st.ZeroSamples == 0U && st.NonZeroSamples == 8U,
          "PCM stats: constant chunk counts 8 non-zeros");
    CHECK(st.MinSample == 0x1234 && st.MaxSample == 0x1234,
          "PCM stats: constant chunk min=max=0x1234");
    CHECK(st.FirstPair == 0x12341234U && st.SecondPair == 0x12341234U,
          "PCM stats: constant chunk packs pairs");

    UkeAudioAnalyzePcmChunk(pattern, 4U, &st);
    CHECK(st.MinSample == -32768 && st.MaxSample == 32767,
          "PCM stats: pattern min/max");
    CHECK(st.FirstPair == 0x7FFF8000U && st.SecondPair == 0x00010000U,
          "PCM stats: pattern first/second pairs");

    UkeAudioAnalyzePcmChunk(NULL, 0U, &st);
    CHECK(st.Samples == 0U && st.ZeroSamples == 0U && st.NonZeroSamples == 0U,
          "PCM stats: null/empty chunk is safe");
}

static void CheckMicMapSelection(void)
{
    UKE_AUDIO_MIC_MAP m;
    UINT32 sel;

    CHECK(UKE_AUDIO_MIC_MAP_DEFAULT == UKE_AUDIO_MIC_MAP_SEL_ADC3,
          "MicMapSel default is 1 (vendor ADC3 port map)");
    CHECK(UKE_AUDIO_MIC_BIAS_FIX_DEFAULT == UKE_AUDIO_MIC_BIAS_FIX_VENDOR,
          "MicBiasFix default is 1 (vendor MICB3 TEST_CTL registers)");

    /* MicMapSel=0: the exact .42/.49 DMIC0 tuple and register values. */
    memset(&m, 0xAA, sizeof(m));
    sel = UkeAudioSelectMicMap(UKE_AUDIO_MIC_MAP_SEL_LEGACY, &m);
    CHECK(sel == 0U && m.Sel == 0U, "MicMapSel=0 selects map 0");
    CHECK(m.SlavePort == 2U && m.MasterPort == 3U && m.ChannelMask == 1U,
          "Map 0 ports/mask = slave 2 / master 3 / mask 1 (DMIC0 tuple)");
    CHECK(m.Offset == 1U && m.Interval == 1U && m.Lane == 0U,
          "Map 0 offset/interval/lane = 1/1/0");
    CHECK(m.DecimatorMask == (1U << 5U), "Map 0 decimator mask = DEC5 (0x20), map-independent");
    CHECK(UkeAudioMicSlaveBankBase(m.SlavePort, 0U) == 0x0320U &&
          UkeAudioMicSlaveBankBase(m.SlavePort, 1U) == 0x0330U,
          "Map 0 slave DP2 bank bases 0x0320/0x0330");
    CHECK(UkeAudioMicMasterBankBase(m.MasterPort, 0U) == 0x1324U &&
          UkeAudioMicMasterBankBase(m.MasterPort, 1U) == 0x1364U,
          "Map 0 master port 3 bank bases 0x1324/0x1364");
    CHECK(UkeAudioMicMasterPortValue(&m) == 0x01000101U,
          "Map 0 master port value (mask<<24 | offset<<8 | interval) = 0x01000101");

    /* MicMapSel=1: vendor ADC3 tuple, same lane/offset/interval and DEC5. */
    memset(&m, 0xAA, sizeof(m));
    sel = UkeAudioSelectMicMap(UKE_AUDIO_MIC_MAP_SEL_ADC3, &m);
    CHECK(sel == 1U && m.Sel == 1U, "MicMapSel=1 selects map 1");
    CHECK(m.SlavePort == 1U && m.MasterPort == 4U && m.ChannelMask == 1U,
          "Map 1 ports/mask = slave 1 / master 4 / mask 1 (ADC3 vendor tuple)");
    CHECK(m.Offset == 1U && m.Interval == 1U && m.Lane == 0U,
          "Map 1 keeps the same UC1 offset/interval/lane 1/1/0");
    CHECK(m.DecimatorMask == (1U << 5U), "Map 1 decimator mask stays DEC5 (SWR_MIC8 unchanged)");
    CHECK(UkeAudioMicSlaveBankBase(m.SlavePort, 0U) == 0x0220U &&
          UkeAudioMicSlaveBankBase(m.SlavePort, 1U) == 0x0230U,
          "Map 1 slave DP1 bank bases 0x0220/0x0230");
    CHECK(UkeAudioMicMasterBankBase(m.MasterPort, 0U) == 0x1424U &&
          UkeAudioMicMasterBankBase(m.MasterPort, 1U) == 0x1464U,
          "Map 1 master port 4 bank bases 0x1424/0x1464");
    CHECK(UkeAudioMicMasterPortValue(&m) == 0x01000101U,
          "Map 1 master port value is 0x01000101 (same mask/offset/interval)");

    /* Cross-check the A/B discriminating offsets against the research table. */
    CHECK(UkeAudioMicMasterBankBase(3U, 1U) == 0x1364U &&
          UkeAudioMicMasterBankBase(4U, 1U) == 0x1464U &&
          UkeAudioMicSlaveBankBase(1U, 1U) == 0x0230U &&
          UkeAudioMicSlaveBankBase(2U, 1U) == 0x0330U,
          "A/B audit offsets P3/P4/SlaveP1/SlaveP2 match the research table");

    /* Unknown selectors fail closed to default map (ADC3), never to a guessed map. */
    sel = UkeAudioSelectMicMap(2U, &m);
    CHECK(sel == 1U && m.SlavePort == 1U && m.MasterPort == 4U,
          "MicMapSel=2 is rejected and falls back to the default ADC3 map");
    sel = UkeAudioSelectMicMap(0xFFFFFFFFU, &m);
    CHECK(sel == 1U && m.SlavePort == 1U && m.MasterPort == 4U,
          "MicMapSel=0xFFFFFFFF is rejected and falls back to the default ADC3 map");
    CHECK(UkeAudioSelectMicMap(UKE_AUDIO_MIC_MAP_SEL_ADC3, NULL) == 1U,
          "MicMapSel=1 is valid with a NULL out map");
    CHECK(UkeAudioMicMasterPortValue(NULL) == 0U, "Master port value with NULL map is 0");
}

static void CheckMicBiasWrites(void)
{
    UKE_AUDIO_MICB_WRITE w[2];

    CHECK(UkeAudioSelectMicBiasFix(0U) == 0U && UkeAudioSelectMicBiasFix(1U) == 1U,
          "MicBiasFix effective selector accepts only 0 and 1");
    CHECK(UkeAudioSelectMicBiasFix(2U) == 1U && UkeAudioSelectMicBiasFix(0xFFFFFFFFU) == 1U,
          "MicBiasFix unknown values fall back to default vendor");

    memset(w, 0xAA, sizeof(w));
    CHECK(UkeAudioBuildMicBiasWrites(UKE_AUDIO_MIC_BIAS_FIX_LEGACY, w) == 2U,
          "Legacy MicBiasFix builds two MICB3 writes");
    CHECK(w[0].Reg == 0x3072U && w[0].Mask == 0xE0U && w[0].Value == 0xE0U,
          "Legacy write 0 = 0x3072 noise filter 0xE0/0xE0 (unchanged from .42/.49)");
    CHECK(w[1].Reg == 0x3073U && w[1].Mask == 0x07U && w[1].Value == 0x01U,
          "Legacy write 1 = 0x3073 IBIAS mask 0x07 value 0x01 (unchanged from .42/.49)");

    memset(w, 0xAA, sizeof(w));
    CHECK(UkeAudioBuildMicBiasWrites(UKE_AUDIO_MIC_BIAS_FIX_VENDOR, w) == 2U,
          "Vendor MicBiasFix builds two MICB3 writes");
    CHECK(w[0].Reg == 0x3071U && w[0].Mask == 0xE0U && w[0].Value == 0xE0U,
          "Vendor write 0 = 0x3071 TEST_CTL_1 noise filter 0xE0/0xE0");
    CHECK(w[1].Reg == 0x3072U && w[1].Mask == 0x07U && w[1].Value == 0x01U,
          "Vendor write 1 = 0x3072 TEST_CTL_2 IBIAS_LDO_DRIVER mask 0x07 value 0x01");

    memset(w, 0xAA, sizeof(w));
    CHECK(UkeAudioBuildMicBiasWrites(9U, w) == 2U &&
          w[0].Reg == 0x3071U && w[1].Reg == 0x3072U,
          "Unknown MicBiasFix builds the default vendor writes");
    CHECK(UkeAudioBuildMicBiasWrites(UKE_AUDIO_MIC_BIAS_FIX_VENDOR, NULL) == 0U,
          "MicBiasFix builder with NULL output is safe");
}

static void CheckMicFrameSelection(void)
{
    CHECK(UkeAudioSelectMicFrame(0U) == 0U && UkeAudioSelectMicFrame(1U) == 1U,
          "MicFrameSel effective selector accepts only 0 and 1");
    CHECK(UkeAudioSelectMicFrame(2U) == 0U && UkeAudioSelectMicFrame(0xFFFFFFFFU) == 0U,
          "MicFrameSel unknown values fall back to the default frame");
    CHECK(UkeAudioSelectMicHCtrl(0U) == 0U && UkeAudioSelectMicHCtrl(1U) == 1U,
          "MicHCtrlSel effective selector accepts only 0 and 1");
    CHECK(UkeAudioSelectMicHCtrl(2U) == 0U && UkeAudioSelectMicHCtrl(0xFFFFFFFFU) == 0U,
          "MicHCtrlSel unknown values fall back to the legacy write");
}

typedef struct _TEST_SNAP_EXPECT {
    const wchar_t *Suffix;
    UINT16 Reg;
    UINT8 Source;
} TEST_SNAP_EXPECT;

/* Exact P0/P1/P3 full audit order: codec bank/SCP, DP1 slave, SWR master,
 * LPASS TX macro.  Any added, missing, reordered or re-sourced register
 * fails the per-phase comparison. */
static const TEST_SNAP_EXPECT g_FullAuditExpect[] = {
    { L"3001", 0x3001U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3025", 0x3025U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3071", 0x3071U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3072", 0x3072U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3073", 0x3073U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"308F", 0x308FU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3128", 0x3128U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3140", 0x3140U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3141", 0x3141U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"31DF", 0x31DFU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"31E1", 0x31E1U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"345B", 0x345BU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3010", 0x3010U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3011", 0x3011U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3405", 0x3405U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3408", 0x3408U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3409", 0x3409U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3411", 0x3411U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3417", 0x3417U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"3457", 0x3457U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0202", 0x0202U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0203", 0x0203U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0220", 0x0220U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0222", 0x0222U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0224", 0x0224U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0226", 0x0226U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0228", 0x0228U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0230", 0x0230U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0231", 0x0231U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0232", 0x0232U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0233", 0x0233U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0234", 0x0234U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0235", 0x0235U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0238", 0x0238U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"02D4", 0x02D4U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"02D5", 0x02D5U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0040", 0x0040U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0041", 0x0041U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"0044", 0x0044U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"101C", 0x101CU, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"105C", 0x105CU, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"104C", 0x104CU, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1090", 0x1090U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"5000", 0x5000U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"5060", 0x5060U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"5064", 0x5064U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1424", 0x1424U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1464", 0x1464U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1428", 0x1428U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1468", 0x1468U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1434", 0x1434U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1474", 0x1474U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1438", 0x1438U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1478", 0x1478U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"143C", 0x143CU, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"147C", 0x147CU, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"1354", 0x1354U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"0128", 0x0128U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"012C", 0x012CU, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0680", 0x0680U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0684", 0x0684U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"068C", 0x068CU, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0698", 0x0698U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0000", 0x0000U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0004", 0x0004U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0008", 0x0008U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"0090", 0x0090U, UKE_AUDIO_SNAP_SRC_TXMACRO }
};

static void CheckSnapFullAuditPhase(UINT32 phase, const wchar_t *prefix)
{
    const UKE_AUDIO_SNAP_REG *regs;
    const UINT32 expected = (UINT32)(sizeof(g_FullAuditExpect) / sizeof(g_FullAuditExpect[0]));
    UINT32 count = 0U, i;
    int prefixOk = 1;

    regs = UkeAudioSnapPhaseRegs(phase, &count);
    CHECK(regs != NULL && count == expected,
          "P0/P1/P3 full audit exports the complete 67-register set");
    if (regs == NULL) {
        return;
    }
    for (i = 0U; i < count; ++i) {
        if (wcsncmp(regs[i].Name, prefix, 7U) != 0) {
            prefixOk = 0;
        }
    }
    CHECK(prefixOk, "full audit export names use Snap<phase>_<reg>");
    for (i = 0U; i < expected && i < count; ++i) {
        CHECK(wcscmp(regs[i].Name + 7, g_FullAuditExpect[i].Suffix) == 0 &&
              regs[i].Reg == g_FullAuditExpect[i].Reg &&
              regs[i].Source == g_FullAuditExpect[i].Source,
              "full audit register order/address/source matches the required set");
    }
}

static void CheckMicSnapshotTables(void)
{
    static const struct {
        const wchar_t *Name;
        UINT16 Reg;
        UINT8 Source;
    } p2[] = {
        { L"SnapP2_308F", 0x308FU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_31DF", 0x31DFU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_31E1", 0x31E1U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_0230", 0x0230U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_0330", 0x0330U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_1464", 0x1464U, UKE_AUDIO_SNAP_SRC_MASTER },
        { L"SnapP2_1364", 0x1364U, UKE_AUDIO_SNAP_SRC_MASTER },
        { L"SnapP2_5064", 0x5064U, UKE_AUDIO_SNAP_SRC_MASTER },
        { L"SnapP2_0680", 0x0680U, UKE_AUDIO_SNAP_SRC_TXMACRO },
        { L"SnapP2_3022", 0x3022U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_306B", 0x306BU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_306C", 0x306CU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_345A", 0x345AU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_3010", 0x3010U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_3128", 0x3128U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_3481", 0x3481U, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_34AB", 0x34ABU, UKE_AUDIO_SNAP_SRC_CODEC },
        { L"SnapP2_0684", 0x0684U, UKE_AUDIO_SNAP_SRC_TXMACRO },
        { L"SnapP2_VAD0", 0x00D0U, UKE_AUDIO_SNAP_SRC_VAMACRO },
        { L"SnapP2_VAD4", 0x00D4U, UKE_AUDIO_SNAP_SRC_VAMACRO },
        { L"SnapP2_VAD8", 0x00D8U, UKE_AUDIO_SNAP_SRC_VAMACRO }
    };
    const UKE_AUDIO_SNAP_REG *regs;
    UINT32 count = 0U, i;

    CHECK(UKE_AUDIO_MIC_SNAP_DEFAULT == UKE_AUDIO_MIC_SNAP_OFF &&
          UKE_AUDIO_MIC_TXFE_INIT_DEFAULT == UKE_AUDIO_MIC_TXFE_INIT_OFF,
          "MicSnapEn and MicTxfeInit both default to 0");
    CHECK(UkeAudioSelectMicSnap(0U) == 0U && UkeAudioSelectMicSnap(1U) == 1U,
          "MicSnapEn effective selector accepts only 0 and 1");
    CHECK(UkeAudioSelectMicSnap(2U) == 0U && UkeAudioSelectMicSnap(0xFFFFFFFFU) == 0U,
          "MicSnapEn unknown values fall back to the default-off path");

    CheckSnapFullAuditPhase(UKE_AUDIO_SNAP_PHASE_P0, L"SnapP0_");
    CheckSnapFullAuditPhase(UKE_AUDIO_SNAP_PHASE_P1, L"SnapP1_");
    CheckSnapFullAuditPhase(UKE_AUDIO_SNAP_PHASE_P3, L"SnapP3_");

    regs = UkeAudioSnapPhaseRegs(UKE_AUDIO_SNAP_PHASE_P2, &count);
    CHECK(regs != NULL && count == (UINT32)(sizeof(p2) / sizeof(p2[0])),
          "P2 live capture snapshot exports all 22 live diagnostic registers");
    if (regs != NULL) {
        for (i = 0U; i < count && i < (UINT32)(sizeof(p2) / sizeof(p2[0])); ++i) {
            CHECK(wcscmp(regs[i].Name, p2[i].Name) == 0 &&
                  regs[i].Reg == p2[i].Reg &&
                  regs[i].Source == p2[i].Source,
                  "P2 export order/name/address/source is the required live set");
        }
    }
    count = 0xFFFFU;
    CHECK(UkeAudioSnapPhaseRegs(99U, &count) == NULL && count == 0U,
          "Unknown snapshot phase exports no registers");
    CHECK(UkeAudioSnapPhaseRegs(UKE_AUDIO_SNAP_PHASE_P0, NULL) != NULL,
          "Snapshot phase query with NULL count is safe");
}

static void CheckMicSnapshotPacking(void)
{
    UKE_AUDIO_SNAP_PACK pack;
    const UINT32 values[3] = { 0x00000012U, 0x00000034U, UKE_AUDIO_SNAP_READ_FAILED };
    UINT32 rc, i;
    int allFailed = 1;

    rc = UkeAudioPackSnap(&pack, UKE_AUDIO_SNAP_PHASE_P2, 7U, 123456U, 42U, 1U, values, 3U);
    CHECK(rc == 3U && pack.Phase == UKE_AUDIO_SNAP_PHASE_P2 && pack.Seq == 7U &&
          pack.Ms == 123456U && pack.CapBuffers == 42U && pack.CapRunning == 1U && pack.Count == 3U,
          "Snapshot pack carries phase/seq/ms/capture metadata");
    CHECK(pack.Values[0] == 0x00000012U && pack.Values[1] == 0x00000034U &&
          pack.Values[2] == UKE_AUDIO_SNAP_READ_FAILED,
          "Snapshot pack preserves 8-bit reads and the 0xFFFFFFFF failure sentinel");

    rc = UkeAudioPackSnap(&pack, UKE_AUDIO_SNAP_PHASE_P0, 1U, 2U, 3U, 4U, NULL, 5U);
    for (i = 0U; i < rc; ++i) {
        if (pack.Values[i] != UKE_AUDIO_SNAP_READ_FAILED) {
            allFailed = 0;
        }
    }
    CHECK(rc == 5U && pack.Count == 5U && allFailed,
          "Snapshot pack with no read values exports 0xFFFFFFFF for every slot");

    rc = UkeAudioPackSnap(&pack, UKE_AUDIO_SNAP_PHASE_P3, 0U, 0U, 0U, 0U, NULL,
                          UKE_AUDIO_SNAP_MAX_REGS + 10U);
    CHECK(rc == UKE_AUDIO_SNAP_MAX_REGS && pack.Count == UKE_AUDIO_SNAP_MAX_REGS,
          "Snapshot pack clamps to the maximum register count");
    CHECK(UkeAudioPackSnap(NULL, UKE_AUDIO_SNAP_PHASE_P0, 0U, 0U, 0U, 0U, values, 3U) == 0U,
          "Snapshot pack with NULL output is safe");

    CHECK(UkeAudioSnapValue(0U, 0x00000042U) == UKE_AUDIO_SNAP_READ_FAILED,
          "Failed register read exports 0xFFFFFFFF, never the stale raw value");
    CHECK(UkeAudioSnapValue(1U, 0x00000042U) == 0x00000042U,
          "Successful 8-bit codec read exports its value");
    CHECK(UkeAudioSnapValue(1U, 0x0307E008U) == 0x0307E008U,
          "Successful 32-bit master/TX-macro read keeps all 32 bits");
}

static void CheckMicTxfeWrites(void)
{
    UKE_AUDIO_MICB_WRITE w[4];

    CHECK(UkeAudioSelectMicTxfeInit(0U) == 0U && UkeAudioSelectMicTxfeInit(1U) == 1U,
          "MicTxfeInit effective selector accepts only 0 and 1");
    CHECK(UkeAudioSelectMicTxfeInit(2U) == 0U && UkeAudioSelectMicTxfeInit(0xFFFFFFFFU) == 0U,
          "MicTxfeInit unknown values fall back to the default-off path");

    memset(w, 0xAA, sizeof(w));
    CHECK(UkeAudioBuildMicTxfeWrites(0U, w) == 0U &&
          w[0].Reg == 0xAAAAU && w[0].Mask == 0xAAU && w[0].Value == 0xAAU,
          "MicTxfeInit=0 emits no TXFE writes, so the .52 register sequence is unchanged");
    CHECK(UkeAudioBuildMicTxfeWrites(2U, w) == 0U &&
          UkeAudioBuildMicTxfeWrites(0xFFFFFFFFU, w) == 0U,
          "Unknown MicTxfeInit values emit no TXFE writes");
    CHECK(UkeAudioBuildMicTxfeWrites(1U, NULL) == 0U,
          "MicTxfeInit builder with NULL output is safe");

    memset(w, 0xAA, sizeof(w));
    CHECK(UkeAudioBuildMicTxfeWrites(1U, w) == 4U,
          "MicTxfeInit=1 emits four installed-module TXFE read-modify-write updates");
    CHECK(w[0].Reg == 0x31E1U && w[0].Mask == 0xF0U && w[0].Value == 0x10U,
          "TXFE write 0 = 0x31E1 mask 0xF0 value 0x10");
    CHECK(w[1].Reg == 0x31E1U && w[1].Mask == 0x0FU && w[1].Value == 0x04U,
          "TXFE write 1 = 0x31E1 mask 0x0F value 0x04");
    CHECK(w[2].Reg == 0x31DFU && w[2].Mask == 0x1FU && w[2].Value == 0x08U,
          "TXFE write 2 = 0x31DF mask 0x1F value 0x08");
    CHECK(w[3].Reg == 0x308FU && w[3].Mask == 0x01U && w[3].Value == 0x00U,
          "TXFE write 3 = 0x308F mask 0x01 value 0x00");

    CHECK(UkeAudioRmwValue(0xFFU, 0xF0U, 0x10U) == 0x1FU,
          "TXFE RMW 0x31E1 mask 0xF0 value 0x10 turns 0xFF into 0x1F");
    CHECK(UkeAudioRmwValue(0x1FU, 0x0FU, 0x04U) == 0x14U,
          "TXFE RMW 0x31E1 mask 0x0F value 0x04 turns 0x1F into 0x14");
    CHECK(UkeAudioRmwValue(0xFFU, 0x1FU, 0x08U) == 0xE8U,
          "TXFE RMW 0x31DF mask 0x1F value 0x08 turns 0xFF into 0xE8");
    CHECK(UkeAudioRmwValue(0xFFU, 0x01U, 0x00U) == 0xFEU,
          "TXFE RMW 0x308F mask 0x01 value 0x00 turns 0xFF into 0xFE");
}

static void CheckMicInputSelection(void)
{
    UKE_AUDIO_MICB_WRITE adc = UkeAudioAdc3EnableWrite(0U);
    CHECK(adc.Reg == 0x3010U && adc.Mask == 0x80U && adc.Value == 0x00U,
          "OS4 ADC3 write clears bit 7 and preserves gain/PWR_LEVEL");
    adc = UkeAudioAdc3EnableWrite(6U);
    CHECK(adc.Reg == 0x3010U && adc.Mask == 0x9FU && adc.Value == 0x06U,
          "OS4 board ADC3 +6 dB write clears bit 7 and sets gain=6");
    CHECK(UkeAudioRmwValue(0x20U, adc.Mask, adc.Value) == 0x26U,
          "OS4 ADC3 reset 0x20 becomes 0x26 (bit 7 clear, PWR_LEVEL preserved)");
    CHECK(UkeAudioRmwValue(0xA6U, adc.Mask, adc.Value) == 0x26U,
          "OS4 ADC3 clears stale bit 7 from 0xA6 back to 0x26");
    adc = UkeAudioAdc3EnableWrite(12U);
    CHECK(adc.Reg == 0x3010U && adc.Mask == 0x9FU && adc.Value == 0x0CU,
          "OS4 unprocessed/ASR ADC3 +12 dB write clears bit 7 and sets gain=12");
    adc = UkeAudioAdc3EnableWrite(20U);
    CHECK(adc.Reg == 0x3010U && adc.Mask == 0x9FU && adc.Value == 0x14U,
          "WCD9395 max ADC3 +20 dB write clears bit 7 and sets gain=20");
    adc = UkeAudioAdc3EnableWrite(21U);
    CHECK(adc.Mask == 0x80U && adc.Value == 0x00U,
          "out-of-range ADC3 gain (21 dB) fails closed");
    adc = UkeAudioAdc3EnableWrite(0xFFFFFFFFU);
    CHECK(adc.Mask == 0x80U && adc.Value == 0x00U,
          "invalid ADC3 gain clears bit 7 and retains existing gain");
    UKE_AUDIO_MICB_WRITE w[4];
    CHECK(UkeAudioSelectMicInput(0U) == 0U, "MicInputSel 0 keeps AMIC3");
    CHECK(UkeAudioSelectMicInput(1U) == 1U, "MicInputSel 1 selects AMIC1");
    CHECK(UkeAudioSelectMicInput(2U) == 0U, "unknown MicInputSel falls back to AMIC3");
    CHECK(UkeAudioBuildMicInputWrites(0U, w) == 0U, "AMIC3 adds no input writes");
    CHECK(UkeAudioBuildMicInputWrites(1U, w) == 4U, "AMIC1 emits four input writes");
    CHECK(w[0].Reg == 0x3128U && w[0].Mask == 0x07U && w[0].Value == 0x01U,
          "AMIC1 selects CH3_AMIC1 in 0x3128");
    CHECK(w[1].Reg == 0x3022U && w[1].Mask == 0xFFU && w[1].Value == 0x63U,
          "AMIC1 enables MICBIAS1 at 2.75 V in 0x3022");
    CHECK(w[2].Reg == 0x306BU && w[2].Mask == 0xE0U && w[2].Value == 0xE0U,
          "AMIC1 sets 0x306B filter field");
    CHECK(w[3].Reg == 0x306CU && w[3].Mask == 0x07U && w[3].Value == 0x01U,
          "AMIC1 sets 0x306C driver field");
    CHECK(UkeAudioBuildMicInputWrites(1U, NULL) == 0U, "AMIC1 builder tolerates NULL");
}

typedef struct {
    UINT8 Mem[0x500];
    UINT16 Writes[24];
    UINT32 WriteCount, IoCount, FailAt;
    UINT16 BrokenAfterFailure;
} MIC_BIAS_BUS;

static int BiasRead(void *context, UINT16 reg, UINT8 *out)
{
    MIC_BIAS_BUS *bus = (MIC_BIAS_BUS *)context;
    ++bus->IoCount;
    if (bus->IoCount == bus->FailAt ||
        (bus->IoCount > bus->FailAt && reg == bus->BrokenAfterFailure))
        return 0;
    *out = bus->Mem[reg - 0x3000U];
    return 1;
}

static int BiasWrite(void *context, UINT16 reg, UINT8 value)
{
    MIC_BIAS_BUS *bus = (MIC_BIAS_BUS *)context;
    ++bus->IoCount;
    bus->Writes[bus->WriteCount++] = reg;
    bus->Mem[reg - 0x3000U] = value;
    /* This models a serviced write whose completion was lost. */
    return bus->IoCount != bus->FailAt;
}

static void CheckMicBiasFirstEnable(void)
{
    static const UINT16 expected[2][7] = {
        {0x3128,0x306B,0x3409,0x3408,0x3417,0x306C,0x3022},
        {0x3128,0x3022,0x306B,0x306C,0x3408,0x3417,0x3409}
    };
    MIC_BIAS_BUS bus;
    UINT8 initial[sizeof(bus.Mem)], factoryFinal[sizeof(bus.Mem)];
    UKE_MIC_BIAS_RESULT result;
    UINT32 order, fault;
    memset(initial, 0x02, sizeof(initial));
    for (order = 1U; order <= 2U; ++order) {
        for (fault = 0U; fault <= 22U; ++fault) {
            memset(&bus, 0, sizeof(bus));
            memcpy(bus.Mem, initial, sizeof(initial));
            bus.FailAt = fault;
            if (fault == 0U) {
                CHECK(UkeAudioEnableMicBias1(order, &bus, BiasRead, BiasWrite, &result),
                      "production transaction completes on confirmed writes");
                CHECK(bus.IoCount == 22U && bus.WriteCount == 7U &&
                      memcmp(bus.Writes, expected[order-1U], sizeof(expected[0])) == 0,
                      "real callbacks execute exactly seven same-value writes in the selected order");
                CHECK(bus.Mem[0x22] == 0x63 && bus.Mem[0x409] == 0xF2 && bus.Mem[0x408] == 0x1A &&
                      bus.Mem[0x417] == 0x03 && bus.Mem[0x6C] == 1U, "bias, clock and trim fields preserve outside bits");
                if (order == 1U) memcpy(factoryFinal, bus.Mem, sizeof(factoryFinal));
                else CHECK(memcmp(bus.Mem, factoryFinal, sizeof(factoryFinal)) == 0, "both arms have identical final state");
            } else {
                CHECK(!UkeAudioEnableMicBias1(order, &bus, BiasRead, BiasWrite, &result) &&
                      result.FailedReg != 0U && result.RollbackPending == 0U,
                      "every single IO fault is reported and rolled back");
                CHECK(memcmp(bus.Mem, initial, sizeof(initial)) == 0, "fault restores exact original state");
            }
        }
    }
    memset(&bus, 0, sizeof(bus));
    bus.Mem[0x22] = 0x63U;
    CHECK(!UkeAudioEnableMicBias1(1, &bus, BiasRead, BiasWrite, &result) &&
          result.AlreadyPowered && bus.WriteCount == 0U, "pre-existing MICBIAS1 ownership causes no writes");
    memset(&bus, 0, sizeof(bus));
    bus.FailAt = 22U; bus.BrokenAfterFailure = 0x3022U;
    CHECK(!UkeAudioEnableMicBias1(1, &bus, BiasRead, BiasWrite, &result) &&
          result.RollbackPending == 0x7FU && bus.Mem[0x409] == 0xF0U && bus.WriteCount == 7U,
          "unconfirmed bias-off preserves clocks and reports all outstanding fields");
    memset(&bus, 0, sizeof(bus));
    bus.FailAt = 22U; bus.BrokenAfterFailure = 0x3408U;
    CHECK(!UkeAudioEnableMicBias1(1, &bus, BiasRead, BiasWrite, &result) &&
          result.RollbackPending == (1U << 3U) && bus.Mem[0x22] == 0 && bus.Mem[0x409] == 0,
          "isolated rollback failure is preserved while independent fields recover");
}

static void CheckTx5PathCfg0(void)
{
    CHECK(UkeAudioTx5PathCfg0Value(0x10U) == 0x32U,
          "TX5_TX_PATH_CFG0 preserves reset bit 4 (0x10 -> 0x32)");
    CHECK(UkeAudioTx5PathCfg0Value(0x22U) == 0x32U,
          "TX5_TX_PATH_CFG0 restores bit 4 if previously cleared to raw 0x22");
    CHECK(UkeAudioTx5PathCfg0Value(0x00U) == 0x32U,
          "TX5_TX_PATH_CFG0 sets 0x32 from zero");
    CHECK(UkeAudioTx5PathCfg0Value(0x80U) == 0x32U,
          "TX5_TX_PATH_CFG0 clears DMIC bit 7 and preserves bit 4 -> 0x32");
    CHECK(UkeAudioTx5PathCfg0Value(0xFFU) == 0x32U,
          "TX5_TX_PATH_CFG0 masks low byte cleanly to 0x32");
    CHECK(UkeAudioTx5PathCfg0Value(0x32U) == 0x32U,
          "TX5_TX_PATH_CFG0 is idempotent on 0x32");

    /* .61 MicHpfBypass knob: default=0 -> 0x32 (HPF ON), 1 -> 0x22 (HPF bypassed, bit 4 clear) */
    CHECK(UKE_AUDIO_MIC_HPF_BYPASS_DEFAULT == 0U,
          "MicHpfBypass defaults to 0 (HPF enabled)");
    CHECK(UkeAudioSelectMicHpfBypass(0U) == 0U && UkeAudioSelectMicHpfBypass(1U) == 1U &&
          UkeAudioSelectMicHpfBypass(2U) == 0U && UkeAudioSelectMicHpfBypass(0xFFFFFFFFU) == 0U,
          "MicHpfBypass selector accepts only 0 and 1, failing closed to 0");
    CHECK(UkeAudioTx5PathCfg0ValueEx(0x10U, 0U) == 0x32U &&
          UkeAudioTx5PathCfg0ValueEx(0x32U, 0U) == 0x32U,
          "MicHpfBypass=0 keeps TX5_TX_PATH_CFG0 bit 4 set (0x32)");
    CHECK(UkeAudioTx5PathCfg0ValueEx(0x10U, 1U) == 0x22U &&
          UkeAudioTx5PathCfg0ValueEx(0x32U, 1U) == 0x22U &&
          UkeAudioTx5PathCfg0ValueEx(0xFFU, 1U) == 0x22U,
          "MicHpfBypass=1 clears TX5_TX_PATH_CFG0 bit 4 (0x22) for Half-2 bisect");
    CHECK(UkeAudioTx5PathCfg0ValueEx(0x10U, 2U) == 0x32U,
          "Invalid MicHpfBypass fails closed to HPF enabled (0x32)");
}

static void CheckMic61Os4Fixes(void)
{
    UINT32 clkCount = 0U, i, sawVaClk = 0U, sawTxClk = 0U;
    const UKE_AUDIO_PRM_CLOCK *clks;
    UKE_AUDIO_MICB_WRITE txd2[3];
    UKE_AUDIO_MMIO_RMW txMacro[3];
    UINT32 sawSpurious08 = 0U, sawSpurious90 = 0U;
    UINT8 r3409, r3411;

    /* Fix #1: VA_MACRO + 0x00D0 / 0x00D4 / 0x00D8 RMW (mask 0xEE -> 0xCC DIV1) */
    CHECK(UKE_AUDIO_VA_SWR_MIC_CTL0_OFF == 0x00D0U &&
          UKE_AUDIO_VA_SWR_MIC_CTL1_OFF == 0x00D4U &&
          UKE_AUDIO_VA_SWR_MIC_CTL2_OFF == 0x00D8U,
          "VA_MACRO SWR_MIC_CTL0..2 offsets are 0x00D0, 0x00D4, 0x00D8");
    CHECK(UkeAudioVaSwrMicCtlValue(0xEEU) == 0xCCU,
          "VA_MACRO SWR_MIC_CTL RMW switches reset 0xEE -> 0xCC (DIV1)");
    CHECK(UkeAudioVaSwrMicCtlValue(0x00U) == 0xCCU &&
          UkeAudioVaSwrMicCtlValue(0xCCU) == 0xCCU,
          "VA_MACRO SWR_MIC_CTL RMW sets 0xCC from 0x00 and is idempotent on 0xCC");
    CHECK(UkeAudioVaSwrMicCtlValue(0x11U) == 0xDDU &&
          UkeAudioVaSwrMicCtlValue(0xFFU) == 0xDDU,
          "VA_MACRO SWR_MIC_CTL RMW preserves bits outside mask 0xEE");

    /* Fix #2: Mutual exclusion of VA_CORE_CLK (0x307) vs TX_CORE_CLK (0x30C) */
    clks = UkeAudioGetPrmCoreClocks(&clkCount);
    CHECK(clks != NULL && clkCount == 1U,
          "PRM core clock table requests exactly one core clock");
    CHECK(UkeAudioGetPrmCoreClocks(NULL) == clks,
          "UkeAudioGetPrmCoreClocks tolerates NULL outCount");
    for (i = 0U; i < clkCount; ++i) {
        if (clks[i].ClockId == UKE_AR_CLK_VA_CORE_MCLK) {
            sawVaClk = 1U;
        }
        if (clks[i].ClockId == UKE_AR_CLK_TX_CORE_MCLK && clks[i].Hz == 19200000U) {
            sawTxClk = 1U;
        }
    }
    CHECK(sawTxClk == 1U && sawVaClk == 0U,
          "PRM requests ONLY TX_CORE_CLK (0x30C @ 19.2 MHz) and NEVER VA_CORE_CLK (0x307) with it");

    /* Fix #3: 0x3010 bit 7 clear (0x26) + 0x3411=0x05 precedes 0x3409 bit 6 rising edge */
    {
        UKE_AUDIO_MICB_WRITE adc6 = UkeAudioAdc3EnableWrite(6U);
        CHECK(adc6.Reg == 0x3010U && (adc6.Value & 0x80U) == 0U &&
              UkeAudioRmwValue(0x20U, adc6.Mask, adc6.Value) == 0x26U,
              "WCD939X_ANA_TX_CH3 (0x3010) programs 0x26 with bit 7 clear");
    }
    memset(txd2, 0xAA, sizeof(txd2));
    CHECK(UkeAudioBuildTxd2EnableWrites(NULL) == 0U,
          "UkeAudioBuildTxd2EnableWrites tolerates NULL output");
    CHECK(UkeAudioBuildTxd2EnableWrites(txd2) == 3U,
          "TXD2 enable emits exact 3-step OS4 clock-edge sequence");
    CHECK(txd2[0].Reg == 0x3409U && txd2[0].Mask == 0x40U && txd2[0].Value == 0x00U,
          "TXD2 step 0 clears 0x3409 bit 6 (TXD2_CLK_EN=0) first");
    CHECK(txd2[1].Reg == 0x3411U && txd2[1].Mask == 0x0FU && txd2[1].Value == 0x05U,
          "TXD2 step 1 writes 0x3411=0x05 (ADC_LP) before clock rises");
    CHECK(txd2[2].Reg == 0x3409U && txd2[2].Mask == 0x40U && txd2[2].Value == 0x40U,
          "TXD2 step 2 raises 0x3409 bit 6 (TXD2_CLK_EN 0 -> 1)");
    r3409 = 0xF0U;
    r3411 = 0x00U;
    r3409 = (UINT8)UkeAudioRmwValue(r3409, txd2[0].Mask, txd2[0].Value);
    CHECK(r3409 == 0xB0U, "TXD2 step 0 drops bit 6 while preserving bits 7,5,4 (0xF0 -> 0xB0)");
    r3411 = (UINT8)UkeAudioRmwValue(r3411, txd2[1].Mask, txd2[1].Value);
    CHECK(r3411 == 0x05U && (r3409 & 0x40U) == 0U,
          "TXD2 mode 0x3411=0x05 is latched while 0x3409 bit 6 is LOW");
    r3409 = (UINT8)UkeAudioRmwValue(r3409, txd2[2].Mask, txd2[2].Value);
    CHECK(r3409 == 0xF0U, "TXD2 step 2 raises bit 6 cleanly back to 0xF0 after 0x3411=0x05");

    /* Fix #4: TX_MACRO init writes only +0x0000, +0x0004, +0x042C (no spurious +0x0008 / +0x0090) */
    memset(txMacro, 0xAA, sizeof(txMacro));
    CHECK(UkeAudioBuildTxMacroInitWrites(NULL) == 0U,
          "UkeAudioBuildTxMacroInitWrites tolerates NULL output");
    CHECK(UkeAudioBuildTxMacroInitWrites(txMacro) == 3U,
          "TX_MACRO init emits exactly 3 OS4 register updates");
    CHECK(txMacro[0].Offset == 0x0000U && txMacro[0].Mask == 1U && txMacro[0].Value == 1U &&
          txMacro[1].Offset == 0x0004U && txMacro[1].Mask == 1U && txMacro[1].Value == 1U &&
          txMacro[2].Offset == 0x042CU && txMacro[2].Mask == 0x7FU && txMacro[2].Value == 0x0AU,
          "TX_MACRO init writes only +0x0000|=1, +0x0004|=1, and +0x042C=0x0A");
    for (i = 0U; i < 3U; ++i) {
        if (txMacro[i].Offset == 0x0008U) sawSpurious08 = 1U;
        if (txMacro[i].Offset == 0x0090U) sawSpurious90 = 1U;
    }
    CHECK(sawSpurious08 == 0U && sawSpurious90 == 0U,
          "TX_MACRO init never emits spurious +0x0008 or +0x0090 writes");
}

static void CheckDynamicSelectorRefresh(void)
{
    UKE_AUDIO_MIC_SELECTORS_RAW raw;
    UKE_AUDIO_MIC_SELECTORS cur, next;
    UINT32 reinit = 0xDEADBEEFU;

    /* Baseline defaults */
    memset(&raw, 0, sizeof(raw));
    memset(&cur, 0xAA, sizeof(cur));
    UkeAudioResolveMicSelectors(&raw, &cur);
    CHECK(cur.MicMapSel == 0U && cur.MicMapRejected == 0U &&
          cur.MicBiasFix == 0U && cur.MicBiasFixRejected == 0U &&
          cur.MicFrameSel == 0U && cur.MicFrameRejected == 0U &&
          cur.MicSwrFrameEffective == UKE_AUDIO_MIC_SWR_FRAME_CFG &&
          cur.MicHCtrlSel == 0U && cur.MicHCtrlRejected == 0U &&
          cur.MicSnapEn == 0U && cur.MicSnapRejected == 0U &&
          cur.MicTxfeInit == 0U && cur.MicTxfeInitRejected == 0U &&
          cur.MicInputSel == 0U && cur.MicInputSelRejected == 0U &&
          cur.MicBias1Order == 0U && cur.MicBias1OrderRejected == 0U &&
          cur.MicHpfBypass == 0U && cur.MicHpfBypassRejected == 0U,
          "Default selectors resolve cleanly with zero rejections");

    /* Blocked when CapGraphOpen == 1 */
    raw.MicFrameSel = 1U;
    raw.MicSnapEn = 1U;
    CHECK(UkeAudioRefreshMicSelectors(1U, &cur, &raw, &next, &reinit) == 0U,
          "Dynamic selector refresh is blocked while CapGraphOpen != 0");
    CHECK(reinit == 0U && next.MicFrameSel == 0U && next.MicSnapEn == 0U,
          "Blocked refresh leaves current selectors and reinit flag untouched");

    /* Unchanged selectors on fresh capture open -> refreshed, no codec reinit */
    raw.MicFrameSel = 0U;
    raw.MicSnapEn = 0U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 0U,
          "Unchanged selectors on CapGraphOpen == 0 do not trigger spurious codec reinit");

    /* Dynamic MicFrameSel 0 -> 1 */
    raw.MicFrameSel = 1U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U,
          "MicFrameSel 0 -> 1 refreshes and requests codec reinit");
    CHECK(next.MicFrameSel == 1U && next.MicFrameRejected == 0U &&
          next.MicSwrFrameEffective == UKE_AUDIO_MIC_SWR_FRAME_CFG_VENDOR,
          "MicFrameSel=1 updates effective frame config to vendor 0x00170008");
    cur = next;

    /* Dynamic MicInputSel=1 + MicBias1Order=1 -> then A/B switch to MicBias1Order=2 */
    raw.MicInputSel = 1U;
    raw.MicBias1Order = 1U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U,
          "Enabling AMIC1 + MicBias1Order=1 refreshes and requests codec reinit");
    CHECK(next.MicInputSel == 1U && next.MicBias1Order == 1U && next.MicBias1OrderRejected == 0U,
          "MicBias1Order=1 accepted when AMIC1 is selected");
    cur = next;

    raw.MicBias1Order = 2U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U,
          "Dynamic MicBias1Order 1 -> 2 refreshes and requests codec reinit");
    CHECK(next.MicBias1Order == 2U && next.MicBias1OrderRequested == 2U && next.MicBias1OrderRejected == 0U,
          "MicBias1Order=2 accepted when AMIC1 is selected");
    cur = next;

    /* Dynamic MicSnapEn 0 -> 1 triggers reinit (so P0/P1 capture), 1 -> 0 does not */
    raw.MicSnapEn = 1U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U &&
          next.MicSnapEn == 1U && next.MicSnapRejected == 0U,
          "Dynamic MicSnapEn 0 -> 1 refreshes and triggers codec reinit for full P0/P1 capture");
    cur = next;

    raw.MicSnapEn = 0U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 0U &&
          next.MicSnapEn == 0U && next.MicSnapRejected == 0U,
          "Dynamic MicSnapEn 1 -> 0 refreshes without codec reinit");
    cur = next;

    /* MicAdc3Gain invalid change (0 -> 99) keeps identical write -> no reinit; valid (0 -> 6) -> reinit */
    raw.MicAdc3Gain = 99U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 0U,
          "Invalid MicAdc3Gain retains identical ADC3 write and skips reinit");
    raw.MicAdc3Gain = 6U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U,
          "Valid MicAdc3Gain=6 changes ADC3 write and requests codec reinit");
    cur = next;

    /* Dynamic MicHpfBypass 0 -> 1 triggers codec reinit, invalid 2 fails closed to 0 */
    raw.MicHpfBypass = 1U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U &&
          next.MicHpfBypass == 1U && next.MicHpfBypassRejected == 0U,
          "Dynamic MicHpfBypass 0 -> 1 refreshes and requests codec reinit");
    cur = next;

    /* Fail-closed rejection of invalid values across all selectors */
    raw.MicMapSel = 9U;
    raw.MicBiasFix = 5U;
    raw.MicFrameSel = 7U;
    raw.MicHCtrlSel = 4U;
    raw.MicSnapEn = 2U;
    raw.MicTxfeInit = 3U;
    raw.MicInputSel = 8U;
    raw.MicBias1Order = 3U;
    raw.MicHpfBypass = 2U;
    CHECK(UkeAudioRefreshMicSelectors(0U, &cur, &raw, &next, &reinit) == 1U && reinit == 1U,
          "Invalid selector values fail closed and request reinit back to safe defaults");
    CHECK(next.MicHpfBypass == 0U && next.MicHpfBypassRejected == 1U && next.MicHpfBypassRequested == 2U,
          "Invalid MicHpfBypass=2 fails closed to 0 with rejection flag");
    CHECK(next.MicMapSel == 1U && next.MicMapRejected == 1U && next.MicMapSelRequested == 9U,
          "Invalid MicMapSel fails closed to default 1 with rejection flag");
    CHECK(next.MicBiasFix == 1U && next.MicBiasFixRejected == 1U && next.MicBiasFixRequested == 5U,
          "Invalid MicBiasFix fails closed to default 1 with rejection flag");
    CHECK(next.MicFrameSel == 0U && next.MicFrameRejected == 1U &&
          next.MicSwrFrameEffective == UKE_AUDIO_MIC_SWR_FRAME_CFG,
          "Invalid MicFrameSel fails closed to default 50x16 frame shape");
    CHECK(next.MicHCtrlSel == 0U && next.MicHCtrlRejected == 1U,
          "Invalid MicHCtrlSel fails closed to legacy");
    CHECK(next.MicSnapEn == 0U && next.MicSnapRejected == 1U,
          "Invalid MicSnapEn fails closed to 0");
    CHECK(next.MicTxfeInit == 0U && next.MicTxfeInitRejected == 1U,
          "Invalid MicTxfeInit fails closed to 0");
    CHECK(next.MicInputSel == 0U && next.MicInputSelRejected == 1U,
          "Invalid MicInputSel fails closed to AMIC3");
    CHECK(next.MicBias1Order == 0U && next.MicBias1OrderRejected == 1U && next.MicBias1OrderRequested == 3U,
          "Invalid MicBias1Order=3 fails closed to 0 with rejection flag");

    /* MicBias1Order=1 or 2 rejected when MicInputSel == AMIC3 (0) */
    memset(&raw, 0, sizeof(raw));
    raw.MicInputSel = 0U;
    raw.MicBias1Order = 1U;
    UkeAudioResolveMicSelectors(&raw, &next);
    CHECK(next.MicBias1Order == 0U && next.MicBias1OrderRejected == 1U,
          "MicBias1Order=1 rejected fail-closed when MicInputSel != AMIC1");
    raw.MicBias1Order = 2U;
    UkeAudioResolveMicSelectors(&raw, &next);
    CHECK(next.MicBias1Order == 0U && next.MicBias1OrderRejected == 1U,
          "MicBias1Order=2 rejected fail-closed when MicInputSel != AMIC1");

    /* MicBias1Order=0xFFFFFFFF rejected even when AMIC1 is selected */
    raw.MicInputSel = 1U;
    raw.MicBias1Order = 0xFFFFFFFFU;
    UkeAudioResolveMicSelectors(&raw, &next);
    CHECK(next.MicBias1Order == 0U && next.MicBias1OrderRejected == 1U,
          "MicBias1Order=0xFFFFFFFF rejected fail-closed even on AMIC1");

    /* NULL argument safety */
    CHECK(UkeAudioMicCodecNeedsReinit(NULL, &next) == 0U &&
          UkeAudioMicCodecNeedsReinit(&cur, NULL) == 0U &&
          UkeAudioRefreshMicSelectors(0U, NULL, &raw, &next, &reinit) == 0U &&
          UkeAudioRefreshMicSelectors(0U, &cur, NULL, &next, &reinit) == 0U &&
          UkeAudioRefreshMicSelectors(0U, &cur, &raw, NULL, &reinit) == 0U,
          "Dynamic selector helpers handle NULL arguments safely");
}

static UINT16 TestRdLe16(const UINT8 *p)
{
    return (UINT16)((UINT32)p[0] | ((UINT32)p[1] << 8U));
}

static UINT32 TestRdLe32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8U) |
           ((UINT32)p[2] << 16U) | ((UINT32)p[3] << 24U);
}

static void CheckCaptureGraphAndVrmFixes(void)
{
    UINT8 pkt[UKE_AR_MAX_PKT];
    UINT32 n, off, paramEnd;
    UINT32 railCount = 0U;
    const UKE_AUDIO_WCD_RAIL *rails;

    /* 1. Playback stereo (ch=2) WritePcmOutput: payload_size=18, ch_map=[1,2] (L,R), 8B-aligned */
    memset(pkt, 0xCC, sizeof(pkt));
    n = UkeArConfigPlaybackStream(pkt, sizeof(pkt), 0x2001U, 40U, 48000U, 16U, 2U);
    CHECK(n == 136U && (TestRdLe32(pkt) >> 8U) == n && TestRdLe32(pkt + 36U) == 96U,
          "Stereo playback WritePcmOutput packet size (24+16+48+48=136) and cmd payload (96)");
    /* Param 0: SPK_DEC (interleave=1, ch=2, ch_map=[1,2]) */
    off = 40U;
    CHECK(TestRdLe32(pkt + off + 0U) == UKE_AR_IID_SPK_DEC &&
          TestRdLe32(pkt + off + 4U) == 0x08001008U &&
          TestRdLe32(pkt + off + 8U) == 32U &&
          TestRdLe32(pkt + off + 16U) == 1U &&
          TestRdLe32(pkt + off + 20U) == 0x09001000U &&
          TestRdLe32(pkt + off + 24U) == 18U &&
          TestRdLe16(pkt + off + 28U) == 16U &&
          TestRdLe16(pkt + off + 38U) == 1U &&
          TestRdLe16(pkt + off + 42U) == 2U &&
          pkt[off + 44U] == 1U && pkt[off + 45U] == 2U &&
          pkt[off + 46U] == 0U && pkt[off + 47U] == 0U,
          "Stereo playback SPK_DEC emits payload_size=18, interleave=1, ch_map=[1,2], 2B zero pad");
    /* Param 1: SPK_CNV (interleave=3, ch=2, ch_map=[1,2]) */
    off = 88U;
    CHECK(TestRdLe32(pkt + off + 0U) == UKE_AR_IID_SPK_CNV &&
          TestRdLe32(pkt + off + 4U) == 0x08001008U &&
          TestRdLe32(pkt + off + 8U) == 32U &&
          TestRdLe32(pkt + off + 24U) == 18U &&
          TestRdLe16(pkt + off + 38U) == 3U &&
          TestRdLe16(pkt + off + 42U) == 2U &&
          pkt[off + 44U] == 1U && pkt[off + 45U] == 2U &&
          pkt[off + 46U] == 0U && pkt[off + 47U] == 0U,
          "Stereo playback SPK_CNV emits payload_size=18, interleave=3, ch_map=[1,2], 2B zero pad");

    /* 2. 4-speaker quad playback (ch=4) zero regression: payload_size=20, ch_map=[1,2,3,4] */
    memset(pkt, 0xCC, sizeof(pkt));
    n = UkeArConfigPlaybackStream(pkt, sizeof(pkt), 0x2001U, 41U, 48000U, 16U, 4U);
    CHECK(n == 136U &&
          TestRdLe32(pkt + 40U + 8U) == 32U && TestRdLe32(pkt + 40U + 24U) == 20U &&
          TestRdLe16(pkt + 40U + 42U) == 4U &&
          pkt[40U + 44U] == 1U && pkt[40U + 45U] == 2U && pkt[40U + 46U] == 3U && pkt[40U + 47U] == 4U &&
          TestRdLe32(pkt + 88U + 8U) == 32U && TestRdLe32(pkt + 88U + 24U) == 20U &&
          TestRdLe16(pkt + 88U + 38U) == 3U && TestRdLe16(pkt + 88U + 42U) == 4U &&
          pkt[88U + 44U] == 1U && pkt[88U + 45U] == 2U && pkt[88U + 46U] == 3U && pkt[88U + 47U] == 4U,
          "4-speaker quad playback WritePcmOutput is unchanged (payload_size=20, ch_map=[1,2,3,4])");

    /* 3. Capture stream graph open: contPos=1 (STREAM), no unconfigured MFC, 3 modules & 3 links */
    memset(pkt, 0xCC, sizeof(pkt));
    n = UkeArOpenCaptureStream(pkt, sizeof(pkt), 0x2002U, 42U);
    CHECK(n > 150U && n <= UKE_AR_MAX_PKT && (TestRdLe32(pkt) >> 8U) == n,
          "UkeArOpenCaptureStream builds valid GPR packet within UKE_AR_MAX_PKT");
    {
        UINT32 foundContPos = 0U, contPosVal = 0U;
        UINT32 foundModList = 0U, modCnt = 0U, hasMfc = 0U;
        UINT32 modIds[4] = { 0 }, modIids[4] = { 0 };
        UINT32 foundConn = 0U, linkCnt = 0U;
        UINT32 linkFrom[4] = { 0 }, linkTo[4] = { 0 };

        off = 40U;
        while (off + 16U <= n) {
            UINT32 pid = TestRdLe32(pkt + off + 4U);
            UINT32 psz = TestRdLe32(pkt + off + 8U);
            const UINT8 *body = pkt + off + 16U;
            paramEnd = off + 16U + psz;
            if (paramEnd > n) {
                break;
            }
            if (pid == 0x08001000U && psz >= 64U) { /* AR_PARAM_CONT_CFG */
                /* num_cont(4), cont_id(4), num_props(4),
                 * prop0: CAPS(4)+len8(4)+cnt1(4)+GC(4),
                 * prop1: POS(4)+len4(4)+pos(4) -> offset 28 */
                if (TestRdLe32(body + 4U) == UKE_AR_CONT_MIC_STREAM &&
                    TestRdLe32(body + 28U) == 0x08001012U &&
                    TestRdLe32(body + 32U) == 4U) {
                    foundContPos = 1U;
                    contPosVal = TestRdLe32(body + 36U);
                }
            } else if (pid == 0x08001002U && psz >= 16U) { /* AR_PARAM_MOD_LIST */
                UINT32 k;
                foundModList = 1U;
                modCnt = TestRdLe32(body + 12U);
                for (k = 0U; k < modCnt && k < 4U && (16U + (k + 1U) * 8U) <= psz; ++k) {
                    modIds[k]  = TestRdLe32(body + 16U + k * 8U);
                    modIids[k] = TestRdLe32(body + 20U + k * 8U);
                    if (modIds[k] == UKE_AR_MOD_MFC || modIids[k] == UKE_AR_IID_MIC_MFC) {
                        hasMfc = 1U;
                    }
                }
            } else if (pid == 0x08001004U && psz >= 4U) { /* AR_PARAM_MOD_CONN */
                UINT32 k;
                foundConn = 1U;
                linkCnt = TestRdLe32(body + 0U);
                for (k = 0U; k < linkCnt && k < 4U && (4U + (k + 1U) * 16U) <= psz; ++k) {
                    linkFrom[k] = TestRdLe32(body + 4U + k * 16U);
                    linkTo[k]   = TestRdLe32(body + 12U + k * 16U);
                }
            }
            off = paramEnd;
        }
        CHECK(off == n, "UkeArOpenCaptureStream TLV stream terminates cleanly at packet end");
        CHECK(foundContPos == 1U && contPosVal == 1U,
              "Capture stream container position is 1 (APM_CONT_GRAPH_POS_STREAM, matching OS4 SG 0xb0000004)");
        CHECK(foundModList == 1U && modCnt == 3U && hasMfc == 0U &&
              modIds[0] == UKE_AR_MOD_PCM_CNV && modIids[0] == UKE_AR_IID_MIC_CNV &&
              modIds[1] == UKE_AR_MOD_PCM_ENC && modIids[1] == UKE_AR_IID_MIC_ENC &&
              modIds[2] == UKE_AR_MOD_RD_SHMEM && modIids[2] == UKE_AR_IID_MIC_SHMEM,
              "Capture stream removes unconfigured MFC and keeps PCM_CNV -> PCM_ENC -> RD_SHMEM");
        CHECK(foundConn == 1U && linkCnt == 3U &&
              linkFrom[0] == UKE_AR_IID_MIC_DMA && linkTo[0] == UKE_AR_IID_MIC_CNV &&
              linkFrom[1] == UKE_AR_IID_MIC_CNV && linkTo[1] == UKE_AR_IID_MIC_ENC &&
              linkFrom[2] == UKE_AR_IID_MIC_ENC && linkTo[2] == UKE_AR_IID_MIC_SHMEM,
              "Capture stream links CODEC_DMA_SRC -> PCM_CNV -> PCM_ENC -> RD_SHMEM");
    }

    /* 4. Capture stream config (mono ch=1): MIC_CNV interleave=3, MIC_ENC interleave=1, both payload_size=17 ch_map=[3] */
    memset(pkt, 0xCC, sizeof(pkt));
    n = UkeArConfigCaptureStream(pkt, sizeof(pkt), 0x2002U, 43U, 48000U, 16U, 1U);
    CHECK(n == 160U && (TestRdLe32(pkt) >> 8U) == n && TestRdLe32(pkt + 36U) == 120U,
          "Mono capture config packet size (24+16+48+48+24=160) and cmd payload (120)");
    /* Param 0: MIC_CNV (interleave=3 DEINTERLEAVED_UNPACKED, payload_size=17, ch_map=[3] PCM_CHANNEL_C) */
    off = 40U;
    CHECK(TestRdLe32(pkt + off + 0U) == UKE_AR_IID_MIC_CNV &&
          TestRdLe32(pkt + off + 4U) == 0x08001008U &&
          TestRdLe32(pkt + off + 8U) == 32U &&
          TestRdLe32(pkt + off + 16U) == 1U &&
          TestRdLe32(pkt + off + 20U) == 0x09001000U &&
          TestRdLe32(pkt + off + 24U) == 17U &&
          TestRdLe16(pkt + off + 28U) == 16U &&
          TestRdLe16(pkt + off + 38U) == 3U &&
          TestRdLe16(pkt + off + 42U) == 1U &&
          pkt[off + 44U] == 3U &&
          pkt[off + 45U] == 0U && pkt[off + 46U] == 0U && pkt[off + 47U] == 0U,
          "Mono MIC_CNV emits payload_size=17, interleave=3 (DEINTERLEAVED_UNPACKED), ch_map=[3] (PCM_CHANNEL_C)");
    /* Param 1: MIC_ENC (interleave=1 INTERLEAVED, payload_size=17, ch_map=[3] PCM_CHANNEL_C) */
    off = 88U;
    CHECK(TestRdLe32(pkt + off + 0U) == UKE_AR_IID_MIC_ENC &&
          TestRdLe32(pkt + off + 4U) == 0x08001008U &&
          TestRdLe32(pkt + off + 8U) == 32U &&
          TestRdLe32(pkt + off + 16U) == 1U &&
          TestRdLe32(pkt + off + 20U) == 0x09001000U &&
          TestRdLe32(pkt + off + 24U) == 17U &&
          TestRdLe16(pkt + off + 28U) == 16U &&
          TestRdLe16(pkt + off + 38U) == 1U &&
          TestRdLe16(pkt + off + 42U) == 1U &&
          pkt[off + 44U] == 3U &&
          pkt[off + 45U] == 0U && pkt[off + 46U] == 0U && pkt[off + 47U] == 0U,
          "Mono MIC_ENC emits payload_size=17, interleave=1 (INTERLEAVED), ch_map=[3] (PCM_CHANNEL_C)");
    /* Param 2: MIC_SHMEM RD_SH_MEM_CFG = {10, 0} (10 x 1ms = 960 B exact 10 ms chunks) */
    off = 136U;
    CHECK(TestRdLe32(pkt + off + 0U) == UKE_AR_IID_MIC_SHMEM &&
          TestRdLe32(pkt + off + 4U) == 0x08001007U &&
          TestRdLe32(pkt + off + 8U) == 8U &&
          TestRdLe32(pkt + off + 16U) == 10U &&
          TestRdLe32(pkt + off + 20U) == 0U,
          "MIC_SHMEM RD_SH_MEM_CFG requests 10 frames/buffer cleanly at offset 136");

    /* 5. WCD939x PMIC5 VRM rail modes (Fix 3) */
    rails = UkeAudioGetWcdRails(&railCount);
    CHECK(rails != NULL && railCount == 2U, "kWcdRails exports exactly 2 WCD939x PMIC5 rails");
    CHECK(UkeAudioGetWcdRails(NULL) == rails, "UkeAudioGetWcdRails tolerates NULL outCount");
    if (rails != NULL && railCount == 2U) {
        CHECK(strcmp(rails[0].Name, "ldob7") == 0 && rails[0].Mv == 1800U &&
              rails[0].HasMode == 1U && rails[0].Mode == 7U && rails[0].Bit == (1U << 0),
              "kWcdRails[0]: ldob7 1800 mV votes PMIC5 LDO mode 7 (NPM)");
        CHECK(strcmp(rails[1].Name, "bobb1") == 0 && rails[1].Mv == 3296U &&
              rails[1].HasMode == 1U && rails[1].Mode == 2U && rails[1].Bit == (1U << 1),
              "kWcdRails[1]: bobb1 3296 mV votes PMIC5 BOB mode 2 (AUTO)");
        CHECK((rails[0].Bit | rails[1].Bit) == 3U,
              "kWcdRails vote bitmask matches MicVrmVoteMask == 3");
    }
}

static void CheckGraphTransactions(void)
{
    UKE_AR_ANSWER ans = {0};
    UKE_AUDIO_GRAPH_CMD plan[UKE_AUDIO_GRAPH_STEPS];
    UINT32 i;
    ans.Opcode = UKE_AR_OP_BASIC_RESULT;
    ans.ResultOpcode = UKE_AR_OP_GRAPH_START;
    CHECK(UkeArReplyMatches(UKE_AR_OP_GRAPH_START, &ans), "START ack");
    CHECK(!UkeArReplyMatches(UKE_AR_OP_GRAPH_PREPARE, &ans), "wrong opcode cannot start a graph");
    ans.ResultOpcode = UKE_AR_OP_MEM_MAP;
    CHECK(!UkeArReplyMatches(UKE_AR_OP_MEM_MAP, &ans), "map cannot succeed without a handle");
    ans.Status = 1U;
    CHECK(UkeArReplyMatches(UKE_AR_OP_MEM_MAP, &ans), "map failure retains DSP status");
    ans.Status = 0U;
    ans.Opcode = UKE_AR_OP_MEM_MAP_DONE;
    CHECK(!UkeArReplyMatches(UKE_AR_OP_MEM_MAP, &ans), "zero map handle");
    ans.Handle = 3U;
    CHECK(UkeArReplyMatches(UKE_AR_OP_MEM_MAP, &ans), "map response");
    CHECK(!UkeArReplyMatches(UKE_AR_OP_MEM_UNMAP, &ans), "map is never an unmap ack");
    ans.Opcode = UKE_AR_OP_WRITE_DONE;
    CHECK(!UkeArReplyMatches(UKE_AR_OP_GRAPH_CLOSE, &ans), "PCM completion cannot confirm close");
    ans.Opcode = UKE_AR_OP_PRM_REQUEST_DONE;
    CHECK(UkeArReplyMatches(UKE_AR_OP_PRM_REQUEST, &ans), "dedicated PRM ack");
    CHECK(!UkeArReplyMatches(UKE_AR_OP_PRM_RELEASE, &ans), "wrong PRM ack");

    for (i = 0U; i <= UkeGraphStreamStarted; ++i) {
        UINT32 n = UkeAudioGraphCleanupPlan((UKE_AUDIO_GRAPH_STAGE)i, 21U, 22U, plan);
        CHECK(n == i, "partial graph undo count");
        if (n >= 1U) {
            CHECK(plan[n-1U].Opcode == UKE_AR_OP_GRAPH_CLOSE && plan[n-1U].Subgraph == 21U,
                  "device closed last");
        }
        if (n >= 2U) {
            CHECK(plan[n-2U].Opcode == UKE_AR_OP_GRAPH_CLOSE && plan[n-2U].Subgraph == 22U,
                  "stream closed before device");
        }
        if (n >= 3U) {
            CHECK(plan[n-3U].Opcode == UKE_AR_OP_GRAPH_STOP && plan[n-3U].Subgraph == 21U,
                  "stop only a started device");
        }
        if (n == 4U) {
            CHECK(plan[0].Opcode == UKE_AR_OP_GRAPH_STOP && plan[0].Subgraph == 22U,
                  "stop running stream first");
        }
    }
}

int main(void)
{
    CheckGraphTransactions();
    FILE *f = fopen("../../firmware/fs19xx.fsm", "rb");
    UINT8 *fw = NULL;
    long sz = 0;
    UKE_FS19XX_PRESET_TABLE tbl;
    UINT8 pkt[512];
    UINT32 n;

    CheckPcmChunkStats();
    CheckMicMapSelection();
    CheckMicBiasWrites();
    CheckMicFrameSelection();
    CheckMicSnapshotTables();
    CheckMicSnapshotPacking();
    CheckMicTxfeWrites();
    CheckMicInputSelection();
    CheckMicBiasFirstEnable();
    CheckTx5PathCfg0();
    CheckMic61Os4Fixes();
    CheckDynamicSelectorRefresh();
    CheckCaptureGraphAndVrmFixes();

    if (f == NULL) {
        printf("SKIP: fs19xx.fsm absent; real-firmware checks skipped\n");
    }
    if (f) {
        fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
        fw = (UINT8 *)malloc((size_t)sz);
        CHECK(fw != NULL && fread(fw, 1, (size_t)sz, f) == (size_t)sz, "Read real fs19xx.fsm");
        fclose(f);
    }
    if (fw) {
        UINT32 rc = UkeFs19xxParsePreset(fw, (UINT32)sz, &tbl);
        printf("UkeFs19xxParsePreset rc=%u ndev=%u sz=%ld b44=%02x %02x b28=%02x %02x\n", rc, tbl.DevCount, sz, fw[44], fw[45], fw[28], fw[29]);
        CHECK(rc == 0U, "Parse & CRC16-verify real stock fs19xx.fsm");
        CHECK(tbl.DevCount == 4U, "fs19xx.fsm contains 4 Smart PA entries");
        {
            UINT32 mask = 0U, k;
            for (k = 0U; k < UKE_FS19XX_AMP_COUNT; ++k) {
                if (tbl.Devs[k].Valid && tbl.Devs[k].Addr >= 0x34U && tbl.Devs[k].Addr <= 0x37U) {
                    mask |= (1U << (tbl.Devs[k].Addr - 0x34U));
                }
            }
            CHECK(mask == 0xFU, "All 4 Smart PA addresses 0x34..0x37 present");
        }
        CHECK(tbl.Devs[0].CommonCount == 51U && tbl.Devs[0].ScenesCount == 150U, "Amp 0 has 51 common & 150 scene units");
        printf("fs19xx.fsm verified: ndev=%u addrs=0x%02X,0x%02X,0x%02X,0x%02X common=%u scenes=%u\n",
               tbl.DevCount, tbl.Devs[0].Addr, tbl.Devs[1].Addr, tbl.Devs[2].Addr, tbl.Devs[3].Addr,
               tbl.Devs[0].CommonCount, tbl.Devs[0].ScenesCount);
        free(fw);
    }

    CHECK(UkeFs19xxScaleVolumeReg(0, 0) == 0x00C0U, "Vol 0% -> 0x00C0");
    CHECK(UkeFs19xxScaleVolumeReg(100, 1) == 0x00C0U, "Muted -> 0x00C0");
    CHECK(UkeFs19xxScaleVolumeReg(100, 0) == 0xF3C0U, "Vol 100% -> 0xF3C0 (OS4 speaker FSM_Volume=243)");
    CHECK(UkeAudioMicTx5VolRegFromGainDb(0) == 0x12U, "MicGainDb 0 -> TX5 +18 dB (0x12, OS4 TX_DEC5=102)");
    CHECK(UkeAudioMicTx5VolRegFromGainDb(6) == 0x18U, "MicGainDb +6 -> TX5 +24 dB (0x18)");
    CHECK(UkeAudioMicTx5VolRegFromGainDb(99) == 0x18U, "MicGainDb clamps high at +6 -> 0x18");
    CHECK(UkeAudioMicTx5VolRegFromGainDb(-36) == 0xEEU, "MicGainDb -36 -> TX5 -18 dB (0xEE)");
    CHECK(UkeAudioMicTx5VolRegFromGainDb(-99) == 0xEEU, "MicGainDb clamps low at -36 -> 0xEE");

    {
        const INT16 lastQuad[4] = { 30000, -30000, 16000, -16000 };
        INT16 quiet[480U * 4U];
        UkeAudioRampToSilenceS16(quiet, 480U, lastQuad);
        CHECK(quiet[0] == 29765 && quiet[1] == -29765 && quiet[2] == 15875 && quiet[3] == -15875,
              "Pause starts from the final queued speaker samples without a full-scale step");
        CHECK(quiet[126U * 4U] == 234 && quiet[127U * 4U] == 0 && quiet[479U * 4U + 3U] == 0,
              "Pause fades to exact silence within 128 frames and keeps the remaining DMA frames silent");
    }

    {
        INT16 st[4] = { 100, -200, 300, -400 };
        INT16 qd[8] = { 0 };
        UkeAudioStereoToQuadS16(st, qd, 2U);
        /* Slot order verified from fs19xx.fsm: [0=TR(R), 1=BR(R), 2=TL(L), 3=BL(L)] with 1.22x M/S width */
        CHECK(qd[0] == qd[1] && qd[2] == qd[3] && qd[2] > qd[0], "Stereo->Quad frame 0 [R,R,L,L] stereo separation");
        CHECK(qd[4] == qd[5] && qd[6] == qd[7] && qd[6] > qd[4], "Stereo->Quad frame 1 [R,R,L,L] stereo separation");
    }
    {
        UKE_AUDIO_DSP_STATE dsp;
        INT16 inHot[512];
        INT16 outHot[1024];
        UINT32 k;
        for (k = 0U; k < 256U; ++k) {
            inHot[k * 2U + 0U] = (k & 1U) ? 28000 : -28000;
            inHot[k * 2U + 1U] = (k & 1U) ? -28000 : 28000;
        }
        UkeAudioDspReset(&dsp);
        dsp.VolumePct = 50U;
        UkeAudioStereoToQuadDspS16(inHot, outHot, 256U, &dsp);
        /* Verify click-free fade-in starts at 0, settles cleanly, and Top != Bot vertical tilt is active */
        CHECK(outHot[0] == 0 && outHot[2] == 0, "Click-free startup fade-in begins at zero");
        CHECK(dsp.FadeStep == 128U, "Startup fade-in reaches unity by frame 128");
        CHECK(outHot[255U * 4U + 2U] != 0 && outHot[255U * 4U + 0U] != 0,
              "8-band EQ + RACE 40cm XTC + vertical focus produces active bounded output");
        CHECK(outHot[255U * 4U + 0U] != outHot[255U * 4U + 1U] ||
              outHot[255U * 4U + 2U] != outHot[255U * 4U + 3U],
              "Top/Bottom vertical focus differentiates TL/TR from BL/BR");

        /* Verify ZERO low-frequency limit-cycle noise on silence after impulse (Q16 internal biquad) */
        {
            static INT16 zeroIn[4096];
            static INT16 zeroOut[8192];
            UINT32 m;
            INT32 tailPeak = 0;
            memset(zeroIn, 0, sizeof(zeroIn));
            UkeAudioStereoToQuadDspS16(zeroIn, zeroOut, 2048U, &dsp);
            for (m = 1800U * 4U; m < 2048U * 4U; ++m) {
                INT32 v = (zeroOut[m] >= 0) ? (INT32)zeroOut[m] : -(INT32)zeroOut[m];
                if (v > tailPeak) tailPeak = v;
            }
            CHECK(tailPeak <= 2, "Zero low-frequency limit-cycle noise in Q16 biquad tail");
        }
    }

    /* Full audiophile acoustic sweep, RACE XTC, dynamic loudness & virtual-bass THD audit */
    {
        double db47   = MeasureDspSineDb(47.0,    95U, 0, NULL);
        double db150  = MeasureDspSineDb(150.0,   95U, 0, NULL);
        double db520  = MeasureDspSineDb(520.0,   95U, 0, NULL);
        double db1300 = MeasureDspSineDb(1300.0,  95U, 0, NULL);
        double db3840 = MeasureDspSineDb(3840.0,  95U, 0, NULL);
        double db7125 = MeasureDspSineDb(7125.0,  95U, 0, NULL);
        double db138k = MeasureDspSineDb(13875.0, 95U, 0, NULL);
        double db150Lo = MeasureDspSineDb(150.0,  50U, 0, NULL);
        double xtcRatioDb = 0.0;
        (void)MeasureDspSineDb(1200.0, 95U, 1, &xtcRatioDb);

        printf("Sweep(95%%): 47=%.1fdB 150=%.1fdB 520=%.1fdB 1.3k=%.1fdB 3.84k=%.1fdB 7.1k=%.1fdB 13.9k=%.1fdB | 150Hz@50%%=%.1fdB | XTC_R/L@1.2k=%.1fdB\n",
               db47, db150, db520, db1300, db3840, db7125, db138k, db150Lo, xtcRatioDb);
        CHECK(db47 < -10.0,  "8-band EQ protects <50 Hz excursion mud");
        CHECK(db150 > 2.5,   "8-band EQ lifts 150 Hz low-end punch");
        CHECK(db520 < -3.0,  "8-band EQ attenuates 520 Hz cavity boxiness");
        CHECK(db1300 > 0.0,  "8-band EQ keeps 1.3 kHz vocal presence clear");
        CHECK(db3840 < -6.0, "8-band EQ tames 3.84 kHz micro-speaker glare");
        CHECK(db7125 > 1.5 && db138k > 3.0, "8-band EQ restores 7-14 kHz flagship air");
        CHECK(db150Lo > db150 + 0.5, "Fletcher-Munson contour lifts low bass at 50% volume");
        CHECK(xtcRatioDb < -4.0 && xtcRatioDb > -14.0, "RACE XTC feeds active near-field cancellation into contralateral side");
        CheckQuadraticVirtualBassPurity();
    }

    n = UkeArOpenSpeakerDevice(pkt, sizeof(pkt), 0x2001U, 1U);
    CHECK(n > 100U && n <= 512U, "UkeArOpenSpeakerDevice (TDM_SINK 0x0700100E)");
    n = UkeArConfigSpeakerDevice(pkt, sizeof(pkt), 0x2001U, 2U, 48000U, 16U, 4U);
    CHECK(n > 120U && n <= 512U, "UkeArConfigSpeakerDevice (VA TDM 4x32-bit)");
    n = UkeArOpenPlaybackStream(pkt, sizeof(pkt), 0x2001U, 3U);
    CHECK(n > 150U && n <= 512U, "UkeArOpenPlaybackStream");
    n = UkeArConfigPlaybackStream(pkt, sizeof(pkt), 0x2001U, 4U, 48000U, 16U, 4U);
    CHECK(n > 60U && n <= 512U, "UkeArConfigPlaybackStream");
    n = UkeArConfigPlaybackShmem(pkt, sizeof(pkt), 0x2001U, 5U, 48000U, 16U, 4U);
    CHECK(n > 60U && n <= 512U, "UkeArConfigPlaybackShmem");
    n = UkeArOpenMicDevice(pkt, sizeof(pkt), 0x2002U, 6U);
    CHECK(n > 100U && n <= 512U, "UkeArOpenMicDevice");
    n = UkeArConfigMicDevice(pkt, sizeof(pkt), 0x2002U, 7U, 48000U, 16U, 2U, 0x3U);
    CHECK(n > 80U && n <= 512U, "UkeArConfigMicDevice");
    n = UkeArOpenCaptureStream(pkt, sizeof(pkt), 0x2002U, 8U);
    CHECK(n > 150U && n <= 512U, "UkeArOpenCaptureStream");
    n = UkeArConfigCaptureStream(pkt, sizeof(pkt), 0x2002U, 9U, 48000U, 16U, 1U);
    {
        const UINT8 readConfig[] = { 7, 0x10, 0, 8, 8, 0, 0, 0, 0, 0, 0, 0,
                                     10, 0, 0, 0, 0, 0, 0, 0 };
        CHECK(n >= sizeof(readConfig) && memcmp(pkt + n - sizeof(readConfig), readConfig, sizeof(readConfig)) == 0,
              "Capture graph fills read buffers with PCM frames and disables metadata");
    }
    n = UkeArPrmVote(pkt, sizeof(pkt), 0x2001U, 9U, UKE_AR_HW_MACRO, 1U);
    CHECK(n > 40U && n <= 512U, "UkeArPrmVote(HW_MACRO, 1)");
    n = UkeArPrmClock(pkt, sizeof(pkt), 0x2001U, 10U, UKE_AR_CLK_VA_CORE_MCLK, 19200000U);
    CHECK(n > 40U && n <= 512U, "UkeArPrmClock(VA_CORE_MCLK, 19.2MHz)");

    {
        const UINT8 readDone[] = {
            0x60, 0x50, 0, 0,                   /* 80-byte GPR packet, 24-byte header */
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0x05, 0x10, 0, 0x05,                /* READ_DONE V2 */
            0, 0, 0, 0,                         /* status */
            0x78, 0x56, 0x34, 0x12, 1, 0, 0, 0, /* address */
            2, 0, 0, 0,                         /* mapping handle */
            0xC0, 0, 0, 0,                      /* 192 PCM bytes seen before buffer-fill configuration */
            0xD8, 0xEC, 0xD9, 0x04,             /* timer low word, not a PCM offset */
            0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0
        };
        UKE_AR_ANSWER answer;
        CHECK(UkeArParseAnswer(readDone, sizeof(readDone), &answer) == 4 &&
              answer.Status == 0 && answer.DataBytes == 192 && answer.Handle == 2 &&
              answer.TimestampLow == 0x04D9ECD8U && answer.Address == 0x112345678ULL,
              "SPF READ_DONE V2 starts PCM at the supplied address and the next word is its timestamp");
    }

    {
        const UINT8 done[] = {
            0x60, 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0x41, 0, 0, 0, 4, 0x10, 0, 5, 0, 0x30, 0, 0, 1, 0, 0, 0,
            7, 0, 0, 0, 0, 0, 0, 0
        };
        UKE_AR_ANSWER answer;
        UKE_AUDIO_DMA_PENDING pending = {0};
        UINT64 base = 0x100000000ULL;
        CHECK(UkeArParseAnswer(done, sizeof(done), &answer) == 3 && answer.Handle == 7U,
              "WRITE_DONE returns mapping handle from its payload");
        UkeAudioSubmitSlot(&pending, 1U, 64U);
        UkeAudioSubmitSlot(&pending, 3U, 65U);
        CHECK(!UkeAudioCompleteSlot(&pending, base, 4096U, 8U, &answer) && pending.Mask == 10U,
              "Old mapping cannot return current buffers");
        CHECK(UkeAudioCompleteSlot(&pending, base, 4096U, 7U, &answer) && pending.Mask == 2U,
              "Out-of-order completion retires only its matching slot");
        CHECK(!UkeAudioCompleteSlot(&pending, base, 4096U, 7U, &answer), "Reject duplicate DONE");
        UkeAudioSubmitSlot(&pending, 3U, 72U);
        CHECK(!UkeAudioCompleteSlot(&pending, base, 4096U, 7U, &answer) && pending.Mask == 10U,
              "Delayed completion after wrap cannot free the replacement token");
        answer.Address = base + 1;
        CHECK(!UkeAudioCompleteSlot(&pending, base, 4096U, 7U, &answer), "Reject misaligned completion");
    }

    CHECK(UkeAudioRemainingTicks(100, 100, 1000) == -1000, "warm idle starts full grace period");
    CHECK(UkeAudioRemainingTicks(1099, 100, 1000) == -1, "wake preserves absolute deadline");
    CHECK(UkeAudioRemainingTicks(1100, 100, 1000) == 0, "warm idle closes at deadline");
    CHECK(UkeAudioRemainingTicks(2000, 100, 1000) == 0, "late timeout closes immediately");
    CHECK(UkeAudioRemainingTicks(0, (UINT64)-1, 2) == -1, "clock rollover keeps elapsed time");

    if (gFail == 0) {
        printf("UKE_AUDIO_HOST_TEST=PASS (%d assertions passed)\n", gPass);
        return 0;
    }
    fprintf(stderr, "UKE_AUDIO_HOST_TEST=FAIL (%d passed, %d failed)\n", gPass, gFail);
    return 1;
}
