// SPDX-License-Identifier: MIT
#pragma once

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
#include <ntddk.h>
typedef WCHAR UKE_AUDIO_WCHAR;
#else
#include <stddef.h>
#include <stdint.h>
#ifndef UKE_BASIC_TYPES_DEFINED
#define UKE_BASIC_TYPES_DEFINED
typedef uint8_t  UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int16_t  INT16;
typedef int32_t  INT32;
typedef int64_t  INT64;
#endif
typedef wchar_t UKE_AUDIO_WCHAR;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * FourSemi FS19xx Smart Speaker Amplifier (I2C9 0x0088C000, 0x34..0x37)
 * Reset GPIOs (active-low): TL=30, TR=149, BL=124, BR=123
 * ========================================================================= */

#define UKE_FS19XX_AMP_COUNT            4U
#define UKE_FS19XX_ADDR_TL              0x34U
#define UKE_FS19XX_ADDR_TR              0x35U
#define UKE_FS19XX_ADDR_BL              0x36U
#define UKE_FS19XX_ADDR_BR              0x37U

#define UKE_FS19XX_GPIO_RST_TL          30U
#define UKE_FS19XX_GPIO_RST_TR          149U
#define UKE_FS19XX_GPIO_RST_BL          124U
#define UKE_FS19XX_GPIO_RST_BR          123U

#define UKE_FS19XX_REG_STATUS           0x00U
#define UKE_FS19XX_STATUS_PLLS          (1U << 1)
#define UKE_FS19XX_REG_CHIPID           0x03U
#define UKE_FS19XX_CHIPID_FS19XX        0x29U
#define UKE_FS19XX_CHIPID_FS1958        0x17U
#define UKE_FS19XX_REG_REVID            0x04U
#define UKE_FS19XX_REG_OTPACC           0x0BU
#define UKE_FS19XX_OTPACC_KEY           0xCA91U
#define UKE_FS19XX_REG_CHIPINI          0x0EU
#define UKE_FS19XX_CHIPINI_DONE_A       0x0003U
#define UKE_FS19XX_CHIPINI_DONE_B       0x0300U
#define UKE_FS19XX_REG_PWRCTRL          0x10U
#define UKE_FS19XX_PWRCTRL_RUN          0x0000U
#define UKE_FS19XX_PWRCTRL_PWDN         0x0001U
#define UKE_FS19XX_PWRCTRL_RESET        0x0002U
#define UKE_FS19XX_REG_SYSCTRL          0x11U
#define UKE_FS19XX_SYSCTRL_ALL_ON       0x00EFU
#define UKE_FS19XX_REG_SPKCOEF          0x14U
#define UKE_FS19XX_REG_VOLCTRL          0x16U
#define UKE_FS19XX_REG_I2SCTRL          0x17U
#define UKE_FS19XX_I2SCTRL_SR_MASK      0xF000U
#define UKE_FS19XX_I2SCTRL_SR_48K       (0x9U << 12)
#define UKE_FS19XX_I2SCTRL_DOE          (1U << 11)
#define UKE_FS19XX_REG_DACCTRL          0x30U
#define UKE_FS19XX_DACCTRL_MUTE         0x0310U
#define UKE_FS19XX_DACCTRL_RUN          0x0210U
#define UKE_FS19XX_REG_TSCTRL           0x4CU
#define UKE_FS19XX_TSCTRL_TSEN          (1U << 3)
#define UKE_FS19XX_REG_PLLCTRL1         0xA1U
#define UKE_FS19XX_REG_PLLCTRL2         0xA2U
#define UKE_FS19XX_REG_PLLCTRL3         0xA3U

/* 48 kHz, 4 x 32-bit TDM slots -> BCLK = 6.144 MHz */
#define UKE_FS19XX_PLL_C1               0x0260U
#define UKE_FS19XX_PLL_C2               0x0540U
#define UKE_FS19XX_PLL_C3               0x0018U
/* OS4 mixer_paths_overlay_static.xml <path name="speaker"> FSM_Volume = 243 (0xF3, -4.5 dB below digital full scale) */
#define UKE_FS19XX_VOL_DEFAULT          0xF3U

/* OS4 mixer_paths_overlay_static.xml <path name="main-mic">/<path name="top-mic"> factory capture gains:
 *   WCD9395 ADC3 Volume (0x3010[4:0]) = +6 dB (hw range 0..20 dB)
 *   LPASS TX_DEC5 Volume (0x068C)     = 102 -> +18 dB (signed 8-bit 0x12; 84 = 0 dB)
 * Windows Mic hardware volume slider exposes [-36 dB .. +6 dB] around OS4 +18 dB (-18 .. +24 dB on TX_DEC5). */
#define UKE_AUDIO_MIC_ADC3_GAIN_DEFAULT     6U
#define UKE_AUDIO_MIC_ADC3_GAIN_MAX         20U
#define UKE_AUDIO_MIC_TX5_GAIN_DB_DEFAULT   18
#define UKE_AUDIO_MIC_VOL_MIN_DB            (-36)
#define UKE_AUDIO_MIC_VOL_MAX_DB            6

#define UKE_FS19XX_SCENE_MUSIC          0x0001U
#define UKE_FS19XX_DSC_SPK_INFO         1U
#define UKE_FS19XX_DSC_REG_COMMON       2U
#define UKE_FS19XX_DSC_REG_SCENES       3U
#define UKE_FS19XX_OP_DELAY             1U
#define UKE_FS19XX_OP_WAIT              2U

typedef struct _UKE_FS19XX_REG_UNIT {
    UINT16 Ctrl;
    UINT16 Value;
} UKE_FS19XX_REG_UNIT;

typedef struct _UKE_FS19XX_SCENE_UNIT {
    UINT16 Scene;
    UINT16 Ctrl;
    UINT16 Value;
} UKE_FS19XX_SCENE_UNIT;

typedef struct _UKE_FS19XX_DEV_PRESET {
    UINT16 Valid;
    UINT16 Addr;
    UINT16 DevType;
    UINT16 Tcoef;
    UINT16 Position;
    UINT32 CommonOffset;
    UINT32 CommonCount;
    UINT32 ScenesOffset;
    UINT32 ScenesCount;
} UKE_FS19XX_DEV_PRESET;

typedef struct _UKE_FS19XX_PRESET_TABLE {
    UINT16 Version;
    UINT16 FileSize;
    UINT16 Crc16;
    UINT16 DevCount;
    UKE_FS19XX_DEV_PRESET Devs[UKE_FS19XX_AMP_COUNT];
} UKE_FS19XX_PRESET_TABLE;

/* =========================================================================
 * WCD939x SoundWire capture map (A1b .50 registry A/B)
 *
 * Default selector 0 reproduces the .42/.49 tuple exactly: slave data port 2,
 * master physical port 3, mask 1 (the vendor DT's DMIC0 row). Selector 1 is
 * the shipping OS3 vendor tuple for ADC3: slave data port 1, mask 1 ->
 * SWRM_TX3_CH1 (channel type 0x36) -> master physical port 4, mask 1 ->
 * SWR_MIC8 -> DEC5.  The LPASS decimator (DEC5) and TX SMIC MUX5 (SWR_MIC8)
 * are identical for both maps, so they are intentionally map-independent.
 * ========================================================================= */

#define UKE_AUDIO_MIC_MAP_SEL_LEGACY    0U
#define UKE_AUDIO_MIC_MAP_SEL_ADC3      1U
#define UKE_AUDIO_MIC_MAP_DEFAULT       UKE_AUDIO_MIC_MAP_SEL_ADC3

#define UKE_AUDIO_MIC_BIAS_FIX_LEGACY   0U
#define UKE_AUDIO_MIC_BIAS_FIX_VENDOR   1U
#define UKE_AUDIO_MIC_BIAS_FIX_DEFAULT  UKE_AUDIO_MIC_BIAS_FIX_VENDOR

/* .51 frame-shape A/B: 0 = current 50x16 / SSP 3, 1 = vendor 4.8 MHz 50x2 / SSP 24. */
#define UKE_AUDIO_MIC_FRAME_DEFAULT         0U
#define UKE_AUDIO_MIC_FRAME_VENDOR          1U
#define UKE_AUDIO_MIC_SWR_FRAME             0x0FU /* 50 rows, 16 columns */
#define UKE_AUDIO_MIC_SWR_FRAME_MASK        0x00FF07FFU
#define UKE_AUDIO_MIC_SWR_FRAME_CFG         (UKE_AUDIO_MIC_SWR_FRAME | (1U << 8U) | (2U << 16U))
#define UKE_AUDIO_MIC_SWR_FRAME_VENDOR      0x08U
#define UKE_AUDIO_MIC_SWR_FRAME_CFG_VENDOR  0x00170008U

/* .59/.61 LPASS_CDC_TX5_TX_PATH_CFG0 (TxMacroBase + 0x0684): preserve bit 4
 * (0x10, HPF enable) by default -> 0x32, matching OS4 lpass_cdc_tx_macro_dlkm.ko.
 * When registry MicHpfBypass=1 (diagnostic Half-2 bisect), clear bit 4 -> 0x22. */
#define UKE_AUDIO_TX5_PATH_CFG0_BIT4        0x10U
#define UKE_AUDIO_TX5_PATH_CFG0_MASK        0xEFU
#define UKE_AUDIO_TX5_PATH_CFG0_VALUE       0x22U

#define UKE_AUDIO_MIC_HPF_BYPASS_OFF        0U
#define UKE_AUDIO_MIC_HPF_BYPASS_ON         1U
#define UKE_AUDIO_MIC_HPF_BYPASS_DEFAULT    UKE_AUDIO_MIC_HPF_BYPASS_OFF

/* .61 OS4 lpass_cdc_va_macro_init (0x15b4..0x15ec):
 * CDC_VA_TOP_CSR_SWR_MIC_CTL0..2 at VA_MACRO (0x06D44000) + 0x00D0/0x00D4/0x00D8.
 * Switch from reset default 0xEE -> 0xCC (DIV1) via RMW(mask=0xEE, val=0xCC). */
#define UKE_AUDIO_VA_SWR_MIC_CTL0_OFF       0x00D0U
#define UKE_AUDIO_VA_SWR_MIC_CTL1_OFF       0x00D4U
#define UKE_AUDIO_VA_SWR_MIC_CTL2_OFF       0x00D8U
#define UKE_AUDIO_VA_SWR_MIC_CTL_MASK       0xEEU
#define UKE_AUDIO_VA_SWR_MIC_CTL_DIV1       0xCCU

/* .52 master horizontal-control A/B: 0 = legacy HCTRL 0xF0/BC3 0 writes,
 * 1 = leave HCTRL/BC3 at their reset values (vendor TX leaves them 0xFF). */
#define UKE_AUDIO_MIC_HCTRL_LEGACY      0U
#define UKE_AUDIO_MIC_HCTRL_SKIP        1U

/* WCD939x MICB3 TEST_CTL register map (installed wcd939x_dlkm.ko and the
 * pinned-tree sibling wcd938x.h:102-113 agree).  The .42/.49 driver wrote the
 * two legacy (off-by-one) addresses; the vendor sequence writes TEST_CTL_1
 * noise filter 0xE0/0xE0 and TEST_CTL_2 IBIAS_LDO_DRIVER 0x07/0x01. */
#define UKE_AUDIO_MICB3_TEST_CTL_1              0x3071U
#define UKE_AUDIO_MICB3_TEST_CTL_2              0x3072U
#define UKE_AUDIO_MICB3_TEST_CTL_3              0x3073U
#define UKE_AUDIO_MICB3_TEST_CTL_1_LEGACY       0x3072U
#define UKE_AUDIO_MICB3_TEST_CTL_2_LEGACY       0x3073U
#define UKE_AUDIO_MICB3_NOISE_FILT_RES_MASK     0xE0U
#define UKE_AUDIO_MICB3_NOISE_FILT_RES_VALUE    0xE0U
#define UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_MASK   0x07U
#define UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_VALUE  0x01U

typedef struct _UKE_AUDIO_MIC_MAP {
    UINT32 Sel;             /* Effective selector: 0 or 1 */
    UINT32 SlavePort;       /* WCD939x slave data-port block index */
    UINT32 MasterPort;      /* SoundWire master physical port */
    UINT32 ChannelMask;     /* Slave channel enable and master channel mask */
    UINT32 Offset;          /* SWR offset1 (UC1 port 1/2 = 1) */
    UINT32 Interval;        /* SWR interval (1) */
    UINT32 Lane;            /* Master lane (0) */
    UINT32 DecimatorMask;   /* LPASS TX decimator mask: DEC5 = bit 5 (both maps) */
} UKE_AUDIO_MIC_MAP;

typedef struct _UKE_AUDIO_MICB_WRITE {
    UINT16 Reg;
    UINT8  Mask;
    UINT8  Value;
} UKE_AUDIO_MICB_WRITE;

/* =========================================================================
 * .53 read-only codec/SoundWire snapshot (registry MicSnapEn) and vendor
 * TXFE static init (registry MicTxfeInit)
 *
 * Both selectors default to 0.  With 0 the driver performs no snapshot reads
 * and no TXFE writes, so the .52 register sequence is unchanged.
 * ========================================================================= */

#define UKE_AUDIO_MIC_SNAP_OFF              0U
#define UKE_AUDIO_MIC_SNAP_ON               1U
#define UKE_AUDIO_MIC_SNAP_DEFAULT          UKE_AUDIO_MIC_SNAP_OFF

#define UKE_AUDIO_MIC_TXFE_INIT_OFF         0U
#define UKE_AUDIO_MIC_TXFE_INIT_ON          1U
#define UKE_AUDIO_MIC_TXFE_INIT_DEFAULT     UKE_AUDIO_MIC_TXFE_INIT_OFF

/* .54 input selector: 0 = ADC3 on AMIC3 + MICBIAS3 (current behavior),
 * 1 = ADC3 on AMIC1 + MICBIAS1 (OS4 runtime route). */
#define UKE_AUDIO_MIC_INPUT_AMIC3           0U
#define UKE_AUDIO_MIC_INPUT_AMIC1           1U
#define UKE_AUDIO_MIC_INPUT_DEFAULT         UKE_AUDIO_MIC_INPUT_AMIC3

#define UKE_AUDIO_SNAP_PHASE_P0             0U
#define UKE_AUDIO_SNAP_PHASE_P1             1U
#define UKE_AUDIO_SNAP_PHASE_P2             2U
#define UKE_AUDIO_SNAP_PHASE_P3             3U
#define UKE_AUDIO_SNAP_PHASE_COUNT          4U
#define UKE_AUDIO_SNAP_MAX_REGS             96U
#define UKE_AUDIO_SNAP_READ_FAILED          0xFFFFFFFFU

#define UKE_AUDIO_SNAP_SRC_CODEC            0U  /* WCD939x slave register over SoundWire */
#define UKE_AUDIO_SNAP_SRC_MASTER           1U  /* SWR TX master register (MMIO window) */
#define UKE_AUDIO_SNAP_SRC_TXMACRO          2U  /* LPASS TX macro register (MMIO window) */
#define UKE_AUDIO_SNAP_SRC_VAMACRO          3U  /* LPASS VA macro register (MMIO window) */
#define UKE_AUDIO_SNAP_SRC_VAMUX            4U  /* LPASS VA MCLK mode mux (MMIO 0x06E28000) */

typedef struct _UKE_AUDIO_SNAP_REG {
    const UKE_AUDIO_WCHAR *Name;    /* exported <Service>\Parameters value name */
    UINT16                 Reg;
    UINT8                  Source;
} UKE_AUDIO_SNAP_REG;

typedef struct _UKE_AUDIO_SNAP_PACK {
    UINT32 Phase;
    UINT32 Seq;
    UINT32 Ms;
    UINT32 CapBuffers;
    UINT32 CapRunning;
    UINT32 Count;
    UINT32 Values[UKE_AUDIO_SNAP_MAX_REGS];
} UKE_AUDIO_SNAP_PACK;

/* Effective MicSnapEn selector: 1 only for the enable value, else 0. */
UINT32 UkeAudioSelectMicSnap(UINT32 requestedSel);

/* Effective MicTxfeInit selector: 1 only for the enable value, else 0. */
UINT32 UkeAudioSelectMicTxfeInit(UINT32 requestedSel);

/* Register table for one snapshot phase.  Returns the table and its count;
 * an unknown phase returns NULL and count 0. */
const UKE_AUDIO_SNAP_REG *UkeAudioSnapPhaseRegs(UINT32 phase, UINT32 *outCount);

/* Read result -> exported DWORD: a failed read exports 0xFFFFFFFF. */
UINT32 UkeAudioSnapValue(UINT32 readOk, UINT32 rawValue);

/* Pack one phase's read values with the Snap* metadata; returns the packed
 * count (clamped to UKE_AUDIO_SNAP_MAX_REGS).  NULL values export
 * UKE_AUDIO_SNAP_READ_FAILED. */
UINT32 UkeAudioPackSnap(
    UKE_AUDIO_SNAP_PACK *outPack,
    UINT32 phase,
    UINT32 seq,
    UINT32 ms,
    UINT32 capBuffers,
    UINT32 capRunning,
    const UINT32 *values,
    UINT32 valueCount
);

/* Register read-modify-write arithmetic: (oldValue & ~mask) | (value & mask). */
UINT32 UkeAudioRmwValue(UINT32 oldValue, UINT32 mask, UINT32 value);

/* Compute LPASS_CDC_TX5_TX_PATH_CFG0 (TxMacroBase + 0x0684) preserving bit 4 (0x10 -> 0x32). */
UINT32 UkeAudioTx5PathCfg0Value(UINT32 oldValue);

/* Compute LPASS_CDC_TX5_TX_PATH_CFG0 with optional MicHpfBypass (0 -> 0x32, 1 -> 0x22). */
UINT32 UkeAudioTx5PathCfg0ValueEx(UINT32 oldValue, UINT32 hpfBypass);

/* Effective MicHpfBypass selector: 1 only for bypass, else 0. */
UINT32 UkeAudioSelectMicHpfBypass(UINT32 requestedSel);

/* Compute VA_MACRO CDC_VA_TOP_CSR_SWR_MIC_CTL0..2 RMW value: (old & ~0xEE) | 0xCC (DIV1). */
UINT32 UkeAudioVaSwrMicCtlValue(UINT32 oldValue);

typedef struct _UKE_AUDIO_MMIO_RMW {
    UINT32 Offset;
    UINT32 Mask;
    UINT32 Value;
} UKE_AUDIO_MMIO_RMW;

/* OS4 lpass_cdc_tx_macro_mclk_enable (is-used-swr-gpio=0):
 * writes only +0x0000 (|=1), +0x0004 (|=1), and +0x042C (mask 0x7F -> 0x0A);
 * never writes +0x0008 or +0x0090. */
UINT32 UkeAudioBuildTxMacroInitWrites(UKE_AUDIO_MMIO_RMW outWrites[3]);

typedef struct _UKE_AUDIO_PRM_CLOCK {
    UINT32 ClockId;
    UINT32 Hz;
} UKE_AUDIO_PRM_CLOCK;

/* OS4 lpass_cdc_clk_rsc_request_clock / lpass_cdc_va_macro_tx_va_mclk_enable:
 * VA_CORE_CLK (0x307) and TX_CORE_CLK (0x30C) are mutually exclusive; request
 * ONLY TX_CORE_CLK (0x30C @ 19.2 MHz) for TX/VA SWR capture. */
const UKE_AUDIO_PRM_CLOCK *UkeAudioGetPrmCoreClocks(UINT32 *outCount);

/* OS4 wcd939x_enable_req (0x45c4..0x4618) TXD2 clock-edge order:
 * clear 0x3409 bit 6 -> write 0x3411[3:0]=0x05 -> raise 0x3409 bit 6 (0 -> 1). */
UINT32 UkeAudioBuildTxd2EnableWrites(UKE_AUDIO_MICB_WRITE outWrites[3]);

/* Effective MicBias1Order: 0 always valid; 1 or 2 valid only when AMIC1 is selected. */
UINT32 UkeAudioSelectMicBias1Order(UINT32 effectiveMicInputSel, UINT32 requestedOrder);

typedef struct _UKE_AUDIO_MIC_SELECTORS_RAW {
    UINT32 MicMapSel;
    UINT32 MicBiasFix;
    UINT32 MicFrameSel;
    UINT32 MicHCtrlSel;
    UINT32 MicSnapEn;
    UINT32 MicTxfeInit;
    UINT32 MicInputSel;
    UINT32 MicAdc3Gain;
    UINT32 MicBias1Order;
    UINT32 MicHpfBypass;
} UKE_AUDIO_MIC_SELECTORS_RAW;

typedef struct _UKE_AUDIO_MIC_SELECTORS {
    UINT32            MicMapSelRequested;
    UINT32            MicMapSel;
    UINT32            MicMapRejected;
    UKE_AUDIO_MIC_MAP MicMap;

    UINT32            MicBiasFixRequested;
    UINT32            MicBiasFix;
    UINT32            MicBiasFixRejected;

    UINT32            MicFrameSelRequested;
    UINT32            MicFrameSel;
    UINT32            MicFrameRejected;
    UINT32            MicSwrFrameEffective;

    UINT32            MicHCtrlSelRequested;
    UINT32            MicHCtrlSel;
    UINT32            MicHCtrlRejected;

    UINT32            MicSnapEnRequested;
    UINT32            MicSnapEn;
    UINT32            MicSnapRejected;

    UINT32            MicTxfeInitRequested;
    UINT32            MicTxfeInit;
    UINT32            MicTxfeInitRejected;

    UINT32            MicInputSelRequested;
    UINT32            MicInputSel;
    UINT32            MicInputSelRejected;

    UINT32            MicAdc3GainRequested;

    UINT32            MicBias1OrderRequested;
    UINT32            MicBias1Order;
    UINT32            MicBias1OrderRejected;

    UINT32            MicHpfBypassRequested;
    UINT32            MicHpfBypass;
    UINT32            MicHpfBypassRejected;
} UKE_AUDIO_MIC_SELECTORS;

/* Resolve raw registry selector DWORDs fail-closed into effective values and rejection flags. */
void UkeAudioResolveMicSelectors(
    const UKE_AUDIO_MIC_SELECTORS_RAW *raw,
    UKE_AUDIO_MIC_SELECTORS *out
);

/* Return 1 if changing from prev to next requires re-initializing WCD939x / SoundWire / TX5. */
UINT32 UkeAudioMicCodecNeedsReinit(
    const UKE_AUDIO_MIC_SELECTORS *prev,
    const UKE_AUDIO_MIC_SELECTORS *next
);

/* Dynamically refresh selectors only when CapGraphOpen == 0.
 * Returns 1 if refreshed (with *outCodecReinit set), 0 if blocked or invalid args. */
UINT32 UkeAudioRefreshMicSelectors(
    UINT32 capGraphOpen,
    const UKE_AUDIO_MIC_SELECTORS *current,
    const UKE_AUDIO_MIC_SELECTORS_RAW *raw,
    UKE_AUDIO_MIC_SELECTORS *outNext,
    UINT32 *outCodecReinit
);

/* Fill the four installed-module wcd939x_init_reg TXFE read-modify-write
 * updates in module order.  Returns 4 when enabled, 0 when disabled. */
UINT32 UkeAudioBuildMicTxfeWrites(UINT32 micTxfeInit, UKE_AUDIO_MICB_WRITE outWrites[4]);

/* Effective MicInputSel: AMIC3 for 0, AMIC1 for 1, unknown falls back to 0. */
UINT32 UkeAudioSelectMicInput(UINT32 requestedSel);

/* WCD939x PMIC5 VRM rail votes (RPMh VRM raw hardware mode values):
 *   ldob7 (pmxr2230_l7, pmic5-ldo, 1.800 V): 7 = NPM (4 was LPM)
 *   bobb1 (pmxr2230_bob, pmic5-bob, 3.296 V): 2 = AUTO (0=PASS,1=PFM,2=AUTO,3=PWM; 4 was invalid) */
#define UKE_AUDIO_PMIC5_LDO_MODE_NPM        7U
#define UKE_AUDIO_PMIC5_BOB_MODE_AUTO       2U

typedef struct _UKE_AUDIO_WCD_RAIL {
    const char *Name;
    UINT32      Mv;
    UINT32      HasMode;
    UINT32      Mode;
    UINT32      Bit;
} UKE_AUDIO_WCD_RAIL;

const UKE_AUDIO_WCD_RAIL *UkeAudioGetWcdRails(UINT32 *outCount);

/* The board overlay sets ADC3 Volume to 6 at mixer initialization. Other
 * selector values retain the pre-existing gain when enabling the ADC. */
UKE_AUDIO_MICB_WRITE UkeAudioAdc3EnableWrite(UINT32 requestedGain);

/* Fill the AMIC1 + MICBIAS1 read-modify-write updates (0x3128, 0x3022,
 * 0x306B, 0x306C).  Returns 4 when AMIC1 is selected, 0 otherwise. */
UINT32 UkeAudioBuildMicInputWrites(UINT32 micInputSel, UKE_AUDIO_MICB_WRITE outWrites[4]);

/* Opt-in first-enable sequence for ADC3 on AMIC1. Rollback bits follow
 * the register order in UkeAudioEnableMicBias1. */
typedef int (*UKE_MIC_REG_READ)(void *context, UINT16 reg, UINT8 *value);
typedef int (*UKE_MIC_REG_WRITE)(void *context, UINT16 reg, UINT8 value);
typedef struct _UKE_MIC_BIAS_RESULT {
    UINT32 FailedReg;
    UINT32 RollbackPending;
    UINT32 AlreadyPowered;
} UKE_MIC_BIAS_RESULT;

/* 1 = factory precedence, 2 = original .57 order with identical checking. */
int UkeAudioEnableMicBias1(UINT32 order, void *context, UKE_MIC_REG_READ readReg,
                          UKE_MIC_REG_WRITE writeReg, UKE_MIC_BIAS_RESULT *result);

/* =========================================================================
 * AudioReach GPR Packet Definitions (Xiaomi Pad 7 / SM7675 uke)
 * Speakers: SECONDARY_TDM_RX_0 on LPAIF_VA (type=3, idx=0, lane=2, 4x32-bit @ 48 kHz)
 * Mics:     TX_CODEC_DMA_TX_3 on LPAIF_RXTX (type=1, idx=4, 1/2/4-ch @ 48 kHz)
 * ========================================================================= */

#define UKE_AR_APM_IID                  1U
#define UKE_AR_PRM_IID                  2U
#define UKE_AR_MAX_PKT                  512U

#define UKE_AR_OP_GRAPH_OPEN            0x01001000U
#define UKE_AR_OP_GRAPH_PREPARE         0x01001001U
#define UKE_AR_OP_GRAPH_START           0x01001002U
#define UKE_AR_OP_GRAPH_STOP            0x01001003U
#define UKE_AR_OP_GRAPH_CLOSE           0x01001004U
#define UKE_AR_OP_SET_CFG               0x01001006U
#define UKE_AR_OP_MEM_MAP               0x0100100CU
#define UKE_AR_OP_MEM_UNMAP             0x0100100DU
#define UKE_AR_OP_PRM_REQUEST           0x0100100FU
#define UKE_AR_OP_PRM_RELEASE           0x01001010U
#define UKE_AR_OP_MEM_MAP_DONE          0x02001001U
#define UKE_AR_OP_PRM_REQUEST_DONE      0x02001002U
#define UKE_AR_OP_PRM_RELEASE_DONE      0x02001003U
#define UKE_AR_OP_BASIC_RESULT          0x02001005U
#define UKE_AR_OP_WRITE                 0x0400100AU
#define UKE_AR_OP_READ                  0x0400100BU
#define UKE_AR_OP_WRITE_DONE            0x05001004U
#define UKE_AR_OP_READ_DONE             0x05001005U

#define UKE_AR_MOD_WR_SHMEM             0x07001000U
#define UKE_AR_MOD_RD_SHMEM             0x07001001U
#define UKE_AR_MOD_PCM_CNV              0x07001003U
#define UKE_AR_MOD_PCM_ENC              0x07001004U
#define UKE_AR_MOD_PCM_DEC              0x07001005U
#define UKE_AR_MOD_TDM_SINK             0x0700100EU
#define UKE_AR_MOD_MFC                  0x07001015U
#define UKE_AR_MOD_CODEC_DMA_SRC        0x07001024U

/* Subgraph & Module Instance IDs matching POCO-Pad-X1.conf & POCO-Pad-X1-Microphone-Capture.conf */
#define UKE_AR_SG_SPK_STREAM            0x4011U
#define UKE_AR_SG_SPK_DEVICE            0x4012U
#define UKE_AR_CONT_SPK_STREAM          0x5011U
#define UKE_AR_CONT_SPK_DEVICE          0x5012U
#define UKE_AR_IID_SPK_SHMEM            0x6011U
#define UKE_AR_IID_SPK_DEC              0x6012U
#define UKE_AR_IID_SPK_CNV              0x6013U
#define UKE_AR_IID_SPK_TDM              0x6111U

#define UKE_AR_SG_MIC_STREAM            0x4021U
#define UKE_AR_SG_MIC_DEVICE            0x4022U
#define UKE_AR_CONT_MIC_STREAM          0x5021U
#define UKE_AR_CONT_MIC_DEVICE          0x5022U
#define UKE_AR_IID_MIC_DMA              0x6211U
#define UKE_AR_IID_MIC_MFC              0x6201U
#define UKE_AR_IID_MIC_CNV              0x6202U
#define UKE_AR_IID_MIC_ENC              0x6203U
#define UKE_AR_IID_MIC_SHMEM            0x6204U

/* PRM Clocks & HW Votes (SM7675 LPASS) */
#define UKE_AR_CLK_VA_CORE_MCLK         0x307U
#define UKE_AR_CLK_TX_CORE_MCLK         0x30CU
#define UKE_AR_HW_MACRO                 1U
#define UKE_AR_HW_DCODEC                2U

typedef struct _UKE_AR_ANSWER {
    UINT32 Opcode;
    UINT32 Token;
    UINT32 SrcPort;
    UINT32 ResultOpcode;
    UINT32 Status;
    UINT32 Handle;
    UINT64 Address;
    UINT32 DataBytes;
    UINT32 TimestampLow;
} UKE_AR_ANSWER;

/* Match command responses separately from asynchronous READ/WRITE completions.
 * Callers still check DSP Status. A successful map requires a nonzero handle. */
int UkeArReplyMatches(UINT32 opcode, const UKE_AR_ANSWER *answer);

typedef enum _UKE_AUDIO_GRAPH_STAGE {
    UkeGraphClosed,
    UkeGraphDeviceOpen,
    UkeGraphStreamOpen,
    UkeGraphDeviceStarted,
    UkeGraphStreamStarted
} UKE_AUDIO_GRAPH_STAGE;

typedef struct _UKE_AUDIO_GRAPH_CMD {
    UINT32 Opcode;
    UINT32 Subgraph;
} UKE_AUDIO_GRAPH_CMD;

#define UKE_AUDIO_GRAPH_STEPS 4U
UINT32 UkeAudioGraphCleanupPlan(UKE_AUDIO_GRAPH_STAGE stage, UINT32 device, UINT32 stream,
                                UKE_AUDIO_GRAPH_CMD plan[UKE_AUDIO_GRAPH_STEPS]);

#define UKE_AUDIO_DMA_RING_CHUNKS 8U
typedef struct _UKE_AUDIO_DMA_PENDING {
    UINT32 Mask;
    UINT32 Tokens[UKE_AUDIO_DMA_RING_CHUNKS];
} UKE_AUDIO_DMA_PENDING;

void UkeAudioSubmitSlot(UKE_AUDIO_DMA_PENDING *pending, UINT32 slot, UINT32 token);
int UkeAudioCompleteSlot(UKE_AUDIO_DMA_PENDING *pending, UINT64 base, UINT32 stride,
                         UINT32 handle, const UKE_AR_ANSWER *answer);

/* =========================================================================
 * Public Pure-C API
 * ========================================================================= */

UINT16 UkeFs19xxCrc16(const UINT8 *data, UINT32 len);

UINT32 UkeFs19xxParsePreset(
    const UINT8 *fwData,
    UINT32 fwSize,
    UKE_FS19XX_PRESET_TABLE *outTable
);

/* Scale Windows volume [0..100] -> FS19xx register value [0..UKE_FS19XX_VOL_DEFAULT] */
UINT16 UkeFs19xxScaleVolumeReg(UINT32 percent, UINT32 muted);

/* Map relative Windows mic hardware gain [-36..+6 dB] around OS4 +18 dB -> LPASS TX5_TX_VOL_CTL (0x068C) */
UINT32 UkeAudioMicTx5VolRegFromGainDb(INT32 relGainDb);

#define UKE_AUDIO_DSP_EQ_STAGES         8U
#define UKE_AUDIO_DSP_XTC_RING          16U
#define UKE_AUDIO_DSP_XTC_DELAY_40CM    7U      /* 145.8 us @ 48 kHz -> 30-50 cm perpendicular center sweet spot */

typedef struct _UKE_AUDIO_DSP_STATE {
    INT64  EqZ1[UKE_AUDIO_DSP_EQ_STAGES][2];    /* 8-band acoustic EQ [stage][L/R] */
    INT64  EqZ2[UKE_AUDIO_DSP_EQ_STAGES][2];
    INT64  XtcHpZ1[2];                          /* 420 Hz HPF for band-limited RACE crosstalk cancellation */
    INT64  XtcHpZ2[2];
    INT64  XtcLpZ1[2];                          /* 3400 Hz LPF for band-limited RACE crosstalk cancellation */
    INT64  XtcLpZ2[2];
    INT64  VbassLpZ1[2];                        /* 150 Hz LPF for psychoacoustic harmonic bass extension */
    INT64  VbassLpZ2[2];
    INT64  VbassEnvQ16L;                        /* Smooth slow-release peak envelope (Q16) for harmonic purity */
    INT64  VbassEnvQ16R;
    INT32  VbassDcQ8L;                          /* 1-pole DC blocker (Q8 precision) for harmonic bass */
    INT32  VbassDcQ8R;
    INT32  VbassLp2Q8L;                         /* ~450 Hz 1-pole LPF (Q8 precision) suppressing upper harmonics */
    INT32  VbassLp2Q8R;
    INT32  XtcRingL[UKE_AUDIO_DSP_XTC_RING];    /* Recursive RACE delay line (L) */
    INT32  XtcRingR[UKE_AUDIO_DSP_XTC_RING];    /* Recursive RACE delay line (R) */
    UINT32 XtcPos;
    INT32  VertLpL;                             /* Top/Bottom vertical focus 1-pole crossover state */
    INT32  VertLpR;
    UINT32 FadeStep;                            /* 0..128 click-free 2.67 ms startup fade-in */
    UINT32 VolumePct;                           /* 0..100 for dynamic Fletcher-Munson loudness contour */
} UKE_AUDIO_DSP_STATE;

void UkeAudioDspReset(UKE_AUDIO_DSP_STATE *state);

/* Stereo (2ch S16_LE) -> Quad (4ch S16_LE) upmix + clean-room 4-speaker acoustic DSP */
void UkeAudioStereoToQuadDspS16(
    const INT16 *srcStereo,
    INT16 *dstQuad,
    UINT32 frames,
    UKE_AUDIO_DSP_STATE *state
);

void UkeAudioRampToSilenceS16(INT16 *dstQuad, UINT32 frames, const INT16 lastQuad[4]);

void UkeAudioStereoToQuadS16(
    const INT16 *srcStereo,
    INT16 *dstQuad,
    UINT32 frames
);

/* Raw capture-chunk diagnostics: zero/non-zero counts, min/max, first two pairs. */
typedef struct _UKE_AUDIO_PCM_STATS {
    UINT32 Samples;
    UINT32 ZeroSamples;
    UINT32 NonZeroSamples;
    INT32  MinSample;
    INT32  MaxSample;
    UINT32 FirstPair;   /* sample[0] low 16, sample[1] high 16 */
    UINT32 SecondPair;  /* sample[2] low 16, sample[3] high 16 */
} UKE_AUDIO_PCM_STATS;

void UkeAudioAnalyzePcmChunk(
    const INT16 *samples,
    UINT32 count,
    UKE_AUDIO_PCM_STATS *stats
);

/* .50 capture-map selection.  Unknown selectors are rejected: the effective
 * selector falls back to the default (0) and the map is the .42/.49 tuple.
 * The return value is the effective selector; outMap may be NULL. */
UINT32 UkeAudioSelectMicMap(UINT32 requestedSel, UKE_AUDIO_MIC_MAP *outMap);

/* Effective MicBiasFix selector: 1 only for the vendor value, else 0. */
UINT32 UkeAudioSelectMicBiasFix(UINT32 requestedFix);

/* Effective MicFrameSel selector: 1 only for the vendor value, else 0. */
UINT32 UkeAudioSelectMicFrame(UINT32 requestedSel);

/* Effective MicHCtrlSel selector: 1 only for the skip value, else 0. */
UINT32 UkeAudioSelectMicHCtrl(UINT32 requestedSel);

/* Register arithmetic shared by the driver and the host test. */
UINT32 UkeAudioMicSlaveBankBase(UINT32 slavePort, UINT32 bank);   /* 0x0120 + 0x100*port + 0x10*bank */
UINT32 UkeAudioMicMasterBankBase(UINT32 masterPort, UINT32 bank); /* 0x1024 + 0x100*port + 0x40*bank */
UINT32 UkeAudioMicMasterPortValue(const UKE_AUDIO_MIC_MAP *map);  /* (mask<<24)|(offset<<8)|interval */

/* Fill the two MICB3 TEST_CTL updates for the selected bias fix; returns count. */
UINT32 UkeAudioBuildMicBiasWrites(UINT32 micBiasFix, UKE_AUDIO_MICB_WRITE outWrites[2]);

/* AudioReach GPR builders (returns encoded packet length or 0 on error) */
UINT32 UkeArOpenSpeakerDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token);
UINT32 UkeArConfigSpeakerDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels);
UINT32 UkeArOpenPlaybackStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token);
UINT32 UkeArConfigPlaybackStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels);
UINT32 UkeArConfigPlaybackShmem(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels);

UINT32 UkeArOpenMicDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token);
UINT32 UkeArConfigMicDevice(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels, UINT32 chMask);
UINT32 UkeArOpenCaptureStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token);
UINT32 UkeArConfigCaptureStream(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 rate, UINT16 bits, UINT16 channels);

UINT32 UkeArGraphCmd(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 opcode, UINT32 sgId);
UINT32 UkeArMemMap(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 bytes);
UINT32 UkeArMemUnmap(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 handle);
UINT32 UkeArWriteBuf(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 handle, UINT32 bytes);
UINT32 UkeArReadBuf(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT64 physAddr, UINT32 handle, UINT32 bytes);
UINT32 UkeArPrmClock(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 clockId, UINT32 hz);
UINT32 UkeArPrmVote(UINT8 *out, UINT32 cap, UINT32 port, UINT32 token, UINT32 block, UINT32 enable);
int    UkeArParseAnswer(const UINT8 *inBuf, UINT32 inLen, UKE_AR_ANSWER *outAns);

/* Relative wait in the caller's units, zero if the absolute deadline is due. */
static inline INT64 UkeAudioRemainingTicks(UINT64 Now, UINT64 Start, UINT64 Interval)
{
    UINT64 elapsed = Now - Start;
    return elapsed >= Interval ? 0 : -(INT64)(Interval - elapsed);
}

#ifdef __cplusplus
}
#endif
