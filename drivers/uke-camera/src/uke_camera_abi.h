// SPDX-License-Identifier: MIT
#pragma once

/*
 * uke_camera_abi.h - Shared ABI between uke_camera.sys (1.0.0.5+) and UkeCameraProbe.exe.
 *
 * Layout preserves all v1 (60 B) and v2 (124 B) fields at identical offsets so legacy probes
 * remain binary-compatible while v3 probes receive full Front OV08D10 (QUP1_SE0 GENI I2C +
 * apps_smmu SID 0x423 + GCC QUP1 vote) and Rear OV13B10 diagnostics.
 */

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#endif

#define UKE_CAM_ABI_VERSION_V1 1U
#define UKE_CAM_ABI_VERSION_V2 2U
#define UKE_CAM_ABI_VERSION    3U

#define UKE_CAM_DEVICE_REAR    L"\\\\.\\UkeCameraRear"
#define UKE_CAM_DEVICE_FRONT   L"\\\\.\\UkeCameraFront"

#define UKE_CAM_IOCTL_BASE     0x900
#define IOCTL_UKE_CAM_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 1, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_CAM_READ_ID \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 2, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_CAM_RESET \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 3, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_CAM_GET_FRONT_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 4, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_CAM_READ_FRONT_ID \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 5, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_CAM_CAPTURE_RAW \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_CAM_IOCTL_BASE + 6, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)

#define UKE_CAM_CAP_FLAG_COLORBAR     (1U << 0)  /* OV13B10 0x5080=0x80 / OV08D10 P1 0x12=0x01 color bar */
#define UKE_CAM_CAP_FLAG_FRAME_BASED  (1U << 1)  /* IFE-Lite WM0 frame-based mode (0x00010001) */
#define UKE_CAM_CAP_FLAG_FRONT        (1U << 2)  /* Capture Front OV08D10 (3264x2448) instead of Rear OV13B10 */

#define UKE_CAM_MODE2_WIDTH           2104U
#define UKE_CAM_MODE2_HEIGHT          1184U
#define UKE_CAM_MODE2_STRIDE          2640U      /* ALIGNUP(2104 * 5 / 4, 16) = 2640 B */
#define UKE_CAM_MODE2_FRAME_BYTES     (UKE_CAM_MODE2_STRIDE * UKE_CAM_MODE2_HEIGHT) /* 3,125,760 B */

#define UKE_CAM_FRONT_WIDTH           3264U
#define UKE_CAM_FRONT_HEIGHT          2448U
#define UKE_CAM_FRONT_STRIDE          4080U      /* 3264 * 5 / 4 = 4080 B (16B-aligned) */
#define UKE_CAM_FRONT_FRAME_BYTES     (UKE_CAM_FRONT_STRIDE * UKE_CAM_FRONT_HEIGHT) /* 9,987,840 B */

typedef struct _UKE_CAM_CAPTURE_REQ {
    ULONG Size;          /* sizeof(UKE_CAM_CAPTURE_REQ) */
    ULONG Flags;         /* UKE_CAM_CAP_FLAG_* */
    ULONG SettleCnt;     /* 0 = default 0x19 (125 ns @ 200 MHz csi1phytimer) */
    ULONG TimeoutMs;     /* 0 = default 500 ms */
} UKE_CAM_CAPTURE_REQ, *PUKE_CAM_CAPTURE_REQ;

typedef struct _UKE_CAM_CAPTURE_HDR {
    ULONG Size;              /* sizeof(UKE_CAM_CAPTURE_HDR) */
    ULONG HwError;           /* UKE_CAM_HW_* (0 = OK) */
    ULONG LastStep;          /* Step where HwError occurred (0 = complete) */
    ULONG FlagsUsed;
    ULONG Width;             /* 2104 */
    ULONG Height;            /* 1184 */
    ULONG Stride;            /* 2640 */
    ULONG FrameBytes;        /* 3125760 (0 if caller buffer only asked for header) */
    ULONG SensId;            /* Expected 0x560D42 */
    ULONG SidUsed;           /* Expected 0x10 */
    ULONG RegsWritten;       /* Number of OV13B10 init+mode2+ctrl registers written */
    ULONG StreamOnReadback;  /* OV13B10 reg 0x0100 readback after streamOn */
    ULONG CsidHwVer;         /* CSID-Lite0 +0x0000 (expected 0x60080000) */
    ULONG VfeTopHwVer;       /* IFE-Lite0  +0x1000 */
    ULONG VfeBusHwVer;       /* IFE-Lite0  +0x1200 */
    ULONG RxIrqStat;         /* CSID-Lite0 +0x009C (DL0..3 SOT/EOT, LONG/SHORT PKT, CRC/ECC) */
    ULONG Rdi0IrqStat;       /* CSID-Lite0 +0x00EC (SOF=0x10, EOF=0x08, RUP=0x800000) */
    ULONG BufDoneIrqStat;    /* CSID-Lite0 +0x008C */
    ULONG BusIrqStat;        /* IFE-Lite0  +0x1228 (BIT1=COMP_GRP_1 RDI0 done) */
    ULONG TotalPkts;         /* CSID-Lite0 +0x0240 */
    ULONG StatsEcc;          /* CSID-Lite0 +0x0244 */
    ULONG TotalCrcErr;       /* CSID-Lite0 +0x0248 */
    ULONG FormatMeasure0;    /* CSID-Lite0 +0x0588 (height[31:16], width[15:0]) */
    ULONG ByteCntrPing;      /* CSID-Lite0 +0x0520 */
    ULONG WmAddrStat0;       /* IFE-Lite0  +0x1478 */
    ULONG BusViolation;      /* IFE-Lite0  +0x1264 */
    ULONG BusOverflow;       /* IFE-Lite0  +0x1268 */
    ULONG BusImgSizeViol;    /* IFE-Lite0  +0x1270 */
    ULONG SmmuSlot;          /* apps_smmu SMR slot for SID 0x0800/0x0020 */
    ULONG SmmuBank;          /* apps_smmu CB bank */
    ULONG PollElapsedMs;     /* Time until frame done or timeout */
    ULONG NonSentinelBytes;  /* Count of bytes in DMA buffer != 0xA5 */
    ULONG FirstWords[4];     /* First 16 bytes of captured DMA buffer */
    ULONG Stage1ClkMask;     /* Bitmask of Stage 1 clocks enabled */
    ULONG UnwindOk;          /* 1 if clean reverse unwind succeeded */
    ULONG QchStatus;         /* CPAS_TOP_QCHANNEL_STATUS (0x0AC13060) */
    ULONG CamnocRtCbcr;      /* CAMCC_CAMNOC_RT_CBCR (0x0ADF3274) */
    ULONG CamnocNrtCbcr;     /* CAMCC_CAMNOC_NRT_CBCR (0x0ADF3284) */
    ULONG GccHfAxiCbcr;      /* GCC_CAMERA_HF_AXI_CBCR (0x00126010) */
    ULONG GccSfAxiCbcr;      /* GCC_CAMERA_SF_AXI_CBCR (0x0012601C) */
    ULONG CestaNd0Sts;       /* CAM_CESTA CRMB status (0x0ADD9920) */
} UKE_CAM_CAPTURE_HDR, *PUKE_CAM_CAPTURE_HDR;

typedef struct _UKE_CAM_STATUS_V1 {
    ULONG Size;
    ULONG Version;
    ULONG IsFront;
    ULONG PlatformPreInit;
    ULONG CciVersion;
    ULONG CciReady;
    ULONG SpbReady;
    ULONG IdReadAttempts;
    ULONG IdReadFailures;
    ULONG LastNtStatus;
    ULONG LastIdValue;
    ULONG IdExpected;
    ULONG IdMatch;
    ULONG BlockedPower;
    ULONG Reserved;
} UKE_CAM_STATUS_V1, *PUKE_CAM_STATUS_V1;

typedef struct _UKE_CAM_STATUS_V2 {
    /* ---- v1 prefix (60 bytes, exact offset compatibility) ---- */
    ULONG Size;
    ULONG Version;
    ULONG IsFront;
    ULONG PlatformPreInit;
    ULONG CciVersion;
    ULONG CciReady;
    ULONG SpbReady;
    ULONG IdReadAttempts;
    ULONG IdReadFailures;
    ULONG LastNtStatus;
    ULONG LastIdValue;
    ULONG IdExpected;
    ULONG IdMatch;
    ULONG BlockedPower;
    ULONG SelfPowerReady;

    /* ---- v2 diagnostics (64 bytes, total 124 bytes) ---- */
    ULONG LastHwError;
    ULONG LastHwStep;
    ULONG RawWord0;
    ULONG SidUsed;
    ULONG SidEcho;
    ULONG CciIrqStatus;
    ULONG CciReadLevel;
    ULONG RailEnMask;
    ULONG ClkEnMask;
    ULONG PinMask;
    ULONG MmCxHlvl;
    ULONG MxcHlvl;
    ULONG MmCxPinned;
    ULONG UnwindOk;
    ULONG RscId;
    ULONG GdscStatus;
} UKE_CAM_STATUS_V2, *PUKE_CAM_STATUS_V2;

typedef struct _UKE_CAM_STATUS {
    /* ---- v1 prefix (60 bytes, exact offset compatibility) ---- */
    ULONG Size;
    ULONG Version;
    ULONG IsFront;
    ULONG PlatformPreInit;
    ULONG CciVersion;
    ULONG CciReady;
    ULONG SpbReady;
    ULONG IdReadAttempts;
    ULONG IdReadFailures;
    ULONG LastNtStatus;
    ULONG LastIdValue;
    ULONG IdExpected;
    ULONG IdMatch;
    ULONG BlockedPower;
    ULONG SelfPowerReady;      /* v1 Reserved slot: 1 when CmdDb/RSC/GCC/CAMCC/TLMM mapped & resolved */

    /* ---- v2 diagnostics (rear OV13B10 + shared rail/clk/pin/unwind telemetry) ---- */
    ULONG LastHwError;         /* UKE_CAM_HW_* status code (0 = OK) */
    ULONG LastHwStep;          /* Stage where LastHwError occurred (0 = none/complete) */
    ULONG RawWord0;            /* Rear: CCI0 M1 READ_DATA word0; Front: full 4-byte ID4 */
    ULONG SidUsed;             /* 7-bit I2C SID that ACKed (0x10 primary or 0x36 / 0x20 alt) */
    ULONG SidEcho;             /* Rear: Byte 0 of RawWord0 (0x21 for SID 0x10); Front: 0 */
    ULONG CciIrqStatus;        /* Rear: CCI0 IRQ_STATUS_0; Front: GENI_M_IRQ_STATUS */
    ULONG CciReadLevel;        /* Rear: CCI0 M1_READ_BUF_LEVEL; Front: SE_DMA_IRQ_STAT */
    ULONG RailEnMask;          /* Bitmask of RPMh VRM rails voted ON */
    ULONG ClkEnMask;           /* Bitmask of clocks/GDSC/PLL enabled */
    ULONG PinMask;             /* Bitmask of TLMM pins configured */
    ULONG MmCxHlvl;            /* Resolved CmdDb ARC hlvl for mmcx.lvl @ NOM (0x100) */
    ULONG MxcHlvl;             /* Resolved CmdDb ARC hlvl for mxc.lvl  @ NOM (0x100) */
    ULONG MmCxPinned;          /* 1 once mmcx.lvl & mxc.lvl NOM floor is active (kept ON) */
    ULONG UnwindOk;            /* 1 if reverse unwind completed cleanly */
    ULONG RscId;               /* APPS RSC drv-2 DRV_ID register readback */
    ULONG GdscStatus;          /* cam_cc_titan_top_gdsc GDSCR snapshot after enable */

    /* ---- v3 diagnostics (Front OV08D10 QUP1_SE0 GENI I2C + apps_smmu + GCC QUP1) ---- */
    ULONG FrontId4;            /* Front OV08D10 4-byte ID readback from regs 0x00..0x03 */
    ULONG GeniFwRev;           /* QUP1_SE0 GENI_FW_REVISION_RO (0x0068, proto in [15:8]) */
    ULONG GeniDmaIf;           /* QUP1_SE0 GENI_DMA_IF_EN_RO (0x0064, bit 0 = SE_DMA req) */
    ULONG GeniIos;             /* QUP1_SE0 GENI_IOS (0x0908) SDA/SCL line state */
    ULONG GeniMStat;           /* QUP1_SE0 last GENI_M_IRQ_STATUS */
    ULONG GeniDmaStat;         /* QUP1_SE0 last SE_DMA_TX/RX_IRQ_STAT */
    ULONG FrontProbeStage;     /* 1=page_wr(0xFD=0), 2=reg_wr(0x00), 3=id_rd(4B) */
    ULONG SmmuSlot;            /* apps_smmu SMR slot for SID 0x423 (0xFFFFFFFF = unused) */
    ULONG SmmuBank;            /* apps_smmu CB bank for SID 0x423 (0xFFFFFFFF = unused) */
    ULONG SmmuOwned;           /* 1 if driver allocated & released SMR slot, 0 otherwise */
    ULONG QupVoteBefore;       /* GCC 0x00152010 APCS vote2 snapshot before enable */
    ULONG QupVoteAfterUnw;     /* GCC 0x00152010 APCS vote2 snapshot after unwind */
    ULONG FrontSelfPowerReady; /* 1 when Front QUP1_SE0/SMMU/GCC/ldoc3 path is ready */
} UKE_CAM_STATUS, *PUKE_CAM_STATUS;
