// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard UFSHCI MMIO register offsets */
#define UFS_REG_CAP       0x00u
#define UFS_REG_VER       0x08u
#define UFS_REG_DDID      0x10u
#define UFS_REG_PMID      0x14u
#define UFS_REG_AHIT      0x18u
#define UFS_REG_IS        0x20u
#define UFS_REG_IE        0x24u
#define UFS_REG_HCS       0x30u
#define UFS_REG_HCE       0x34u
#define UFS_REG_UECPA     0x38u
#define UFS_REG_UECDL     0x3Cu
#define UFS_REG_UECN      0x40u
#define UFS_REG_UECT      0x44u
#define UFS_REG_UECDME    0x48u
#define UFS_REG_UTRIACR   0x4Cu
#define UFS_REG_UTRLBA    0x50u
#define UFS_REG_UTRLBAU   0x54u
#define UFS_REG_UTRLDBR   0x58u
#define UFS_REG_UTRLCLR   0x5Cu
#define UFS_REG_UTRLRSR   0x60u
#define UFS_REG_UTMRLBA   0x70u
#define UFS_REG_UTMRLBAU  0x74u
#define UFS_REG_UTMRLDBR  0x78u
#define UFS_REG_UTMRLCLR  0x7Cu
#define UFS_REG_UTMRLRSR  0x80u
#define UFS_REG_UICCMD    0x90u
#define UFS_REG_UICCMDARG1 0x94u
#define UFS_REG_UICCMDARG2 0x98u
#define UFS_REG_UICCMDARG3 0x9Cu

/* Qualcomm SM7675 vendor UFSHCI MMIO offsets within 0x3000 window */
#define UFS_QCOM_REG_SYS1CLK_1US   0x00C0u
#define UFS_QCOM_REG_VS_CTRL       0x00C4u
#define UFS_QCOM_REG_UFS_CFG1      0x00D8u

#define UFS_SM7675_SYS1CLK_1US_VAL 0x00000193u /* 403, verified in UFSDxe.efi and hs-g3-rateb-54 */
#define UFS_QCOM_CFG1_QUNIPRO_SEL  0x00000001u /* Bit0 QUNIPRO_SEL must stay set per UFSDxe/ufs-qcom */
#define UFS_QCOM_CFG1_G4_SEL       0x00000020u /* Clear bit5 G4_SEL; never overwrite with 0x01312D00 */
#define UFS_SM7675_BAR_MIN_LEN     0x00003000u

/* Interrupt status & enable bits */
#define UFS_IS_UTRCS   (1u << 0)
#define UFS_IS_UDEPRI  (1u << 1)
#define UFS_IS_UE      (1u << 2)
#define UFS_IS_UTMS    (1u << 3)
#define UFS_IS_UPMS    (1u << 4)
#define UFS_IS_UHXS    (1u << 5)
#define UFS_IS_UHES    (1u << 6)
#define UFS_IS_ULLS    (1u << 7)
#define UFS_IS_ULSS    (1u << 8)
#define UFS_IS_UTMRCS  (1u << 9)
#define UFS_IS_UCCS    (1u << 10)
#define UFS_IS_DFES    (1u << 11)
#define UFS_IS_UTPES   (1u << 12)
#define UFS_IS_HCFES   (1u << 16)
#define UFS_IS_SBFES   (1u << 17)
#define UFS_IS_CEFES   (1u << 18)

#define UFS_IS_FATAL_ERRORS (UFS_IS_DFES | UFS_IS_HCFES | UFS_IS_SBFES | UFS_IS_CEFES)
#define UFS_IE_RUNTIME_MASK (UFS_IS_UTRCS | UFS_IS_UE | UFS_IS_UTPES | UFS_IS_FATAL_ERRORS)
#define UFS_IS_DUMP_MASK    (UFS_IS_UTRCS | UFS_IS_UTPES | UFS_IS_FATAL_ERRORS)

/* JESD223E UIC error registers are read-to-clear. ERR qualifies the layer code. */
#define UFS_UIC_ERR            (1u << 31)
#define UFS_UECPA_LANES        0x000Fu
#define UFS_UECDL_CODE_MASK    0xFFFFu

/* HCS register bits */
#define UFS_HCS_DP            (1u << 0)
#define UFS_HCS_UTRLRDY       (1u << 1)
#define UFS_HCS_UTMRLRDY      (1u << 2)
#define UFS_HCS_UCRDY         (1u << 3)
#define UFS_HCS_UPMCRS_MASK   (0x7u << 8)
#define UFS_HCS_UPMCRS_LOCAL  (0x1u << 8)
#define UFS_HCS_UPMCRS_BUSY   (0x0u << 8)

/* CAP and Auto-Hibern8 Idle Timer: 10-bit count, 3-bit decimal scale in us. */
#define UFS_CAP_AH8           (1u << 23)
#define UFS_CAP_64AS          (1u << 24)
#define UFS_AHIT_TIMER_MAX    1023u
#define UFS_AHIT_SCALE_SHIFT  10u
#define UFS_AHIT_DEFAULT_MS   150u
#define UFS_AHIT_MAX_MS       102300u

/* Pad 7 UFS user-LUN layout, in native logical blocks. */
#define UFS_UKE_BLOCK_BYTES       4096u
#define UFS_UKE_WINDOWS_LUN      0u
#define UFS_UKE_WINDOWS_FIRST    32455424ull
#define UFS_UKE_WINDOWS_LAST     61949946ull

/* HCE register */
#define UFS_HCE_ENABLE        (1u << 0)

/* UIC commands */
#define UFS_UIC_DME_GET           0x01u
#define UFS_UIC_DME_SET           0x02u
#define UFS_UIC_DME_PEER_GET      0x03u
#define UFS_UIC_DME_PEER_SET      0x04u
#define UFS_UIC_DME_LINKSTARTUP   0x16u
#define UFS_UIC_DME_HIBERNATE_EX  0x18u

/* Standard UniPro M-PHY & Qualcomm VS attributes */
#define UFS_MIB_PA_ACTIVETXDATALANES     0x1560u
#define UFS_MIB_PA_CONNECTEDTXDATALANES  0x1561u
#define UFS_MIB_PA_TXGEAR                0x1568u
#define UFS_MIB_PA_TXTERMINATION         0x1569u
#define UFS_MIB_PA_HSSERIES              0x156Au
#define UFS_MIB_PA_PWRMODE               0x1571u
#define UFS_MIB_PA_ACTIVERXDATALANES     0x1580u
#define UFS_MIB_PA_CONNECTEDRXDATALANES  0x1581u
#define UFS_MIB_PA_RXGEAR                0x1583u
#define UFS_MIB_PA_RXTERMINATION         0x1584u
#define UFS_MIB_PA_MAXRXHSGEAR           0x1587u
#define UFS_MIB_PA_LOCAL_TX_LCC_ENABLE   0x155Eu
#define UFS_MIB_PA_PEER_TX_LCC_ENABLE    0x155Fu
#define UFS_MIB_PA_PWRMODEUSERDATA0      0x15B0u
#define UFS_MIB_PA_PWRMODEUSERDATA1      0x15B1u
#define UFS_MIB_PA_PWRMODEUSERDATA2      0x15B2u
#define UFS_MIB_PA_PWRMODEUSERDATA3      0x15B3u
#define UFS_MIB_PA_PWRMODEUSERDATA4      0x15B4u
#define UFS_MIB_PA_PWRMODEUSERDATA5      0x15B5u
#define UFS_MIB_PA_TXHSADAPTTYPE         0x15D4u
#define UFS_MIB_PA_TXHSADAPTTYPE_L1      0x15D3u
#define UFS_MIB_MPHY_RX_ADAPT_CAP        0x009Fu
#define UFS_MIB_QCOM_VS_CORECLKCTRL      0xD0020000u
#define UFS_MIB_QCOM_VS_CLKDIV_9007      0x90070000u

/* PA_PWRMode values: RX[7:4]=FAST(1), TX[3:0]=FAST(1) */
#define UFS_PWRMODE_FAST_RX_TX           0x11u
#define UFS_ADAPT_REFRESH                0x00u
#define UFS_ADAPT_INITIAL                0x01u
#define UFS_ADAPT_NO_ADAPT               0x03u

/* UTRIACR (0x4C) interrupt aggregation bits */
#define UFS_UTRIACR_IAEN          (1u << 31)
#define UFS_UTRIACR_IAPWEN        (1u << 24)
#define UFS_UTRIACR_CTR           (1u << 16)
#define UFS_UTRIACR_IACTH_SHIFT   8u
#define UFS_UTRIACR_IACTH_MAX     31u
#define UFS_UTRIACR_IATOVAL_MAX   255u
#define UFS_UTRIACR_DEFAULT_COUNT   0u /* Opt-in; validate against UDG0 v2 MissedIrqCount before enabling */
#define UFS_UTRIACR_DEFAULT_TIMEOUT 1u /* 40 us tick */
#define UFS_UPMS_TIMEOUT_MS         500u
#define UFS_UPMS_RESET_TIMEOUT_MS   50u /* Keep G5->G4->G3 step-down within 250 ms ResetStallUsRemaining */

/* UTRD / PRDT / UPIU definitions */
#define UFS_TRD_CMD_TYPE_STORAGE  0x01u
#define UFS_TRD_DD_NONE           0x00u
#define UFS_TRD_DD_WRITE          0x01u
#define UFS_TRD_DD_READ           0x02u
#define UFS_TRD_INT_CMD           (1u << 24)
#define UFS_TRD_OCS_INIT          0x0Fu
#define UFS_TRD_OCS_SUCCESS       0x00u

#define UFS_UPIU_TX_NOP_OUT       0x00u
#define UFS_UPIU_TX_COMMAND       0x01u
#define UFS_UPIU_TX_TASK_REQ      0x04u
#define UFS_UPIU_TX_QUERY_REQ     0x16u
#define UFS_UPIU_TX_NOP_IN        0x20u
#define UFS_UPIU_TX_RESPONSE      0x21u
#define UFS_UPIU_TX_TASK_RESP     0x24u
#define UFS_UPIU_TX_QUERY_RESP    0x36u

#define UFS_TM_FUNC_ABORT_TASK          0x01u
#define UFS_TM_FUNC_ABORT_TASK_SET      0x02u
#define UFS_TM_FUNC_CLEAR_TASK_SET      0x04u
#define UFS_TM_FUNC_LOGICAL_UNIT_RESET  0x08u
#define UFS_TM_FUNC_QUERY_TASK          0x80u

#define UFS_TM_RESP_COMPLETE            0x00u
#define UFS_TM_RESP_SUCCEEDED           0x08u

#define UFS_UPIU_CMD_FLAG_READ      0x40u
#define UFS_UPIU_CMD_FLAG_WRITE     0x20u
#define UFS_UPIU_RSP_FLAG_OVERFLOW  0x40u
#define UFS_UPIU_RSP_FLAG_UNDERFLOW 0x20u

#define UFS_QUERY_FUNC_STD_READ   0x01u
#define UFS_QUERY_FUNC_STD_WRITE  0x81u
#define UFS_QUERY_OP_READ_DESC    0x01u
#define UFS_QUERY_OP_READ_ATTR    0x03u
#define UFS_QUERY_OP_WRITE_ATTR   0x04u
#define UFS_QUERY_OP_READ_FLAG    0x05u
#define UFS_QUERY_OP_SET_FLAG     0x06u
#define UFS_QUERY_FLAG_DEVICE_INIT           0x01u
#define UFS_QUERY_FLAG_WB_EN                 0x0Eu
#define UFS_QUERY_FLAG_WB_BUFF_FLUSH_EN      0x0Fu
#define UFS_QUERY_FLAG_WB_BUFF_FLUSH_HIBERN8 0x10u
#define UFS_QUERY_ATTR_BOOT_LUN_EN           0x00u

/* JEDEC UFS 3.1/4.0 WriteBooster descriptor offsets */
#define UFS_DEV_DESC_EXT_FEAT_OFF            0x4Fu /* 4-byte BE */
#define UFS_DEV_EXT_FEAT_WB_SUP              0x00000100u /* bit 8 */
#define UFS_DEV_DESC_WB_PRESRV_OFF           0x53u
#define UFS_DEV_DESC_WB_TYPE_OFF             0x54u
#define UFS_DEV_DESC_WB_SHARED_ALLOC_OFF     0x55u /* 4-byte BE */
#define UFS_DEV_DESC_WB_MIN_LEN              0x55u
#define UFS_DEV_DESC_WB_SHARED_MIN_LEN       0x59u
#define UFS_UNIT_DESC_WB_ALLOC_OFF           0x29u /* 4-byte BE */
#define UFS_UNIT_DESC_WB_MIN_LEN             0x2Du
#define UFS_WB_TYPE_LU_DEDICATED             0x00u
#define UFS_WB_TYPE_SHARED                   0x01u

#define UFS_MAX_TRD_SLOTS         32u
#define UFS_MAX_INTERNAL_SLOT     31u
#define UFS_MAX_SCSI_SLOTS        31u /* Slots 0..30 for SCSI, Slot 31 for init/internal */
#define UFS_MAX_TMRD_SLOTS        8u
#define UFS_MAX_PRDT_ENTRIES      168u /* Leaves 1152 B TailPad (>= 1032 B for 64 UNMAP descriptors) */
#define UFS_MAX_PRDT_SEG_BYTES    0x40000u /* 256 KiB per PRDT entry per JESD223 */
#define UFS_MAX_XFER_BYTES        (1024u * 1024u)

/* Dump/hibernation mode caps: <= 32 KiB noncached pool (Microsoft boot-drive restriction) */
#define UFS_DUMP_MAX_SCSI_SLOTS   1u
#define UFS_DUMP_INTERNAL_SLOT    0u
#define UFS_DUMP_MAX_XFER_BYTES   (64u * 1024u)
#define UFS_DUMP_MAX_PRDT_BREAKS  (UFS_DUMP_MAX_XFER_BYTES / 4096u)
#define UFS_DUMP_MAX_PRDT_ENTRIES (UFS_DUMP_MAX_PRDT_BREAKS + 1u)
#define UFS_DUMP_BOUNCE_BYTES     (16u * 1024u)
#define UFS_DUMP_IO_TIMEOUT_US    5000000u
#define UFS_DUMP_FLUSH_TIMEOUT_MS 10000u

#define UFS_UCD_RESP_OFFSET_BYTES 0x0080u
#define UFS_UCD_RESP_MAX_BYTES    0x0080u
#define UFS_MAX_SENSE_BYTES       64u
#define UFS_UCD_PRDT_OFFSET_BYTES 0x0100u
#define UFS_UCD_SLOT_STRIDE_BYTES 0x1000u /* 4096 B per slot: > 256 + 128 * 16 = 2304 B */

#pragma pack(push, 1)

typedef struct _UKE_UFSHCI_UTRD {
    uint32_t Dw0;    /* [24]=Int, [26:25]=DD, [31:28]=CT */
    uint32_t Dw1;    /* Reserved */
    uint32_t Dw2;    /* [7:0]=OCS */
    uint32_t Dw3;    /* Reserved */
    uint32_t UcdBa;  /* Lower 32 bits (bits [6:0] zero, 128-byte aligned) */
    uint32_t UcdBaU; /* Upper 32 bits */
    uint16_t RuL;    /* Response UPIU Length in DWORDs */
    uint16_t RuO;    /* Response UPIU Offset in DWORDs */
    uint16_t PrdtL;  /* PRDT Length in entries */
    uint16_t PrdtO;  /* PRDT Offset in DWORDs */
} UKE_UFSHCI_UTRD;

typedef struct _UKE_UFSHCI_PRDT_ENTRY {
    uint32_t DbAddr;  /* Lower 32 bits (bits [1:0] zero, 4-byte aligned) */
    uint32_t DbAddrU; /* Upper 32 bits */
    uint32_t Reserved;
    uint32_t DbCount; /* [17:0] = byteCount - 1 (must have bits[1:0]==3) */
} UKE_UFSHCI_PRDT_ENTRY;

typedef struct _UKE_UFSHCI_UTMRD {
    uint32_t Dw0;
    uint32_t Dw1;
    uint32_t Dw2;
    uint32_t Dw3;
    uint8_t  TmReq[32];
    uint8_t  TmResp[32];
} UKE_UFSHCI_UTMRD;

typedef struct _UKE_UFSHCI_UPIU_HEADER {
    uint8_t  TransType;  /* [5:0]=TransCode, [6]=DD, [7]=HD */
    uint8_t  Flags;
    uint8_t  Lun;
    uint8_t  TaskTag;
    uint8_t  CmdSetAndIid;
    uint8_t  QueryFuncOrRsvd;
    uint8_t  Response;
    uint8_t  Status;
    uint8_t  EhsLen;
    uint8_t  DevInfo;
    uint16_t DataSegLenBe;
} UKE_UFSHCI_UPIU_HEADER;

typedef struct _UKE_UFSHCI_COMMAND_UPIU {
    UKE_UFSHCI_UPIU_HEADER Hdr;
    uint32_t ExpDataTranLenBe;
    uint8_t  Cdb[16];
} UKE_UFSHCI_COMMAND_UPIU;

typedef struct _UKE_UFSHCI_RESPONSE_UPIU {
    UKE_UFSHCI_UPIU_HEADER Hdr;
    uint32_t ResidualTranCountBe;
    uint8_t  Reserved[16];
    uint16_t SenseDataLenBe;
    uint8_t  SenseData[18];
} UKE_UFSHCI_RESPONSE_UPIU;

typedef struct _UKE_UFSHCI_QUERY_UPIU {
    UKE_UFSHCI_UPIU_HEADER Hdr;
    uint8_t  Opcode;
    uint8_t  Idn;
    uint8_t  Index;
    uint8_t  Selector;
    uint16_t Reserved1;
    uint16_t LengthBe;
    uint32_t ValueBe;
    uint32_t Reserved2;
    uint32_t Reserved3;
} UKE_UFSHCI_QUERY_UPIU;

typedef struct _UKE_UFSHCI_NOP_UPIU {
    UKE_UFSHCI_UPIU_HEADER Hdr;
    uint8_t  Reserved[20];
} UKE_UFSHCI_NOP_UPIU;

typedef struct _UKE_UFS_UCD_SLOT {
    uint8_t ReqBytes[UFS_UCD_RESP_OFFSET_BYTES];
    uint8_t RespBytes[UFS_UCD_RESP_MAX_BYTES];
    UKE_UFSHCI_PRDT_ENTRY Prdt[UFS_MAX_PRDT_ENTRIES];
    uint8_t TailPad[UFS_UCD_SLOT_STRIDE_BYTES - UFS_UCD_PRDT_OFFSET_BYTES -
                    sizeof(UKE_UFSHCI_PRDT_ENTRY) * UFS_MAX_PRDT_ENTRIES];
} UKE_UFS_UCD_SLOT;

#pragma pack(pop)

/* Pool sizing: 4096 alignment headroom + 4096 header block + N * 4096 UCD slots (+ 16 KiB normal-mode RPMB bounce) */
#define UFS_RPMB_BOUNCE_BYTES        16384u /* 32 * 512B RPMB frames, normal mode ONLY */
#define UFS_UNCACHED_POOL_BYTES      (4096u + 4096u + (UFS_MAX_TRD_SLOTS * UFS_UCD_SLOT_STRIDE_BYTES) + UFS_RPMB_BOUNCE_BYTES)
#define UFS_DUMP_UNCACHED_POOL_BYTES (4096u + 4096u + UFS_UCD_SLOT_STRIDE_BYTES + UFS_DUMP_BOUNCE_BYTES)

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(UFS_DUMP_UNCACHED_POOL_BYTES <= 32768u, "Dump mode uncached pool must not exceed 32 KiB");
_Static_assert(sizeof(UKE_UFSHCI_UTRD) == 32, "UTRD must be 32 bytes");
_Static_assert(sizeof(UKE_UFSHCI_PRDT_ENTRY) == 16, "PRDT entry must be 16 bytes");
_Static_assert(sizeof(UKE_UFSHCI_UTMRD) == 80, "UTMRD must be 80 bytes");
_Static_assert(sizeof(UKE_UFSHCI_COMMAND_UPIU) == 32, "Command UPIU must be 32 bytes");
_Static_assert(sizeof(UKE_UFSHCI_RESPONSE_UPIU) == 52, "Response UPIU must be 52 bytes");
_Static_assert(sizeof(UKE_UFSHCI_QUERY_UPIU) == 32, "Query UPIU must be 32 bytes");
_Static_assert(sizeof(UKE_UFSHCI_NOP_UPIU) == 32, "NOP UPIU must be 32 bytes");
_Static_assert(sizeof(UKE_UFS_UCD_SLOT) == UFS_UCD_SLOT_STRIDE_BYTES, "UCD slot must be 4096 bytes");
_Static_assert(sizeof(((UKE_UFS_UCD_SLOT*)0)->TailPad) >= 1032u, "UCD TailPad must fit 64 UNMAP descriptors (8 + 64 * 16 bytes)");
_Static_assert(offsetof(UKE_UFS_UCD_SLOT, RespBytes) == UFS_UCD_RESP_OFFSET_BYTES, "Response offset mismatch");
_Static_assert(offsetof(UKE_UFS_UCD_SLOT, Prdt) == UFS_UCD_PRDT_OFFSET_BYTES, "PRDT offset mismatch");
#endif

static inline uint16_t UkeSwap16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint32_t UkeSwap32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) |
           ((v & 0xFF000000u) >> 24);
}

#ifdef __cplusplus
}
#endif
