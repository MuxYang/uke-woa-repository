/* SPDX-License-Identifier: MIT */
/*
 * uke_camera_isp.c - Pure-C, zero-float, host-testable RAW10 -> NV12 ISP
 * and integer AE/AWB controller for Xiaomi Pad 7 (OV13B10 Rear + OV08D10 Front).
 */

#include "uke_camera_isp.h"

#ifdef UKE_KERNEL_BUILD
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#pragma warning(pop)
#define UKE_ISP_COPY_ROW(dst, src, n) RtlCopyMemory((dst), (const void *)(ULONG_PTR)(src), (SIZE_T)(n))
#else
#include <string.h>
#include <stdint.h>
#define UKE_ISP_COPY_ROW(dst, src, n) memcpy((dst), (const void *)(uintptr_t)(src), (size_t)(n))
#endif

/* Exact 1024-entry IEC 61966-2-1 sRGB gamma LUT: round(255 * sRGB(i / 1023)) */
static const uke_u8 g_UkeIspSrgbLut[1024] = {
      0U,   3U,   6U,  10U,  13U,  15U,  18U,  20U,  22U,  23U,  25U,  27U,  28U,  30U,  31U,  32U,
     34U,  35U,  36U,  37U,  38U,  39U,  40U,  41U,  42U,  43U,  44U,  45U,  46U,  47U,  48U,  49U,
     49U,  50U,  51U,  52U,  53U,  53U,  54U,  55U,  56U,  56U,  57U,  58U,  58U,  59U,  60U,  61U,
     61U,  62U,  62U,  63U,  64U,  64U,  65U,  66U,  66U,  67U,  67U,  68U,  68U,  69U,  70U,  70U,
     71U,  71U,  72U,  72U,  73U,  73U,  74U,  74U,  75U,  76U,  76U,  77U,  77U,  78U,  78U,  79U,
     79U,  79U,  80U,  80U,  81U,  81U,  82U,  82U,  83U,  83U,  84U,  84U,  85U,  85U,  85U,  86U,
     86U,  87U,  87U,  88U,  88U,  88U,  89U,  89U,  90U,  90U,  91U,  91U,  91U,  92U,  92U,  93U,
     93U,  93U,  94U,  94U,  95U,  95U,  95U,  96U,  96U,  97U,  97U,  97U,  98U,  98U,  98U,  99U,
     99U,  99U, 100U, 100U, 101U, 101U, 101U, 102U, 102U, 102U, 103U, 103U, 103U, 104U, 104U, 104U,
    105U, 105U, 106U, 106U, 106U, 107U, 107U, 107U, 108U, 108U, 108U, 109U, 109U, 109U, 110U, 110U,
    110U, 110U, 111U, 111U, 111U, 112U, 112U, 112U, 113U, 113U, 113U, 114U, 114U, 114U, 115U, 115U,
    115U, 115U, 116U, 116U, 116U, 117U, 117U, 117U, 118U, 118U, 118U, 118U, 119U, 119U, 119U, 120U,
    120U, 120U, 121U, 121U, 121U, 121U, 122U, 122U, 122U, 123U, 123U, 123U, 123U, 124U, 124U, 124U,
    125U, 125U, 125U, 125U, 126U, 126U, 126U, 126U, 127U, 127U, 127U, 128U, 128U, 128U, 128U, 129U,
    129U, 129U, 129U, 130U, 130U, 130U, 130U, 131U, 131U, 131U, 131U, 132U, 132U, 132U, 133U, 133U,
    133U, 133U, 134U, 134U, 134U, 134U, 135U, 135U, 135U, 135U, 136U, 136U, 136U, 136U, 137U, 137U,
    137U, 137U, 138U, 138U, 138U, 138U, 138U, 139U, 139U, 139U, 139U, 140U, 140U, 140U, 140U, 141U,
    141U, 141U, 141U, 142U, 142U, 142U, 142U, 143U, 143U, 143U, 143U, 143U, 144U, 144U, 144U, 144U,
    145U, 145U, 145U, 145U, 146U, 146U, 146U, 146U, 146U, 147U, 147U, 147U, 147U, 148U, 148U, 148U,
    148U, 148U, 149U, 149U, 149U, 149U, 150U, 150U, 150U, 150U, 150U, 151U, 151U, 151U, 151U, 152U,
    152U, 152U, 152U, 152U, 153U, 153U, 153U, 153U, 153U, 154U, 154U, 154U, 154U, 155U, 155U, 155U,
    155U, 155U, 156U, 156U, 156U, 156U, 156U, 157U, 157U, 157U, 157U, 157U, 158U, 158U, 158U, 158U,
    158U, 159U, 159U, 159U, 159U, 159U, 160U, 160U, 160U, 160U, 160U, 161U, 161U, 161U, 161U, 161U,
    162U, 162U, 162U, 162U, 162U, 163U, 163U, 163U, 163U, 163U, 164U, 164U, 164U, 164U, 164U, 165U,
    165U, 165U, 165U, 165U, 166U, 166U, 166U, 166U, 166U, 167U, 167U, 167U, 167U, 167U, 168U, 168U,
    168U, 168U, 168U, 168U, 169U, 169U, 169U, 169U, 169U, 170U, 170U, 170U, 170U, 170U, 171U, 171U,
    171U, 171U, 171U, 171U, 172U, 172U, 172U, 172U, 172U, 173U, 173U, 173U, 173U, 173U, 173U, 174U,
    174U, 174U, 174U, 174U, 175U, 175U, 175U, 175U, 175U, 175U, 176U, 176U, 176U, 176U, 176U, 177U,
    177U, 177U, 177U, 177U, 177U, 178U, 178U, 178U, 178U, 178U, 178U, 179U, 179U, 179U, 179U, 179U,
    179U, 180U, 180U, 180U, 180U, 180U, 181U, 181U, 181U, 181U, 181U, 181U, 182U, 182U, 182U, 182U,
    182U, 182U, 183U, 183U, 183U, 183U, 183U, 183U, 184U, 184U, 184U, 184U, 184U, 184U, 185U, 185U,
    185U, 185U, 185U, 185U, 186U, 186U, 186U, 186U, 186U, 186U, 187U, 187U, 187U, 187U, 187U, 187U,
    188U, 188U, 188U, 188U, 188U, 188U, 189U, 189U, 189U, 189U, 189U, 189U, 190U, 190U, 190U, 190U,
    190U, 190U, 191U, 191U, 191U, 191U, 191U, 191U, 191U, 192U, 192U, 192U, 192U, 192U, 192U, 193U,
    193U, 193U, 193U, 193U, 193U, 194U, 194U, 194U, 194U, 194U, 194U, 194U, 195U, 195U, 195U, 195U,
    195U, 195U, 196U, 196U, 196U, 196U, 196U, 196U, 197U, 197U, 197U, 197U, 197U, 197U, 197U, 198U,
    198U, 198U, 198U, 198U, 198U, 199U, 199U, 199U, 199U, 199U, 199U, 199U, 200U, 200U, 200U, 200U,
    200U, 200U, 200U, 201U, 201U, 201U, 201U, 201U, 201U, 202U, 202U, 202U, 202U, 202U, 202U, 202U,
    203U, 203U, 203U, 203U, 203U, 203U, 203U, 204U, 204U, 204U, 204U, 204U, 204U, 204U, 205U, 205U,
    205U, 205U, 205U, 205U, 206U, 206U, 206U, 206U, 206U, 206U, 206U, 207U, 207U, 207U, 207U, 207U,
    207U, 207U, 208U, 208U, 208U, 208U, 208U, 208U, 208U, 209U, 209U, 209U, 209U, 209U, 209U, 209U,
    210U, 210U, 210U, 210U, 210U, 210U, 210U, 211U, 211U, 211U, 211U, 211U, 211U, 211U, 212U, 212U,
    212U, 212U, 212U, 212U, 212U, 212U, 213U, 213U, 213U, 213U, 213U, 213U, 213U, 214U, 214U, 214U,
    214U, 214U, 214U, 214U, 215U, 215U, 215U, 215U, 215U, 215U, 215U, 216U, 216U, 216U, 216U, 216U,
    216U, 216U, 216U, 217U, 217U, 217U, 217U, 217U, 217U, 217U, 218U, 218U, 218U, 218U, 218U, 218U,
    218U, 219U, 219U, 219U, 219U, 219U, 219U, 219U, 219U, 220U, 220U, 220U, 220U, 220U, 220U, 220U,
    221U, 221U, 221U, 221U, 221U, 221U, 221U, 221U, 222U, 222U, 222U, 222U, 222U, 222U, 222U, 222U,
    223U, 223U, 223U, 223U, 223U, 223U, 223U, 224U, 224U, 224U, 224U, 224U, 224U, 224U, 224U, 225U,
    225U, 225U, 225U, 225U, 225U, 225U, 225U, 226U, 226U, 226U, 226U, 226U, 226U, 226U, 227U, 227U,
    227U, 227U, 227U, 227U, 227U, 227U, 228U, 228U, 228U, 228U, 228U, 228U, 228U, 228U, 229U, 229U,
    229U, 229U, 229U, 229U, 229U, 229U, 230U, 230U, 230U, 230U, 230U, 230U, 230U, 230U, 231U, 231U,
    231U, 231U, 231U, 231U, 231U, 231U, 232U, 232U, 232U, 232U, 232U, 232U, 232U, 232U, 233U, 233U,
    233U, 233U, 233U, 233U, 233U, 233U, 234U, 234U, 234U, 234U, 234U, 234U, 234U, 234U, 235U, 235U,
    235U, 235U, 235U, 235U, 235U, 235U, 236U, 236U, 236U, 236U, 236U, 236U, 236U, 236U, 236U, 237U,
    237U, 237U, 237U, 237U, 237U, 237U, 237U, 238U, 238U, 238U, 238U, 238U, 238U, 238U, 238U, 239U,
    239U, 239U, 239U, 239U, 239U, 239U, 239U, 239U, 240U, 240U, 240U, 240U, 240U, 240U, 240U, 240U,
    241U, 241U, 241U, 241U, 241U, 241U, 241U, 241U, 241U, 242U, 242U, 242U, 242U, 242U, 242U, 242U,
    242U, 243U, 243U, 243U, 243U, 243U, 243U, 243U, 243U, 243U, 244U, 244U, 244U, 244U, 244U, 244U,
    244U, 244U, 245U, 245U, 245U, 245U, 245U, 245U, 245U, 245U, 245U, 246U, 246U, 246U, 246U, 246U,
    246U, 246U, 246U, 246U, 247U, 247U, 247U, 247U, 247U, 247U, 247U, 247U, 248U, 248U, 248U, 248U,
    248U, 248U, 248U, 248U, 248U, 249U, 249U, 249U, 249U, 249U, 249U, 249U, 249U, 249U, 250U, 250U,
    250U, 250U, 250U, 250U, 250U, 250U, 250U, 251U, 251U, 251U, 251U, 251U, 251U, 251U, 251U, 251U,
    252U, 252U, 252U, 252U, 252U, 252U, 252U, 252U, 252U, 253U, 253U, 253U, 253U, 253U, 253U, 253U,
    253U, 253U, 254U, 254U, 254U, 254U, 254U, 254U, 254U, 254U, 254U, 255U, 255U, 255U, 255U, 255U
};

static uke_u32 UkeIspClampU32(uke_u32 v, uke_u32 lo, uke_u32 hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uke_u8 UkeIspClampByte(uke_i32 v, uke_i32 lo, uke_i32 hi)
{
    if (v < lo) return (uke_u8)lo;
    if (v > hi) return (uke_u8)hi;
    return (uke_u8)v;
}

uke_u8 UkeIspSrgbLutLookup(uke_u32 val10)
{
    return (val10 >= 1023U) ? 255U : g_UkeIspSrgbLut[val10];
}

void UkeIspGetRearGeom(UKE_ISP_GEOM *outGeom)
{
    if (outGeom == 0) {
        return;
    }
    outGeom->SrcWidth   = UKE_ISP_REAR_SRC_W;
    outGeom->SrcHeight  = UKE_ISP_REAR_SRC_H;
    outGeom->SrcStride  = UKE_ISP_REAR_SRC_STRIDE;
    outGeom->CropX      = UKE_ISP_REAR_CROP_X;
    outGeom->CropY      = UKE_ISP_REAR_CROP_Y;
    outGeom->OutWidth   = UKE_ISP_REAR_OUT_W;
    outGeom->OutHeight  = UKE_ISP_REAR_OUT_H;
    outGeom->BlackLevel = UKE_ISP_BLACK_LEVEL_10B;
}

void UkeIspGetFrontGeom(UKE_ISP_GEOM *outGeom)
{
    if (outGeom == 0) {
        return;
    }
    outGeom->SrcWidth   = UKE_ISP_FRONT_SRC_W;
    outGeom->SrcHeight  = UKE_ISP_FRONT_SRC_H;
    outGeom->SrcStride  = UKE_ISP_FRONT_SRC_STRIDE;
    outGeom->CropX      = UKE_ISP_FRONT_CROP_X;
    outGeom->CropY      = UKE_ISP_FRONT_CROP_Y;
    outGeom->OutWidth   = UKE_ISP_FRONT_OUT_W;
    outGeom->OutHeight  = UKE_ISP_FRONT_OUT_H;
    outGeom->BlackLevel = UKE_ISP_BLACK_LEVEL_10B;
}

int UkeIspGetGeomForFormat(
    uke_u32 isFront,
    uke_u32 outWidth,
    uke_u32 outHeight,
    UKE_ISP_GEOM *outGeom,
    uke_u32 *outSensorMode
)
{
    if (outGeom == 0 || outSensorMode == 0) {
        return 0;
    }
    outGeom->BlackLevel = UKE_ISP_BLACK_LEVEL_10B;
    if (isFront == 0U) {
        if (outWidth == UKE_ISP_REAR_2048_OUT_W && outHeight == UKE_ISP_REAR_2048_OUT_H) {
            outGeom->SrcWidth  = UKE_ISP_REAR_M0_SRC_W;
            outGeom->SrcHeight = UKE_ISP_REAR_M0_SRC_H;
            outGeom->SrcStride = UKE_ISP_REAR_M0_SRC_STRIDE;
            outGeom->CropX     = 56U;
            outGeom->CropY     = 24U;
            outGeom->OutWidth  = outWidth;
            outGeom->OutHeight = outHeight;
            *outSensorMode     = 0U;
            return 1;
        }
        if (outWidth == UKE_ISP_REAR_1080P_OUT_W && outHeight == UKE_ISP_REAR_1080P_OUT_H) {
            outGeom->SrcWidth  = UKE_ISP_REAR_M1_SRC_W;
            outGeom->SrcHeight = UKE_ISP_REAR_M1_SRC_H;
            outGeom->SrcStride = UKE_ISP_REAR_M1_SRC_STRIDE;
            outGeom->CropX     = 184U;
            outGeom->CropY     = 96U;
            outGeom->OutWidth  = outWidth;
            outGeom->OutHeight = outHeight;
            *outSensorMode     = 1U;
            return 1;
        }
        if (outWidth == UKE_ISP_REAR_720P_OUT_W && outHeight == UKE_ISP_REAR_720P_OUT_H) {
            outGeom->SrcWidth  = UKE_ISP_REAR_M1_SRC_W;
            outGeom->SrcHeight = UKE_ISP_REAR_M1_SRC_H;
            outGeom->SrcStride = UKE_ISP_REAR_M1_SRC_STRIDE;
            outGeom->CropX     = 824U;
            outGeom->CropY     = 456U;
            outGeom->OutWidth  = outWidth;
            outGeom->OutHeight = outHeight;
            *outSensorMode     = 1U;
            return 1;
        }
        if (outWidth == UKE_ISP_REAR_OUT_W && outHeight == UKE_ISP_REAR_OUT_H) {
            UkeIspGetRearGeom(outGeom);
            *outSensorMode = 2U;
            return 1;
        }
        return 0;
    } else {
        if (outWidth == UKE_ISP_FRONT_OUT_W && outHeight == UKE_ISP_FRONT_OUT_H) {
            UkeIspGetFrontGeom(outGeom);
            *outSensorMode = 0U;
            return 1;
        }
        if (outWidth == UKE_ISP_FRONT_900P_OUT_W && outHeight == UKE_ISP_FRONT_900P_OUT_H) {
            outGeom->SrcWidth  = UKE_ISP_FRONT_M1_SRC_W;
            outGeom->SrcHeight = UKE_ISP_FRONT_M1_SRC_H;
            outGeom->SrcStride = UKE_ISP_FRONT_M1_SRC_STRIDE;
            outGeom->CropX     = 32U;
            outGeom->CropY     = 18U;
            outGeom->OutWidth  = outWidth;
            outGeom->OutHeight = outHeight;
            *outSensorMode     = 1U;
            return 1;
        }
        if (outWidth == UKE_ISP_FRONT_720P_OUT_W && outHeight == UKE_ISP_FRONT_720P_OUT_H) {
            outGeom->SrcWidth  = UKE_ISP_FRONT_M1_SRC_W;
            outGeom->SrcHeight = UKE_ISP_FRONT_M1_SRC_H;
            outGeom->SrcStride = UKE_ISP_FRONT_M1_SRC_STRIDE;
            outGeom->CropX     = 352U;
            outGeom->CropY     = 198U;
            outGeom->OutWidth  = outWidth;
            outGeom->OutHeight = outHeight;
            *outSensorMode     = 1U;
            return 1;
        }
        return 0;
    }
}

void UkeIspStateInit(UKE_ISP_STATE *st, uke_u32 isFront)
{
    if (st == 0) {
        return;
    }
    st->IsFront          = (isFront != 0U) ? 1U : 0U;
    st->FrameIndex       = 0U;
    /* Natural CMOS RGGB starting gains (~1.5x R, 1.0x G, ~1.6x B) before Gray-World settles */
    st->RGainQ8          = 384U;
    st->GGainQ8          = 256U;
    st->BGainQ8          = 416U;
    st->ExpLines         = (isFront != 0U) ? UKE_ISP_FRONT_EXP_INIT  : UKE_ISP_REAR_EXP_INIT;
    st->GainQ8          = (isFront != 0U) ? UKE_ISP_FRONT_GAIN_INIT : UKE_ISP_REAR_GAIN_INIT;
    st->BrightnessOffset = 0;
    st->AwbAuto          = 1U;
    st->ManualWbKelvin   = 5000U;
    st->AeAuto           = 1U;
    st->ManualExpEv      = UKE_ISP_EXPOSURE_LOG2_MAX;
}

static __inline uke_u32 UkeIspApplyBlcAndGain(uke_u32 raw10, uke_u32 blc, uke_u32 gainQ8)
{
    uke_u32 lin = (raw10 > blc) ? (raw10 - blc) : 0U;
    uke_u32 scaled = (lin * gainQ8) >> 8U;
    return (scaled > 1023U) ? 1023U : scaled;
}

int UkeIspConvertRaw10ToNv12(
    const UKE_ISP_GEOM *geom,
    const volatile uke_u8 *srcRaw10,
    uke_u8 *rowScratch,
    uke_u8 *dstNv12,
    const UKE_ISP_STATE *st,
    UKE_ISP_STATS *outStats
)
{
    uke_u32 outW, outH, stride, cropByteOff, blc;
    uke_u32 rGain, gGain, bGain;
    uke_u8 *dstY;
    uke_u8 *dstUV;
    uke_u32 oy;
    uke_u64 sumR = 0ULL, sumG = 0ULL, sumB = 0ULL, sumY = 0ULL;
    uke_u64 sharpness = 0ULL;
    uke_u32 sampleCount = 0U;
    uke_u32 roiY0, roiY1, roiX0, roiX1;

    if (geom == 0 || srcRaw10 == 0 || rowScratch == 0 || dstNv12 == 0 || st == 0) {
        return 0;
    }
    outW   = geom->OutWidth;
    outH   = geom->OutHeight;
    stride = geom->SrcStride;
    blc    = geom->BlackLevel;

    if (outW == 0U || outH == 0U || (outW & 1U) != 0U || (outH & 1U) != 0U ||
        (geom->CropX & 3U) != 0U || (geom->CropY & 1U) != 0U) {
        return 0;
    }
    if ((geom->CropX + (outW * 2U)) > geom->SrcWidth ||
        (geom->CropY + (outH * 2U)) > geom->SrcHeight) {
        return 0;
    }
    cropByteOff = (geom->CropX / 4U) * 5U;
    if ((cropByteOff + ((outW / 2U) * 5U)) > stride) {
        return 0;
    }

    rGain = st->RGainQ8;
    gGain = st->GGainQ8;
    bGain = st->BGainQ8;
    dstY  = dstNv12;
    dstUV = dstNv12 + (outW * outH);
    roiY0 = outH >> 2U;
    roiY1 = outH - roiY0;
    roiX0 = outW >> 2U;
    roiX1 = outW - roiX0;

    /* Process 2 output rows (= 4 RAW10 input rows) per iteration -> direct NV12 Y + UV */
    for (oy = 0U; oy < outH; oy += 2U) {
        uke_u32 srcRow0 = geom->CropY + (oy * 2U);
        uke_u8 *r0 = rowScratch;
        uke_u8 *r1 = rowScratch + stride;
        uke_u8 *r2 = rowScratch + (2U * stride);
        uke_u8 *r3 = rowScratch + (3U * stride);
        const uke_u8 *p0, *p1, *p2, *p3;
        uke_u8 *yRow0 = dstY + (oy * outW);
        uke_u8 *yRow1 = yRow0 + outW;
        uke_u8 *uvRow = dstUV + ((oy >> 1U) * outW);
        uke_u32 ox;
        int sampleRow = ((oy & 7U) == 0U) ? 1 : 0;

        /* Burst-copy 4 contiguous RAW10 rows from MmNonCached DMA into L1-cached scratch */
        UKE_ISP_COPY_ROW(r0, srcRaw10 + ((uke_u64)srcRow0 * stride), 4U * stride);

        p0 = r0 + cropByteOff;
        p1 = r1 + cropByteOff;
        p2 = r2 + cropByteOff;
        p3 = r3 + cropByteOff;

        for (ox = 0U; ox < outW; ox += 2U) {
            /* Top pair of output pixels (ox, oy) & (ox+1, oy) from rows r0 (R,G,R,G) & r1 (G,B,G,B) */
            uke_u32 l0 = p0[4];
            uke_u32 l1 = p1[4];
            uke_u32 rawR00 = ((uke_u32)p0[0] << 2U) | (l0 & 3U);
            uke_u32 rawG00a = ((uke_u32)p0[1] << 2U) | ((l0 >> 2U) & 3U);
            uke_u32 rawR01 = ((uke_u32)p0[2] << 2U) | ((l0 >> 4U) & 3U);
            uke_u32 rawG01a = ((uke_u32)p0[3] << 2U) | ((l0 >> 6U) & 3U);

            uke_u32 rawG00b = ((uke_u32)p1[0] << 2U) | (l1 & 3U);
            uke_u32 rawB00  = ((uke_u32)p1[1] << 2U) | ((l1 >> 2U) & 3U);
            uke_u32 rawG01b = ((uke_u32)p1[2] << 2U) | ((l1 >> 4U) & 3U);
            uke_u32 rawB01  = ((uke_u32)p1[3] << 2U) | ((l1 >> 6U) & 3U);

            /* Bottom pair of output pixels (ox, oy+1) & (ox+1, oy+1) from rows r2 & r3 */
            uke_u32 l2 = p2[4];
            uke_u32 l3 = p3[4];
            uke_u32 rawR10 = ((uke_u32)p2[0] << 2U) | (l2 & 3U);
            uke_u32 rawG10a = ((uke_u32)p2[1] << 2U) | ((l2 >> 2U) & 3U);
            uke_u32 rawR11 = ((uke_u32)p2[2] << 2U) | ((l2 >> 4U) & 3U);
            uke_u32 rawG11a = ((uke_u32)p2[3] << 2U) | ((l2 >> 6U) & 3U);

            uke_u32 rawG10b = ((uke_u32)p3[0] << 2U) | (l3 & 3U);
            uke_u32 rawB10  = ((uke_u32)p3[1] << 2U) | ((l3 >> 2U) & 3U);
            uke_u32 rawG11b = ((uke_u32)p3[2] << 2U) | ((l3 >> 4U) & 3U);
            uke_u32 rawB11  = ((uke_u32)p3[3] << 2U) | ((l3 >> 6U) & 3U);

            uke_u32 rawG00 = (rawG00a + rawG00b) >> 1U;
            uke_u32 rawG01 = (rawG01a + rawG01b) >> 1U;
            uke_u32 rawG10 = (rawG10a + rawG10b) >> 1U;
            uke_u32 rawG11 = (rawG11a + rawG11b) >> 1U;

            /* BLC + Q8 AWB + 10-bit sRGB gamma LUT */
            uke_i32 R00 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawR00, blc, rGain)];
            uke_i32 G00 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawG00, blc, gGain)];
            uke_i32 B00 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawB00, blc, bGain)];

            uke_i32 R01 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawR01, blc, rGain)];
            uke_i32 G01 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawG01, blc, gGain)];
            uke_i32 B01 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawB01, blc, bGain)];

            uke_i32 R10 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawR10, blc, rGain)];
            uke_i32 G10 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawG10, blc, gGain)];
            uke_i32 B10 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawB10, blc, bGain)];

            uke_i32 R11 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawR11, blc, rGain)];
            uke_i32 G11 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawG11, blc, gGain)];
            uke_i32 B11 = (uke_i32)g_UkeIspSrgbLut[UkeIspApplyBlcAndGain(rawB11, blc, bGain)];

            /* BT.601 studio-swing Y (16..235) */
            uke_u8 y00 = UkeIspClampByte(((66 * R00 + 129 * G00 + 25 * B00 + 128) >> 8) + 16, 16, 235);
            uke_u8 y01 = UkeIspClampByte(((66 * R01 + 129 * G01 + 25 * B01 + 128) >> 8) + 16, 16, 235);
            uke_u8 y10 = UkeIspClampByte(((66 * R10 + 129 * G10 + 25 * B10 + 128) >> 8) + 16, 16, 235);
            uke_u8 y11 = UkeIspClampByte(((66 * R11 + 129 * G11 + 25 * B11 + 128) >> 8) + 16, 16, 235);

            /* 2x2 averaged BT.601 studio-swing U, V (16..240) */
            uke_i32 rAvg = (R00 + R01 + R10 + R11 + 2) >> 2;
            uke_i32 gAvg = (G00 + G01 + G10 + G11 + 2) >> 2;
            uke_i32 bAvg = (B00 + B01 + B10 + B11 + 2) >> 2;
            uke_u8 uVal  = UkeIspClampByte(((-38 * rAvg - 74 * gAvg + 112 * bAvg + 128) >> 8) + 128, 16, 240);
            uke_u8 vVal  = UkeIspClampByte(((112 * rAvg - 94 * gAvg -  18 * bAvg + 128) >> 8) + 128, 16, 240);

            yRow0[ox]      = y00;
            yRow0[ox + 1U] = y01;
            yRow1[ox]      = y10;
            yRow1[ox + 1U] = y11;
            uvRow[ox]      = uVal;
            uvRow[ox + 1U] = vVal;

            /* 8x8 decimated linear RGB + gamma Y stats for AE/AWB and center ROI sharpness for AF */
            if (sampleRow && ((ox & 7U) == 0U)) {
                sumR += (rawR00 > blc) ? (rawR00 - blc) : 0U;
                sumG += (rawG00 > blc) ? (rawG00 - blc) : 0U;
                sumB += (rawB00 > blc) ? (rawB00 - blc) : 0U;
                sumY += y00;
                sampleCount++;
                if (oy >= roiY0 && oy < roiY1 && ox >= roiX0 && ox < roiX1) {
                    uke_i32 dx = (uke_i32)y01 - (uke_i32)y00;
                    uke_i32 dy = (uke_i32)y10 - (uke_i32)y00;
                    if (dx < 0) dx = -dx;
                    if (dy < 0) dy = -dy;
                    sharpness += (uke_u64)(dx + dy);
                }
            }

            p0 += 5U;
            p1 += 5U;
            p2 += 5U;
            p3 += 5U;
        }
    }

    if (outStats != 0) {
        outStats->SumR        = sumR;
        outStats->SumG        = sumG;
        outStats->SumB        = sumB;
        outStats->SumY        = sumY;
        outStats->SampleCount = sampleCount;
        outStats->MeanY       = (sampleCount > 0U) ? (uke_u32)(sumY / sampleCount) : 0U;
        outStats->Sharpness   = sharpness;
    }
    return 1;
}

void UkeIspUpdateAeAwb(
    UKE_ISP_STATE *st,
    const UKE_ISP_STATS *stats,
    uke_u32 *outExpLines,
    uke_u32 *outGainQ8,
    int *outAeChanged
)
{
    uke_u32 expMin, expMax, gainMin, gainMax;
    uke_u32 newExp, newGain;

    if (outAeChanged != 0) {
        *outAeChanged = 0;
    }
    if (st == 0 || stats == 0) {
        return;
    }

    expMin  = (st->IsFront != 0U) ? UKE_ISP_FRONT_EXP_MIN  : UKE_ISP_REAR_EXP_MIN;
    expMax  = (st->IsFront != 0U) ? UKE_ISP_FRONT_EXP_MAX  : UKE_ISP_REAR_EXP_MAX;
    gainMin = (st->IsFront != 0U) ? UKE_ISP_FRONT_GAIN_MIN : UKE_ISP_REAR_GAIN_MIN;
    gainMax = (st->IsFront != 0U) ? UKE_ISP_FRONT_GAIN_MAX : UKE_ISP_REAR_GAIN_MAX;
    newExp  = st->ExpLines;
    newGain = st->GainQ8;

    st->FrameIndex++;

    /* ---- 1. White Balance (Gray-World Auto or Manual Kelvin) ---- */
    if (st->AwbAuto != 0U) {
        if (stats->SampleCount > 0U && stats->MeanY >= 24U && stats->MeanY <= 232U &&
            stats->SumR > 64ULL && stats->SumG > 64ULL && stats->SumB > 64ULL) {
            uke_u32 targetR = (uke_u32)((stats->SumG * 256ULL) / stats->SumR);
            uke_u32 targetB = (uke_u32)((stats->SumG * 256ULL) / stats->SumB);
            targetR = UkeIspClampU32(targetR, 200U, 640U);
            targetB = UkeIspClampU32(targetB, 200U, 640U);
            /* Damped IIR: 75% old + 25% target */
            st->RGainQ8 = (st->RGainQ8 * 3U + targetR + 2U) >> 2U;
            st->GGainQ8 = 256U;
            st->BGainQ8 = (st->BGainQ8 * 3U + targetB + 2U) >> 2U;
        }
    } else {
        /* Linear Kelvin approximation [2800K..6500K] -> (rGain, bGain) */
        uke_u32 k = UkeIspClampU32(st->ManualWbKelvin, 2800U, 6500U);
        uke_u32 t = ((k - 2800U) * 256U) / (6500U - 2800U); /* 0..256 */
        st->RGainQ8 = 280U + ((t * 180U) >> 8U);
        st->GGainQ8 = 256U;
        st->BGainQ8 = 520U - ((t * 180U) >> 8U);
    }

    /* ---- 2. Auto Exposure (10 Hz = every 3rd frame) or Manual Exposure ---- */
    if (st->AeAuto == 0U) {
        /* CamX Mode 0 front is 2608 lines at 30.008 fps. Rear Mode 2
         * keeps the line rate of 1598 lines at 60.01 fps when VTS doubles.
         */
        const uke_u32 milliLinesPerSecond = (st->IsFront != 0U)
            ? UKE_CAM_FRONT_PREVIEW_FRAME_LINES * 30008U
            : UKE_CAM_REAR_PREVIEW_FRAME_LINES * 30005U;
        uke_i32 ev = st->ManualExpEv;
        uke_u32 divisor;
        if (ev < UKE_ISP_EXPOSURE_LOG2_MIN) ev = UKE_ISP_EXPOSURE_LOG2_MIN;
        if (ev > UKE_ISP_EXPOSURE_LOG2_MAX) ev = UKE_ISP_EXPOSURE_LOG2_MAX;
        divisor = 1000U << (uke_u32)-ev;
        newExp = UkeIspClampU32((milliLinesPerSecond + divisor / 2U) / divisor, expMin, expMax);
        newGain = UkeIspClampU32(st->GainQ8, gainMin, gainMax);
    } else if ((st->FrameIndex % 3U) == 0U && stats->SampleCount > 0U) {
        uke_i32 targetYi = 118 + st->BrightnessOffset;
        uke_u32 targetY;
        uke_u32 meanY = stats->MeanY;

        if (targetYi < 50)  targetYi = 50;
        if (targetYi > 190) targetYi = 190;
        targetY = (uke_u32)targetYi;

        if (meanY < (targetY - 10U) || meanY > (targetY + 10U)) {
            uke_u32 effMeanY = (meanY < 20U) ? 20U : meanY;
            /*
             * Approximate linear-exposure ratio from sRGB luma ratio (~gamma^2):
             * ratioQ8 = clamp((targetY / effMeanY)^2 * 256, 140..420), then damp 50%.
             */
            uke_u64 linRatioQ8 = ((uke_u64)targetY * (uke_u64)targetY * 256ULL) /
                                 ((uke_u64)effMeanY * (uke_u64)effMeanY);
            uke_u32 stepQ8;
            uke_u64 curProd = (uke_u64)st->ExpLines * (uke_u64)st->GainQ8;
            uke_u64 minProd = (uke_u64)expMin * (uke_u64)gainMin;
            uke_u64 maxProd = (uke_u64)expMax * (uke_u64)gainMax;
            uke_u64 newProd;

            if (linRatioQ8 < 140ULL) linRatioQ8 = 140ULL;
            if (linRatioQ8 > 420ULL) linRatioQ8 = 420ULL;
            stepQ8 = (uke_u32)((256ULL + linRatioQ8) >> 1U);

            newProd = (curProd * (uke_u64)stepQ8) >> 8U;
            if (newProd < minProd) newProd = minProd;
            if (newProd > maxProd) newProd = maxProd;

            /* Prefer exposure lines first (lower noise), then ramp analog gain */
            if (newProd <= ((uke_u64)expMax * (uke_u64)gainMin)) {
                newExp  = UkeIspClampU32((uke_u32)(newProd / (uke_u64)gainMin), expMin, expMax);
                newGain = gainMin;
            } else {
                newExp  = expMax;
                newGain = UkeIspClampU32((uke_u32)(newProd / (uke_u64)expMax), gainMin, gainMax);
            }
        }
    }

    if (newExp != st->ExpLines || newGain != st->GainQ8) {
        st->ExpLines = newExp;
        st->GainQ8  = newGain;
        if (outAeChanged != 0) {
            *outAeChanged = 1;
        }
    }
    if (outExpLines != 0) {
        *outExpLines = st->ExpLines;
    }
    if (outGainQ8 != 0) {
        *outGainQ8 = st->GainQ8;
    }
}

void UkeAfInit(UKE_AF_STATE *af, uke_u16 infCode, uke_u16 macroCode)
{
    if (af == 0) {
        return;
    }
    if (infCode > 1023U || macroCode > 1023U || macroCode <= infCode + 40U) {
        infCode   = 120U;
        macroCode = 720U;
    }
    af->AutoEnabled     = 1U;
    af->ManualCode      = infCode;
    af->CurrentCode     = infCode;
    af->InfCode         = infCode;
    af->MacroCode       = macroCode;
    af->Phase           = (uke_u32)UKE_AF_PHASE_COARSE;
    af->StepIndex       = 0U;
    af->SettleFrames    = 1U;
    af->BestCode        = infCode;
    af->BestSharpness   = 0ULL;
    af->LockedSharpness = 0ULL;
    af->DriftFrames     = 0U;
}

int UkeAfStep(UKE_AF_STATE *af, uke_u64 sharpness, uke_u16 *outNewCode)
{
    static const uke_u32 kCoarseSteps = 9U;
    uke_u16 target = 0U;

    if (af == 0 || outNewCode == 0) {
        return 0;
    }
    if (af->AutoEnabled == 0U) {
        uke_u16 clamped = (af->ManualCode > 1023U) ? 1023U : af->ManualCode;
        af->Phase = (uke_u32)UKE_AF_PHASE_LOCKED;
        if (clamped != af->CurrentCode) {
            af->CurrentCode = clamped;
            *outNewCode = clamped;
            return 1;
        }
        return 0;
    }

    if (af->SettleFrames > 0U) {
        af->SettleFrames--;
        return 0;
    }

    if (af->Phase == (uke_u32)UKE_AF_PHASE_COARSE) {
        if (sharpness >= af->BestSharpness) {
            af->BestSharpness = sharpness;
            af->BestCode      = af->CurrentCode;
        }
        af->StepIndex++;
        if (af->StepIndex < kCoarseSteps) {
            uke_u32 span = (uke_u32)(af->MacroCode - af->InfCode);
            target = (uke_u16)(af->InfCode + ((span * af->StepIndex) / (kCoarseSteps - 1U)));
            af->CurrentCode  = target;
            af->SettleFrames = 1U;
            *outNewCode      = target;
            return 1;
        }
        /* Enter fine 3-point check around BestCode */
        af->Phase        = (uke_u32)UKE_AF_PHASE_FINE;
        af->StepIndex    = 0U;
        target = (af->BestCode > af->InfCode + 24U) ? (uke_u16)(af->BestCode - 24U) : af->InfCode;
        af->CurrentCode  = target;
        af->SettleFrames = 1U;
        *outNewCode      = target;
        return 1;
    }

    if (af->Phase == (uke_u32)UKE_AF_PHASE_FINE) {
        if (sharpness > af->BestSharpness) {
            af->BestSharpness = sharpness;
            af->BestCode      = af->CurrentCode;
        }
        af->StepIndex++;
        if (af->StepIndex == 1U) {
            target = (af->BestCode + 24U <= af->MacroCode) ? (uke_u16)(af->BestCode + 24U) : af->MacroCode;
            af->CurrentCode  = target;
            af->SettleFrames = 1U;
            *outNewCode      = target;
            return 1;
        }
        /* Lock at BestCode */
        af->Phase           = (uke_u32)UKE_AF_PHASE_LOCKED;
        af->LockedSharpness = af->BestSharpness;
        af->DriftFrames     = 0U;
        if (af->BestCode != af->CurrentCode) {
            af->CurrentCode = af->BestCode;
            *outNewCode     = af->BestCode;
            return 1;
        }
        return 0;
    }

    /* Locked: monitor for >30% sustained sharpness change to trigger refocus */
    if (af->LockedSharpness > 64ULL) {
        uke_u64 diff = (sharpness > af->LockedSharpness)
            ? (sharpness - af->LockedSharpness)
            : (af->LockedSharpness - sharpness);
        if ((diff * 10ULL) > (af->LockedSharpness * 3ULL)) {
            af->DriftFrames++;
            if (af->DriftFrames >= 12U) {
                af->Phase         = (uke_u32)UKE_AF_PHASE_COARSE;
                af->StepIndex     = 0U;
                af->BestSharpness = 0ULL;
                af->BestCode      = af->InfCode;
                af->DriftFrames   = 0U;
                af->CurrentCode   = af->InfCode;
                af->SettleFrames  = 1U;
                *outNewCode       = af->InfCode;
                return 1;
            }
        } else {
            af->DriftFrames = 0U;
        }
    }
    return 0;
}
