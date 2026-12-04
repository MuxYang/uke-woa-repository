// SPDX-License-Identifier: MIT
#pragma once

/*
 * uke_camera_isp.h - Pure-C, zero-float, host-testable RAW10 -> NV12 ISP
 * and integer AE/AWB controller for Xiaomi Pad 7 (OV13B10 Rear + OV08D10 Front).
 *
 * Pipeline per frame (100% integer, L1-cache friendly):
 *   1. Copy 4 RAW10 input rows from MmNonCached DMA buffer into a cached
 *      scratch buffer via burst copies (never byte-by-byte from MmNonCached).
 *   2. Unpack MIPI Packed RAW10 (5 bytes -> 4 x 10-bit RGGB pixels) starting at
 *      4-pixel-aligned CropX and even CropY to preserve RGGB phase.
 *   3. Subtract 10-bit black level (BLC = 64), apply Q8 AWB gains (R, G, B),
 *      and map through a 1024-entry IEC 61966-2-1 sRGB gamma LUT.
 *   4. Convert 2x2 output pixels directly into BT.601 studio-swing NV12
 *      (full-res Y plane + 2x2 averaged interleaved UV plane).
 *   5. Accumulate 8x8-decimated (sumR, sumG, sumB, sumY) for 10 Hz damped
 *      AE (exposure lines first, then analog gain) and Gray-World AWB.
 */

#include "uke_camera_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Rear OV13B10 Mode 2 (2104x1184, stride=2640) -> 1024x576 NV12 (16:9) */
#define UKE_ISP_REAR_SRC_W          2104U
#define UKE_ISP_REAR_SRC_H          1184U
#define UKE_ISP_REAR_SRC_STRIDE     2640U
#define UKE_ISP_REAR_CROP_X         28U      /* multiple of 4 (28/4*5 = 35 B) */
#define UKE_ISP_REAR_CROP_Y         16U      /* even -> preserves RGGB */
#define UKE_ISP_REAR_OUT_W          1024U
#define UKE_ISP_REAR_OUT_H          576U
#define UKE_ISP_REAR_NV12_BYTES     (UKE_ISP_REAR_OUT_W * UKE_ISP_REAR_OUT_H * 3U / 2U) /* 884,736 B */
#define UKE_ISP_REAR_DMA_BYTES      (UKE_ISP_REAR_SRC_STRIDE * UKE_ISP_REAR_SRC_H)      /* 3,125,760 B */

/* Front OV08D10 Mode 0 (3264x2448, stride=4080) -> 1600x1200 NV12 (4:3) */
#define UKE_ISP_FRONT_SRC_W         3264U
#define UKE_ISP_FRONT_SRC_H         2448U
#define UKE_ISP_FRONT_SRC_STRIDE    4080U
#define UKE_ISP_FRONT_CROP_X        32U      /* multiple of 4 (32/4*5 = 40 B) */
#define UKE_ISP_FRONT_CROP_Y        24U      /* even -> preserves RGGB */
#define UKE_ISP_FRONT_OUT_W         1600U
#define UKE_ISP_FRONT_OUT_H         1200U
#define UKE_ISP_FRONT_NV12_BYTES    (UKE_ISP_FRONT_OUT_W * UKE_ISP_FRONT_OUT_H * 3U / 2U) /* 2,880,000 B */
#define UKE_ISP_FRONT_DMA_BYTES     (UKE_ISP_FRONT_SRC_STRIDE * UKE_ISP_FRONT_SRC_H)      /* 9,987,840 B */

#define UKE_ISP_MAX_ROW_SCRATCH     (4U * UKE_ISP_FRONT_SRC_STRIDE) /* 16,320 B */
#define UKE_ISP_BLACK_LEVEL_10B     64U

/* Sensor exposure / gain limits (30 fps) */
#define UKE_ISP_REAR_EXP_MIN        8U
#define UKE_ISP_REAR_EXP_MAX        3100U    /* VTS = 0x0C7C = 3196 */
#define UKE_ISP_REAR_EXP_INIT       1800U
#define UKE_ISP_REAR_GAIN_MIN       0x0080U  /* 1.0x (1/128 units) */
#define UKE_ISP_REAR_GAIN_MAX       0x07C0U  /* 15.5x */
#define UKE_ISP_REAR_GAIN_INIT      0x0200U  /* 4.0x */

#define UKE_ISP_FRONT_EXP_MIN       4U
#define UKE_ISP_FRONT_EXP_MAX       2480U    /* FLL = 2504 */
#define UKE_ISP_FRONT_EXP_INIT      2400U
#define UKE_ISP_FRONT_GAIN_MIN      0x0010U  /* 1.0x (1/16 units) */
#define UKE_ISP_FRONT_GAIN_MAX      0x00F8U  /* 15.5x */
#define UKE_ISP_FRONT_GAIN_INIT     0x0048U  /* 4.5x */

typedef struct _UKE_ISP_GEOM {
    uke_u32 SrcWidth;
    uke_u32 SrcHeight;
    uke_u32 SrcStride;
    uke_u32 CropX;
    uke_u32 CropY;
    uke_u32 OutWidth;
    uke_u32 OutHeight;
    uke_u32 BlackLevel;
} UKE_ISP_GEOM;

typedef struct _UKE_ISP_STATS {
    uke_u64 SumR;
    uke_u64 SumG;
    uke_u64 SumB;
    uke_u64 SumY;
    uke_u32 SampleCount;
    uke_u32 MeanY;
} UKE_ISP_STATS;

typedef struct _UKE_ISP_STATE {
    uke_u32 IsFront;
    uke_u32 FrameIndex;

    /* Q8 channel gains (256 = 1.0x) */
    uke_u32 RGainQ8;
    uke_u32 GGainQ8;
    uke_u32 BGainQ8;

    /* Current sensor exposure/gain registers */
    uke_u32 ExpLines;
    uke_u32 GainReg;

    /* User / FrameServer controls */
    uke_i32 BrightnessOffset; /* [-50..+50], added to target luma 118 */
    uke_u32 AwbAuto;          /* 1 = Gray-World AWB, 0 = manual WB Kelvin */
    uke_u32 ManualWbKelvin;   /* [2800..6500], default 5000 */
    uke_u32 AeAuto;           /* 1 = Auto Exposure, 0 = manual exposure EV */
    uke_i32 ManualExpEv;      /* [-11..-1], log2(sec) */
} UKE_ISP_STATE;

void UkeIspGetRearGeom(UKE_ISP_GEOM *outGeom);
void UkeIspGetFrontGeom(UKE_ISP_GEOM *outGeom);
void UkeIspStateInit(UKE_ISP_STATE *st, uke_u32 isFront);

/*
 * Convert one packed MIPI RAW10 frame (RGGB) to BT.601 NV12.
 *   rowScratch must point to at least (4 * geom->SrcStride) bytes of cached memory.
 *   dstNv12 must point to at least (geom->OutWidth * geom->OutHeight * 3 / 2) bytes.
 * Returns 1 on success, 0 on invalid arguments.
 */
int UkeIspConvertRaw10ToNv12(
    const UKE_ISP_GEOM *geom,
    const volatile uke_u8 *srcRaw10,
    uke_u8 *rowScratch,
    uke_u8 *dstNv12,
    const UKE_ISP_STATE *st,
    UKE_ISP_STATS *outStats
);

/*
 * Update damped AWB gains and (every 3rd frame) damped AE exposure/gain.
 * Sets *outAeChanged = 1 when new sensor exposure/gain registers should be written.
 */
void UkeIspUpdateAeAwb(
    UKE_ISP_STATE *st,
    const UKE_ISP_STATS *stats,
    uke_u32 *outExpLines,
    uke_u32 *outGainReg,
    int *outAeChanged
);

/* Expose 1024-entry sRGB LUT for host unit tests */
uke_u8 UkeIspSrgbLutLookup(uke_u32 val10);

#ifdef __cplusplus
}
#endif
