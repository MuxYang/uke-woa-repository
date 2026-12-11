// SPDX-License-Identifier: MIT
#pragma once

/*
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) WCN6750 Gate F3b Data-Path Module:
 *   - BAR Slot 1 (bar+0x080000, window 0x14 UMAC 0x00A00000) UMAC SRNG Init
 *     (WBM_IDLE_LINK 0x78 + 128 B link descriptors, SW2WBM_RELEASE 0x79,
 *     WBM2SW_RELEASE[0..4] 0x80..0x84, REO_DST[0..3] 0x01..0x04,
 *     REO_EXCEPTION 0x09, REO_REINJECT 0x10, REO_CMD 0x14, REO_STATUS 0x15,
 *     TCL_DATA[0..2] 0x18..0x1A, TCL_CMD_CREDIT 0x28, TCL_STATUS 0x29)
 *   - REO Global Register Init (0x0B8000, 0x0B85D8, 0x0B8564..0x0B8570)
 *   - CE4/CE1 HTT Control Handshake:
 *       HTT_H2T_VERSION_REQ (0x00) -> HTT_T2H_VERSION_CONF (0x00)
 *       RXDMA_BUF (0xB8, 0xB9) + RXDMA_DST (0xBD) LMAC Ring Setup (0x0B)
 *       HTT_H2T_RX_RING_CFG (0x0C) with exact QCA6750 0x407F / 0xC001 filters
 *
 * Pure C11 (/std:c11 /W4 /WX), zero CRT dependencies, zero large stack buffers.
 * Verified verbatim against stock Pad 7 qca_cld3_qca6750.ko (Spec 05).
 */

#include "uke_wpss_ce.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * DP Contiguous DMA Pool Geometry (8 MiB @ SMMU IOVA 0xB0400000)
 * ========================================================================= */

#define UKE_DP_DMA_POOL_IOVA_BASE           0xB0400000ULL
#define UKE_DP_DMA_POOL_MIN_SIZE            0x00800000U /* 8 MiB */

/* =========================================================================
 * UMAC SRNG Hardware Constants (BAR Slot 1: bar_off = target - 0x00980000)
 * ========================================================================= */

#define UKE_DP_RING_ID_REO_DST_BASE         0x01U       /* 0x01..0x04 */
#define UKE_DP_RING_ID_REO_EXCEPTION        0x09U
#define UKE_DP_RING_ID_REO_REINJECT         0x10U
#define UKE_DP_RING_ID_REO_CMD              0x14U
#define UKE_DP_RING_ID_REO_STATUS           0x15U
#define UKE_DP_RING_ID_TCL_DATA_BASE        0x18U       /* 0x18..0x1A */
#define UKE_DP_RING_ID_TCL_CMD_CREDIT       0x28U
#define UKE_DP_RING_ID_TCL_STATUS           0x29U
#define UKE_DP_RING_ID_WBM_IDLE_LINK        0x78U
#define UKE_DP_RING_ID_SW2WBM_RELEASE       0x79U
#define UKE_DP_RING_ID_WBM2SW_RELEASE_BASE  0x80U       /* 0x80..0x84 */

/* LMAC Ring IDs (configured via HTT_H2T_MSG_TYPE_SRING_SETUP 0x0B) */
#define UKE_DP_RING_ID_RXDMA_REFILL_BUF0    0xB8U       /* SW2SW FW refill ring */
#define UKE_DP_RING_ID_RXDMA_MAC_BUF0       0xB9U       /* SW2HW RXDMA host buf ring (mac0) */
#define UKE_DP_RING_ID_RXDMA_MON_BUF0       0xBAU       /* SW2HW RXDMA monitor buf ring (mac0) */
#define UKE_DP_RING_ID_RXDMA_MON_STATUS0    0xBCU       /* SW2HW RXDMA monitor status ring (mac0) */
#define UKE_DP_RING_ID_RXDMA_ERR_DST0       0xBDU       /* HW2SW RXDMA err dst ring (mac0) */
#define UKE_DP_RING_ID_RXDMA_MON_DST0       0xBEU       /* HW2SW RXDMA monitor dst ring (mac0) */
#define UKE_DP_RING_ID_RXDMA_MON_DESC0      0xBFU       /* SW2HW RXDMA monitor desc ring (mac0) */

/* Internal UMAC target register bases (mapped via UkeCeMapRegOffset -> BAR Slot 1) */
#define UKE_DP_UMAC_REO_DST_REG0            0x00A381ECU /* stride 0x58 */
#define UKE_DP_UMAC_REO_DST_REG1            0x00A3B028U /* stride 0x08 */
#define UKE_DP_UMAC_REO_EXCEP_REG0          0x00A383FCU
#define UKE_DP_UMAC_REO_EXCEP_REG1          0x00A3B058U
#define UKE_DP_UMAC_REO_REINJ_REG0          0x00A3813CU
#define UKE_DP_UMAC_REO_REINJ_REG1          0x00A3B018U
#define UKE_DP_UMAC_REO_CMD_REG0            0x00A380E4U
#define UKE_DP_UMAC_REO_CMD_REG1            0x00A3B010U
#define UKE_DP_UMAC_REO_STATUS_REG0         0x00A38504U
#define UKE_DP_UMAC_REO_STATUS_REG1         0x00A3B070U
#define UKE_DP_UMAC_TCL_DATA_REG0           0x00A44694U /* stride 0x58 */
#define UKE_DP_UMAC_TCL_DATA_REG1           0x00A46000U /* stride 0x08 */
#define UKE_DP_UMAC_TCL_CMD_REG0            0x00A4479CU
#define UKE_DP_UMAC_TCL_CMD_REG1            0x00A46018U
#define UKE_DP_UMAC_TCL_STATUS_REG0         0x00A448A4U
#define UKE_DP_UMAC_TCL_STATUS_REG1         0x00A46030U
#define UKE_DP_UMAC_WBM_IDLE_REG0           0x00A34874U
#define UKE_DP_UMAC_WBM_IDLE_REG1           0x00A370B0U
#define UKE_DP_UMAC_SW2WBM_REL_REG0         0x00A341ECU
#define UKE_DP_UMAC_SW2WBM_REL_REG1         0x00A37018U
#define UKE_DP_UMAC_WBM2SW_REL_REG0         0x00A34924U /* stride 0x58 */
#define UKE_DP_UMAC_WBM2SW_REL_REG1         0x00A370C0U /* stride 0x08 */

#define UKE_DP_UMAC_RING_STRIDE_REG0        0x58U
#define UKE_DP_UMAC_RING_STRIDE_REG1        0x08U

/* REO Global Register Internal Offsets (Spec 05 Sec.4.4 -> BAR Slot 1) */
#define UKE_DP_UMAC_REO_GENERAL_ENABLE      0x00A38000U /* bar+0x0B8000: (rd & ~0xF0) | 0x0C */
#define UKE_DP_UMAC_REO_DST_RING_CTRL_IX0   0x00A38004U /* bar+0x0B8004: 0x66523211 */
#define UKE_DP_UMAC_REO_DST_RING_CTRL_IX2   0x00A3800CU /* bar+0x0B800C: 0x43214321 */
#define UKE_DP_UMAC_REO_DST_RING_CTRL_IX3   0x00A38010U /* bar+0x0B8010: 0x43214321 */
#define UKE_DP_UMAC_REO_ERR_DST_MAP_IX0     0x00A38028U /* bar+0x0B8028: 0x00055555 */
#define UKE_DP_UMAC_REO_ERR_DST_MAP_IX1     0x00A3802CU /* bar+0x0B802C: 0x05555550 */
#define UKE_DP_UMAC_REO_AGING_TH_AC0        0x00A38564U /* bar+0x0B8564: 0x000186A0 (100000 us) */
#define UKE_DP_UMAC_REO_AGING_TH_AC1        0x00A38568U /* bar+0x0B8568: 0x000186A0 */
#define UKE_DP_UMAC_REO_AGING_TH_AC2        0x00A3856CU /* bar+0x0B856C: 0x000186A0 */
#define UKE_DP_UMAC_REO_AGING_TH_AC3        0x00A38570U /* bar+0x0B8570: 0x00009C40 (40000 us) */
#define UKE_DP_UMAC_REO_MISC_CTL            0x00A385D8U /* bar+0x0B85D8: clear bits[20:17] */

#define UKE_DP_REO_REMAP_IX0_QCA6750        0x66523211U
#define UKE_DP_REO_REMAP_IX2_QCA6750        0x43214321U
#define UKE_DP_REO_REMAP_IX3_QCA6750        0x43214321U
#define UKE_DP_REO_ERR_DST_MAP_IX0_QCA6750  0x00055555U
#define UKE_DP_REO_ERR_DST_MAP_IX1_QCA6750  0x05555550U
#define UKE_DP_REO_AGING_TH_AC012_US        0x000186A0U /* 100000 us */
#define UKE_DP_REO_AGING_TH_AC3_US          0x00009C40U /* 40000 us */

/* SRNG MISC enable value unique to WBM_IDLE_LINK (0x78) (Spec 05 Sec.4.3) */
#define UKE_DP_SRNG_MISC_WBM_IDLE_ENABLE    0x00000043U /* BIT6 | BIT1 | BIT0 */

/* SW2WBM_RELEASE link descriptor return & MSDU link layout (hal_rx_msdu_link_desc_set_li) */
#define UKE_DP_SW2WBM_REL_LINK_DESC_W2      0x00000044U /* action=0 (PUT_IN_IDLE), src=0, pull */
#define UKE_DP_MSDU_LINK_LIST_OFFSET        0x20U       /* offset of rx_msdu_details[6] in 128B link desc */
#define UKE_DP_MSDU_LINK_ENTRY_STRIDE       0x10U       /* sizeof(rx_msdu_details) */
#define UKE_DP_MSDU_LINK_MAX_MSDUS          6U

/* QCA6750 TCL1 common control & DSCP-to-TID map table 0 (verified from hal_tx_set_dscp_tid_map_6750) */
#define UKE_DP_UMAC_TCL1_RING_CMN_CTRL_REG  0x00A44014U /* bar+0x0C4014 */
#define UKE_DP_TCL1_CMN_CTRL_DSCP_PROG_EN   0x00020000U /* BIT17: DSCP_TID_MAP_PROG_EN */
#define UKE_DP_UMAC_TCL1_DSCP_TID_MAP0_BASE 0x00A4402CU /* 0x00A44014 + 0x18 (6 x u32 = 24 B) */

/* Pre-init TLV header for TCL_DATA descriptors (hal_tx_init_data_ring_li) */
#define UKE_DP_TCL_DATA_CMD_TLV_HDR         0x00007288U

/* QCA6750 HTT_TX_TCL_METADATA_VDEV encoding (verified from dp_tx_vdev_attach: type=1 | vdev<<2 | pdev<<10) */
#define UKE_DP_TCL_METADATA_VDEV(vdevId, pdevId) \
    ((UINT16)(0x0001U | (((UINT32)(vdevId) & 0xFFU) << 2U) | (((UINT32)(pdevId) & 0x03U) << 10U)))

/* QCA6750 TCL_DATA_CMD encap_type & encrypt_type (verified from dp_tx_hw_enqueue_li / sec_type_map) */
#define UKE_DP_TX_ENCAP_RAW                 0U
#define UKE_DP_TX_ENCAP_NATIVE_WIFI         1U
#define UKE_DP_TX_ENCAP_ETHERNET            2U          /* Standard 802.3 Ethernet II */
#define UKE_DP_TX_ENCAP_802_3               3U

#define UKE_DP_TX_ENC_WEP_40                0U
#define UKE_DP_TX_ENC_WEP_104               1U
#define UKE_DP_TX_ENC_TKIP_NO_MIC           2U
#define UKE_DP_TX_ENC_WEP_128               3U
#define UKE_DP_TX_ENC_TKIP_WITH_MIC         4U
#define UKE_DP_TX_ENC_WAPI                  5U
#define UKE_DP_TX_ENC_AES_CCMP_128          6U          /* WPA2/WPA3 AES-CCMP-128 */
#define UKE_DP_TX_ENC_NO_CIPHER             7U          /* Open / unencrypted EAPOL */
#define UKE_DP_TX_ENC_AES_CCMP_256          8U
#define UKE_DP_TX_ENC_AES_GCMP_128          9U
#define UKE_DP_TX_ENC_AES_GCMP_256          10U

#define UKE_DP_TX_SEARCH_NORMAL             0U
#define UKE_DP_TX_SEARCH_INDEX              1U
#define UKE_DP_TX_SEARCH_INDEX_ADDRX        2U

/* TX & Mgmt-TX DMA buffer pools (carved from remaining 8 MiB DP DMA pool) */
#define UKE_DP_TX_BUF_SIZE                  2048U
#define UKE_DP_TX_BUF_COUNT                 256U        /* 512 KiB */
#define UKE_DP_TX_COOKIE_BASE               0x00010000U /* distinct from RX 0x0001.. and MON 0x20001.. */
#define UKE_DP_MGMT_TX_BUF_SIZE             2048U
#define UKE_DP_MGMT_TX_BUF_COUNT            16U         /* 32 KiB */
#define UKE_DP_MGMT_TX_DESC_ID_BASE         0x00000100U

/* QCA6750 RX TLV metadata offsets (verified from hal_rx_*_6750 & hal_rx_tlv_*_li) */
#define UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF    44U         /* bits[25]=mcbc, [27:26]=l3_pad, [28]=first, [29]=last */
#define UKE_DP_RX_TLV_DECRYPT_BYTE_OFF      85U         /* (b & 0x1C) == 0 => decrypted */
#define UKE_DP_RX_TLV_MSDU_LEN_OFF          96U         /* bits[13:0] = msdu_len */
#define UKE_DP_RX_TLV_DECAP_FMT_OFF         100U        /* bits[9:8] = decap_format (2=ETH2, 3=802.3) */
#define UKE_DP_RX_TLV_SW_PEER_ID_OFF        178U        /* u16 sw_peer_id */
#define UKE_DP_RX_TLV_MPDU_ERR_OFF          236U        /* bit 12 = decrypt_err, bit 15 = mic_err */
#define UKE_DP_RX_DECAP_RAW                 0U
#define UKE_DP_RX_DECAP_NATIVE_WIFI         1U
#define UKE_DP_RX_DECAP_ETHERNET            2U
#define UKE_DP_RX_DECAP_802_3               3U

/* QCA6750 WBM2SW_RELEASE RX error/release classification (verified from hal_rx_wbm_err_info_get_generic_li & dp_rx_wbm_err_process) */
#define UKE_DP_WBM_REL_SRC_TQM              0U
#define UKE_DP_WBM_REL_SRC_RXDMA            1U          /* HAL_RX_WBM_ERR_SRC_RXDMA */
#define UKE_DP_WBM_REL_SRC_REO              2U          /* HAL_RX_WBM_ERR_SRC_REO */
#define UKE_DP_WBM_REL_SRC_FW               3U
#define UKE_DP_WBM_REL_SRC_SW               4U

#define UKE_DP_WBM_PUSH_REASON_ERR_DETECTED 0U
#define UKE_DP_WBM_PUSH_REASON_ROUTING_INST 1U

#define UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0        0U      /* Null Q desc: EAPOL, ARP, DHCP, MCBC, non-BA unicast */
#define UKE_DP_REO_ERR_REGULAR_2K_JUMP          5U
#define UKE_DP_REO_ERR_BAR_2K_JUMP              6U
#define UKE_DP_REO_ERR_OOR                      7U
#define UKE_DP_REO_ERR_BAR_OOR                  8U
#define UKE_DP_REO_ERR_PN_CHECK_FAILED          11U
#define UKE_DP_REO_ERR_2K_ERR_HANDLING_FLAG_SET 12U

/* Verified verbatim from stock qca_cld3_qca6750.ko dp_rx_wbm_err_process & dp_rx_process_rxdma_err */
#define UKE_DP_RXDMA_ERR_DECRYPT                3U      /* HAL_REO_ENTR_RING_RXDMA_ECSTATUS_DECRYPT_ERR -> drop */
#define UKE_DP_RXDMA_ERR_TKIP_MIC               4U      /* HAL_REO_ENTR_RING_RXDMA_ECSTATUS_TKIP_MIC_ERR -> drop */
#define UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME      5U      /* HAL_REO_ENTR_RING_RXDMA_ECSTATUS_UNENCRYPTED_ERR -> EAPOL M1/M3 */
#define UKE_DP_RXDMA_ERR_WIFI_PARSE             8U      /* HAL_REO_ENTR_RING_RXDMA_ECSTATUS_WIFI_PARSE_ERR -> deliver */
#define UKE_DP_RXDMA_ERR_UNAUTH_WDS             17U     /* 0x11: HAL_REO_ENTR_RING_RXDMA_ECSTATUS_UNAUTH_WDS_ERR -> drop on STA */

#define UKE_DP_RX_DELIVER_NONE              0U          /* Recycle only */
#define UKE_DP_RX_DELIVER_ALL               1U          /* Deliver valid non-error Ethernet/802.3 MSDU */
#define UKE_DP_RX_DELIVER_EAPOL_ONLY        2U          /* Deliver valid EtherType 0x888E (EAPOL) only */

/* HTT T2H Peer Map / Unmap Message IDs (verified from dp_htt_t2h_msg_handler jump table) */
#define UKE_HTT_T2H_MSG_TYPE_PEER_MAP       0x03U
#define UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP     0x04U
#define UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2    0x1EU
#define UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2  0x1FU
#define UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V3    0x2BU
#define UKE_DP_MAX_PEERS                    8U

/* Return Buffer Manager (RBM) IDs (Spec 05 Sec.4.1) */
#define UKE_DP_RBM_WBM_IDLE_BUF_LIST        0U
#define UKE_DP_RBM_WBM_IDLE_DESC_LIST       1U          /* WBM_IDLE_LINK descriptors */
#define UKE_DP_RBM_FW_BM                    2U
#define UKE_DP_RBM_SW0_BM                   3U          /* WBM2SW_RELEASE[0] (0x80) */
#define UKE_DP_RBM_SW1_BM                   4U          /* WBM2SW_RELEASE[1] (0x81, stock wbm_sw0_bm_id+1) */
#define UKE_DP_RBM_SW2_BM                   5U          /* WBM2SW_RELEASE[2] (0x82) */
#define UKE_DP_RBM_SW3_BM                   6U          /* WBM2SW_RELEASE[3] (0x83, RX release) */

/* Link Descriptor & RX Buffer Geometry (fits comfortably inside 4 MiB DP DMA pool) */
#define UKE_DP_LINK_DESC_SIZE               128U        /* hal_get_link_desc_size_6750 */
#define UKE_DP_LINK_DESC_PER_PAGE           32U         /* 4096 / 128 */
#define UKE_DP_LINK_DESC_COUNT              4096U       /* 128 x 4 KiB pages = 512 KiB */
#define UKE_DP_LINK_DESC_ID_START           0x8000U     /* link_desc_id_start[0] */
#define UKE_DP_WBM_IDLE_RING_ENTRIES        8192U       /* > 4096 so HP=8192w never wraps to TP=0 */

#define UKE_DP_RX_BUF_SIZE                  2048U       /* 0x0800 (asserted >= 2048 by QCA6750) */
#define UKE_DP_RX_REFILL_RING_ENTRIES       4096U       /* 0xB8 exact stock ring_size = 0x2000w */
#define UKE_DP_RX_MAC_BUF_RING_ENTRIES      1024U       /* 0xB9 exact stock ring_size = 0x0800w */
#define UKE_DP_RX_ERR_DST_RING_ENTRIES      1024U       /* 0xBD exact stock ring_size = 0x2000w */
#define UKE_DP_RX_REFILL_POST_COUNT         1536U       /* 1536 x 2048 B = 3 MiB on 0xB8 ONLY */
#define UKE_DP_RX_MAC_BUF_POST_COUNT        0U          /* 0xB9 (FW2RXDMA_BUF) populated exclusively by FW */
#define UKE_DP_RX_BUF_RBM_QCA6750           UKE_DP_RBM_SW1_BM /* wbm_sw0_bm_id (3) + 1 = 4 */

/* LMAC RXDMA1 Monitor / Status Ring Geometry (fits cleanly inside 8 MiB DP DMA pool) */
#define UKE_DP_RX_MON_BUF_RING_ENTRIES      512U        /* 0xBA: 512 x 8 B = 4 KiB */
#define UKE_DP_RX_MON_BUF_POST_COUNT        256U        /* 256 x 2048 B = 512 KiB, rbm=SW3_BM=6 */
#define UKE_DP_RX_MON_DST_RING_ENTRIES      1024U       /* 0xBE: 1024 x 32 B = 32 KiB */
#define UKE_DP_RX_MON_DESC_RING_ENTRIES     4096U       /* 0xBF: 4096 x 8 B = 32 KiB (stock min=0x1000) */
#define UKE_DP_RX_MON_STATUS_RING_ENTRIES   1024U       /* 0xBC: 1024 x 8 B = 8 KiB */
#define UKE_DP_RX_MON_STATUS_BUF_SIZE       0x0580U     /* 1408 B exact stock dp_rx_nbuf_prepare */
#define UKE_DP_RX_MON_STATUS_BUF_STRIDE     0x0600U     /* 1536 B (128 B aligned >= 0x580) */
#define UKE_DP_RX_MON_STATUS_POST_COUNT     512U        /* 512 x 1536 B = 768 KiB, rbm=SW3_BM=6 */
#define UKE_DP_RX_MON_RBM_QCA6750           UKE_DP_RBM_SW3_BM /* wbm_sw0_bm_id (3) + 3 = 6 */

/* =========================================================================
 * HTT H2T / T2H Protocol Wire Constants (Spec 05 Sec.1 - Sec.3)
 * ========================================================================= */

#define UKE_HTT_H2T_MSG_TYPE_VERSION_REQ    0x00U       /* 4 B body (12 B on CE4) */
#define UKE_HTT_H2T_MSG_TYPE_SRING_SETUP    0x0BU       /* 56 B body (64 B on CE4) */
#define UKE_HTT_H2T_MSG_TYPE_RX_RING_CFG    0x0CU       /* 112 B body (120 B on CE4) */

#define UKE_HTT_T2H_MSG_TYPE_VERSION_CONF   0x00U       /* 4 B body */
#define UKE_HTT_VER_CONF_GET_MSG_TYPE(w0)   ((w0) & 0xFFU)
#define UKE_HTT_VER_CONF_GET_MINOR(w0)      (((w0) >> 8U) & 0xFFU)  /* stock expects 134 (0x86) */
#define UKE_HTT_VER_CONF_GET_MAJOR(w0)      (((w0) >> 16U) & 0xFFU) /* stock requires 3 */
#define UKE_HTT_REQUIRED_MAJOR_VER          3U

#define UKE_HTT_VERSION_REQ_BODY_BYTES      4U
#define UKE_HTT_SRING_SETUP_BODY_BYTES      56U         /* 14 x u32 */
#define UKE_HTT_RX_RING_CFG_BODY_BYTES      112U        /* 28 x u32 */

/* HTT ring_type values (Word 0 [31:24]) */
#define UKE_HTT_HW_TO_SW_RING               0U          /* 0xBD RXDMA_DST */
#define UKE_HTT_SW_TO_HW_RING               1U          /* 0xB9 RXDMA_BUF (mac0) */
#define UKE_HTT_SW_TO_SW_RING               2U          /* 0xB8 RXDMA_BUF (FW refill) */

/* HTT ring_id values (Word 0 [23:16]) */
#define UKE_HTT_RXDMA_HOST_BUF_RING         0U          /* 0xB9 */
#define UKE_HTT_RXDMA_MON_STATUS_RING       1U          /* 0xBC */
#define UKE_HTT_RXDMA_MON_BUF_RING          2U          /* 0xBA */
#define UKE_HTT_RXDMA_MON_DESC_RING         3U          /* 0xBF */
#define UKE_HTT_RXDMA_MON_DEST_RING         4U          /* 0xBE */
#define UKE_HTT_HOST1_TO_FW_RXBUF_RING      5U          /* 0xB8 */
#define UKE_HTT_RXDMA_NON_MONITOR_DST_RING  7U          /* 0xBD */

/* Exact QCA6750 host filter masks & RX TLV offsets (Spec 05 Sec.3.1 - 3.2) */
#define UKE_HTT_RX_TLV_FILTER_QCA6750       0x0000407FU /* packs to wire Word6 = 0x000000BF */
#define UKE_HTT_FP_CTRL_FILTER_QCA6750      0x00000100U /* BAR -> wire Word4 = 0x01000000 */
#define UKE_HTT_FP_DATA_FILTER_QCA6750      0x0000C001U /* MCAST|UCAST -> wire Word5 = 0x00240000 */

#define UKE_HTT_RX_PKT_OFFSET_QCA6750       0x0180U     /* 384 B */
#define UKE_HTT_RX_HDR_OFFSET_QCA6750       0x0100U     /* 256 B */
#define UKE_HTT_RX_MPDU_END_OFF_QCA6750     0x00E4U     /* 228 B */
#define UKE_HTT_RX_MPDU_START_OFF_QCA6750   0x0084U     /* 132 B */
#define UKE_HTT_RX_MSDU_END_OFF_QCA6750     0x0000U     /* 0 B */
#define UKE_HTT_RX_MSDU_START_OFF_QCA6750   0x0058U     /* 88 B */
#define UKE_HTT_RX_ATTN_OFFSET_QCA6750      0x0048U     /* 72 B */
#define UKE_HTT_RX_DROP_THRESH_QCA6750      0x0020U     /* 32 */

/* Timeouts */
#define UKE_DP_HTT_VER_TIMEOUT_MS           3000U

/* Diagnostic step codes */
#define UKE_DP_STEP_NONE                    0U
#define UKE_DP_STEP_UMAC_WBM_IDLE           1U
#define UKE_DP_STEP_UMAC_WBM_REL            2U
#define UKE_DP_STEP_UMAC_REO                3U
#define UKE_DP_STEP_UMAC_TCL                4U
#define UKE_DP_STEP_UMAC_REO_GLOBAL         5U
#define UKE_DP_STEP_UMAC_DONE               6U
#define UKE_DP_STEP_HTT_VER_REQ             7U
#define UKE_DP_STEP_HTT_VER_CONF            8U
#define UKE_DP_STEP_LMAC_ALLOC_POPULATE     9U
#define UKE_DP_STEP_HTT_SRING_0XB8          10U
#define UKE_DP_STEP_HTT_SRING_0XB9          11U
#define UKE_DP_STEP_HTT_SRING_0XBD          12U
#define UKE_DP_STEP_HTT_RX_RING_CFG         13U
#define UKE_DP_STEP_HTT_SRING_0XBA          14U
#define UKE_DP_STEP_HTT_SRING_0XBE          15U
#define UKE_DP_STEP_HTT_SRING_0XBF          16U
#define UKE_DP_STEP_HTT_SRING_0XBC          17U
#define UKE_DP_STEP_HTT_MON_CFG             18U
#define UKE_DP_STEP_HTT_DONE                19U

/* Status / Error codes (0 = success) */
#define UKE_DP_OK                           0U
#define UKE_DP_ERR_INVALID_ARG              1U
#define UKE_DP_ERR_POOL_TOO_SMALL           2U
#define UKE_DP_ERR_BAD_WINDOW               3U
#define UKE_DP_ERR_NOT_INIT                 4U
#define UKE_DP_ERR_CE4_TX                   5U
#define UKE_DP_ERR_HTT_VER_TIMEOUT          6U
#define UKE_DP_ERR_HTT_VER_MISMATCH         7U
#define UKE_DP_ERR_WDOG_FIRED               8U
#define UKE_DP_ERR_TX_RING_FULL             9U
#define UKE_DP_ERR_NO_TX_SLOTS              10U
#define UKE_DP_ERR_FRAME_TOO_LARGE          11U

/* UMAC ring slots in UKE_DP_STATE.UmacRings[] */
#define UKE_DP_UMAC_MAX_RINGS               20U

/* LMAC ring slots in UKE_DP_STATE.LmacRings[] */
#define UKE_DP_LMAC_IDX_REFILL_0XB8         0U
#define UKE_DP_LMAC_IDX_MAC_BUF_0XB9        1U
#define UKE_DP_LMAC_IDX_ERR_DST_0XBD        2U
#define UKE_DP_LMAC_IDX_MON_BUF_0XBA        3U
#define UKE_DP_LMAC_IDX_MON_DST_0XBE        4U
#define UKE_DP_LMAC_IDX_MON_DESC_0XBF       5U
#define UKE_DP_LMAC_IDX_MON_STATUS_0XBC     6U
#define UKE_DP_LMAC_RING_COUNT              7U

typedef struct _UKE_DP_RX_META {
    UINT16 MsduLen;
    UINT16 SwPeerId;
    UINT8  L3HdrPad;
    UINT8  DecapFormat;
    UINT8  FirstMsdu;
    UINT8  LastMsdu;
    UINT8  IsMcbc;
    UINT8  IsDecrypted;
    UINT8  DecryptErr;
    UINT8  MicErr;
    UINT32 PayloadOffset;
    UINT32 PayloadLen;
} UKE_DP_RX_META;

typedef struct _UKE_DP_TX_COMP_INFO {
    UINT32 SwCookie;
    UINT8  RelSrc;
    UINT8  RelReason;
    UINT16 PeerId;
} UKE_DP_TX_COMP_INFO;

typedef struct _UKE_DP_PEER_ENTRY {
    UINT32 Valid;
    UINT16 PeerId;
    UINT16 AstIdx;
    UINT16 AstHash;
    UINT8  VdevId;
    UINT8  Reserved0;
    UINT8  MacAddr[6];
    UINT8  Reserved1[2];
} UKE_DP_PEER_ENTRY;

typedef struct _UKE_DP_TCL_TX_PARAMS {
    UINT64 BufIova;
    UINT32 SwCookie;
    UINT16 DataLen;
    UINT16 SearchIndex;
    UINT16 TclMetadata;
    UINT8  Rbm;
    UINT8  VdevId;
    UINT8  EncapType;
    UINT8  EncryptType;
    UINT8  SearchType;
    UINT8  CacheSetNum;
    UINT8  AddrxEn;
    UINT8  AddryEn;
    UINT8  Tid;
    UINT8  TidOverwrite;
    UINT8  LmacId;
    UINT8  ToFw;
    UINT8  CsumEn;
} UKE_DP_TCL_TX_PARAMS;

typedef UINT64 (*UKE_DP_GET_TIME_US_FN)(void *userCtx);
typedef void   (*UKE_DP_DELAY_US_FN)(void *userCtx, UINT32 microseconds);
typedef UINT32 (*UKE_DP_CHECK_WDOG_FN)(void *userCtx);
typedef void   (*UKE_DP_DC_CIVAC_FN)(void *userCtx, void *va, UINT64 length);
typedef void   (*UKE_DP_ON_RX_FRAME_FN)(
    void *userCtx,
    const UINT8 *ethFrame,
    UINT32 ethLen,
    const UKE_DP_RX_META *meta
);
typedef void   (*UKE_DP_ON_TX_COMP_FN)(
    void *userCtx,
    const UKE_DP_TX_COMP_INFO *comp
);

typedef struct _UKE_DP_OPS {
    UKE_DP_GET_TIME_US_FN GetTimeUs;
    UKE_DP_DELAY_US_FN    DelayUs;
    UKE_DP_CHECK_WDOG_FN  CheckWdogFired;
    UKE_DP_DC_CIVAC_FN    DcCivacRange;
    void                 *UserCtx;
    UKE_DP_ON_RX_FRAME_FN OnRxFrame;
    UKE_DP_ON_TX_COMP_FN  OnTxComplete;
} UKE_DP_OPS;

typedef struct _UKE_DP_UMAC_RING {
    UINT32           RingId;
    UINT32           IsDst;             /* 0 = SRC, 1 = DST */
    UINT32           NumEntries;
    UINT32           EntrySizeDwords;
    UINT32           RingSizeDwords;
    UINT32           Reg0BarOff;
    UINT32           Reg1BarOff;
    UINT32           Initialized;
    UINT32          *RingVa;
    UINT64           RingIova;
    volatile UINT32 *WbPtrVa;           /* HW DMA writeback slot (NULL for WBM_IDLE_LINK 0x78) */
    UINT64           WbPtrIova;
    UINT32           SwHpDwords;
    UINT32           SwTpDwords;
} UKE_DP_UMAC_RING;

typedef struct _UKE_DP_LMAC_RING {
    UINT32           RingId;            /* 0xB8, 0xB9, 0xBD */
    UINT32           HttRingType;       /* 2=SW2SW, 1=SW2HW, 0=HW2SW */
    UINT32           HttRingId;         /* 5, 0, 7 */
    UINT32           PdevId;            /* 0 for 0xB8, 1 for 0xB9/0xBD */
    UINT32           IsDst;             /* 0 = SRC (0xB8/0xB9), 1 = DST (0xBD) */
    UINT32           LoopcntDisable;    /* 1 for 0xB9, 0 for 0xB8/0xBD */
    UINT32           NumEntries;
    UINT32           EntrySizeDwords;
    UINT32           RingSizeDwords;
    UINT32           PostedCount;
    UINT32          *RingVa;
    UINT64           RingIova;
    volatile UINT32 *HpAddrVa;          /* SRC: host wrp_mem HP; DST: hw rdp_mem HP */
    UINT64           HpAddrIova;
    volatile UINT32 *TpAddrVa;          /* SRC: hw rdp_mem TP; DST: host wrp_mem TP */
    UINT64           TpAddrIova;
    UINT8           *BufPoolVa;         /* Pre-populated buffers (0xB8, 0xBA, 0xBC) */
    UINT64           BufPoolIova;
    UINT32           BufPoolBytes;
    UINT32           BufStride;
    UINT32           BufRbm;
    UINT32           CookieBase;
    UINT32           SwHpDwords;
    UINT32           SwTpDwords;
} UKE_DP_LMAC_RING;

typedef struct _UKE_DP_SRING_SETUP_PARAMS {
    UINT8  HttRingType;
    UINT8  HttRingId;
    UINT8  PdevId;
    UINT8  LoopcntDisable;
    UINT64 RingBaseIova;
    UINT32 NumEntries;
    UINT32 EntrySizeDwords;
    UINT64 HpAddrIova;
    UINT64 TpAddrIova;
    UINT64 MsiAddrIova;
    UINT32 MsiData;
    UINT32 IntrTimerUs;
    UINT32 IntrBatchEntries;
    UINT32 LowThreshWords;
    UINT32 SwapFlags;
} UKE_DP_SRING_SETUP_PARAMS;

typedef struct _UKE_DP_STATE {
    volatile UINT8   *BarVa;
    UINT32            BarSize;
    UINT32            UmacInitialized;
    UINT32            HttAttached;
    UINT32            LastStep;
    UINT32            LastError;

    UINT8            *PoolVa;
    UINT64            PoolIova;
    UINT32            PoolSize;
    UINT32            PoolUsed;

    UKE_CE_STATE     *Ce;
    UKE_DP_OPS        Ops;

    UINT8             HttEpId;
    UINT8             HttSeqNo;
    UINT8             HttVerMajor;
    UINT8             HttVerMinor;
    UINT32            HttVersionConfRx;
    UINT32            HttSringSetupCount;
    UINT32            HttRxRingCfgSent;
    UINT32            HttOtherT2hCount;

    UINT32            LinkDescCount;
    UINT8            *LinkDescPoolVa;
    UINT64            LinkDescPoolIova;

    UINT32            UmacRingCount;
    UKE_DP_UMAC_RING  UmacRings[UKE_DP_UMAC_MAX_RINGS];
    UKE_DP_LMAC_RING  LmacRings[UKE_DP_LMAC_RING_COUNT];

    /* Runtime DP drain / recycle telemetry */
    UINT32            ReoDrainedCount;
    UINT32            WbmRelDrainedCount;
    UINT32            ErrDstDrainedCount;
    UINT32            MonDstDrainedCount;
    UINT32            StatusDrainedCount;
    UINT32            LinkDescReturnedCount;
    UINT32            RxBufRecycledCount;
    UINT32            PollCallCount;
    UINT32            HttOtherT2hFirstW0;
    UINT32            HttOtherT2hLastW0;
    UINT32            UmacNonZeroDstMask;
    UINT32            ReoIx0Readback;
    UINT32            ReoIx2Readback;
    UINT32            ReoErrIx0Readback;
    UINT32            ReoErrIx1Readback;
    UINT32            PostHttWbmIdleMisc;
    UINT32            PostHttWbmIdleHpTp;
    UINT32            LastLiveWbmIdleHpTp;
    UINT32            LastLiveReo0HpTp;
    UINT32            LastLiveWbm1HpTp;
    UINT32            LastLiveWbm3HpTp;
    UINT32            LastLiveTcl0HpTp;

    /* Data-path TX & Mgmt-TX DMA buffer pools (carved from remaining DP DMA pool) */
    UINT32            TxPoolsReady;
    UINT8            *TxBufPoolVa;
    UINT64            TxBufPoolIova;
    UINT32            TxBufPoolBytes;
    UINT32            TxSlotNext;
    UINT8             TxSlotInUse[UKE_DP_TX_BUF_COUNT];
    UINT8            *MgmtTxBufPoolVa;
    UINT64            MgmtTxBufPoolIova;
    UINT32            MgmtTxBufPoolBytes;
    UINT32            MgmtTxSlotNext;
    UINT8             MgmtTxSlotInUse[UKE_DP_MGMT_TX_BUF_COUNT];

    /* Runtime data-path TX/RX delivery & HTT Peer Map table */
    UINT32            TxOutstanding;
    UINT32            MgmtTxOutstanding;
    UINT32            TxSubmittedCount;
    UINT32            TxCompletedCount;
    UINT32            TxCompErrCount;
    UINT32            TxCompTqmOkCount;
    UINT32            TxCompFwOkCount;
    UINT32            TxCompFwDropCount;
    UINT32            TxCompFwMecCount;
    UINT32            TxCompOtherErrCount;
    UINT32            RxDeliveredCount;
    UINT32            RxDroppedErrCount;
    UINT32            PeerMapCount;
    UINT32            PeerUnmapCount;
    UINT32            LastPeerMapW0;
    UINT32            LastPeerMapW3;
    UINT32            LastRxRingId;
    UINT32            LastRxDeliverMode;
    UINT32            LastRxDropReason;
    UINT32            LastRxDescW0;
    UINT32            LastRxDescW1;
    UINT32            LastRxDescW2;
    UINT32            LastRxDescW7;
    UINT32            LastRxEtherType;
    UINT32            LastTxEtherType;
    UINT32            LastTxSearchType;
    UINT32            LastTxAstIdx;
    UINT32            LastTxEncType;
    UINT32            LastTxDescW3;
    UINT32            LastTxDescW4;
    UINT32            LastTxDescW5;
    UINT32            LastTxDescW6;
    UINT32            LastTxCompW2;
    UINT32            LastTxCompW3;
    UINT32            LastTxCompRelSrc;
    UINT32            LastTxCompRelReason;
    UINT32            LastTxCompPeerId;
    UINT32            FirstTxLen;
    UINT8             FirstTxBytes[32];
    UINT32            FirstRxLen;
    UINT32            FirstRxMeta;
    UINT8             FirstRxBytes[48];
    UKE_DP_PEER_ENTRY Peers[UKE_DP_MAX_PEERS];

    /* Heap-resident CE4/CE1 HTT frame buffers & 802.3->Eth2 scratch (zero kernel stack bloat!) */
    UINT8             HttTxBuf[256];
    UINT8             HttRxBuf[UKE_CE1_BUF_SIZE];
    UINT8             RxConvBuf[UKE_DP_RX_BUF_SIZE];
} UKE_DP_STATE;

typedef struct _UKE_DP_RING_DIAG {
    UINT32 ReoDrainedCount;
    UINT32 WbmRelDrainedCount;
    UINT32 ErrDstDrainedCount;
    UINT32 MonDstDrainedCount;
    UINT32 LinkDescReturnedCount;
    UINT32 RxBufRecycledCount;
    UINT32 PollCallCount;
    UINT32 HttOtherT2hCount;
    UINT32 HttOtherT2hFirstW0;
    UINT32 HttOtherT2hLastW0;
    UINT32 UmacNonZeroDstMask;
    UINT32 B8HpTp;
    UINT32 B9HpTp;
    UINT32 BdHpTp;
    UINT32 BaHpTp;
    UINT32 BcHpTp;
    UINT32 BeHpTp;
    UINT32 BfHpTp;
    UINT32 WbmIdleHpTp;
    UINT32 Reo0HpTp;
    UINT32 Wbm1HpTp;
    UINT32 Wbm3HpTp;
    UINT32 Tcl0HpTp;
    UINT32 ReoIx0Readback;
    UINT32 ReoIx2Readback;
    UINT32 ReoErrIx0Readback;
    UINT32 ReoErrIx1Readback;
    UINT32 PostHttWbmIdleMisc;
    UINT32 PostHttWbmIdleHpTp;
} UKE_DP_RING_DIAG;

/* Pack one 8-byte HAL_BUFF_ADDR_INFO descriptor (WBM_IDLE_LINK & RXDMA_BUF) */
void UkeDpEncodeBuffAddrInfo(
    UINT32 outDesc[2],
    UINT64 iova,
    UINT32 swCookie,
    UINT8 rbm
);

/* Build 4-byte HTT_H2T_MSG_TYPE_VERSION_REQ (0x00) body */
void UkeDpBuildHttVersionReq(UINT8 outBody[UKE_HTT_VERSION_REQ_BODY_BYTES]);

/* Build 56-byte (14 x u32) HTT_H2T_MSG_TYPE_SRING_SETUP (0x0B) body */
void UkeDpBuildHttSringSetup(
    const UKE_DP_SRING_SETUP_PARAMS *params,
    UINT8 outBody[UKE_HTT_SRING_SETUP_BODY_BYTES]
);

/* Build 112-byte (28 x u32) HTT_H2T_MSG_TYPE_RX_RING_CFG (0x0C) body with QCA6750 0x407F/0xC001 filter */
void UkeDpBuildHttRxRingCfg(
    UINT8 pdevId,
    UINT8 httRingId,
    UINT16 rxBufSize,
    UINT32 hostTlvFilter,
    UINT32 fpCtrlFilter,
    UINT32 fpDataFilter,
    UINT16 dropThresh,
    UINT8 outBody[UKE_HTT_RX_RING_CFG_BODY_BYTES]
);

/* Build 112-byte (28 x u32) HTT_H2T_MSG_TYPE_RX_RING_CFG (0x0C) empty reset body (all filters & offsets 0) */
void UkeDpBuildHttRxRingCfgEmpty(
    UINT8 pdevId,
    UINT8 httRingId,
    UINT16 rxBufSize,
    UINT8 outBody[UKE_HTT_RX_RING_CFG_BODY_BYTES]
);

/*
 * Stage 1 (runs BEFORE HTC_MSG_SETUP_COMPLETE_EX / WMI_INIT, matching cds_open -> dp_soc_init):
 * Initializes BAR Slot 1 UMAC SRNGs (WBM_IDLE_LINK populated with 4096 x 128 B link descriptors,
 * SW2WBM_RELEASE, WBM2SW_RELEASE[0..4], REO_DST[0..3], REO_EXCEPTION, REO_REINJECT, REO_CMD,
 * REO_STATUS, TCL_DATA[0..2], TCL_CMD_CREDIT, TCL_STATUS) and REO global registers.
 */
UINT32 UkeDpInitUmacSrngs(
    UKE_DP_STATE *dp,
    volatile UINT8 *barVa,
    UINT32 barSize,
    UINT8 *dpPoolVa,
    UINT64 dpPoolIova,
    UINT32 dpPoolSize,
    const UKE_DP_OPS *ops
);

/*
 * Stage 2 (runs AFTER WMI_READY, matching cds_enable -> dp_soc_attach_target_wifi3):
 * Sends HTT_H2T_VERSION_REQ (0x00) on CE4, awaits HTT_T2H_VERSION_CONF (0x00) on CE1,
 * allocates & populates RXDMA_BUF (0xB8, 0xB9) and RXDMA_DST (0xBD), sends
 * HTT_H2T_SRING_SETUP (0x0B) for 0xB8 -> 0xB9 -> 0xBD, and sends HTT_H2T_RX_RING_CFG (0x0C)
 * with the exact QCA6750 0x407F / 0xC001 filters.
 */
UINT32 UkeDpAttachTargetHtt(
    UKE_DP_STATE *dp,
    UKE_CE_STATE *ce,
    UINT8 httEpId
);

/* Drain REO_DST/EXCEP, WBM2SW_RELEASE, RXDMA_ERR_DST, STATUS; recycle link descs & RX bufs */
UINT32 UkeDpPollAndReplenish(UKE_DP_STATE *dp);

/* Snapshot live HP/TP and DP telemetry counts for diagnostics */
void UkeDpReadRingDiag(
    const UKE_DP_STATE *dp,
    UKE_DP_RING_DIAG *outDiag
);

/* Cleanly stops and zeroes all UMAC SRNGs & LMAC shadows (run BEFORE UkeCeTeardown / QMI_OFF) */
void UkeDpTeardown(UKE_DP_STATE *dp);

/* Encode one 32-byte (8 x u32) QCA6750 TCL_DATA_CMD descriptor (verified from dp_tx_hw_enqueue_li) */
void UkeDpEncodeTclDataDesc(
    UINT32 outDesc[8],
    const UKE_DP_TCL_TX_PARAMS *params
);

/* Parse QCA6750 384-byte RX TLV header (offsets 44/85/96/100/178/236) -> Ethernet payload span */
int UkeDpParseRxTlv6750(
    const UINT8 *rxBuf,
    UINT32 rxBufSize,
    UKE_DP_RX_META *outMeta
);

/* Parse one 32-byte WBM2SW TX completion descriptor (hal_tx_comp_get_status/release_reason_generic_li) */
void UkeDpParseWbmTxComp(
    const UINT32 desc[8],
    UKE_DP_TX_COMP_INFO *outComp
);

/* Classify one 32-byte WBM2SW_RELEASE RX descriptor -> UKE_DP_RX_DELIVER_* (dp_rx_wbm_err_process) */
UINT32 UkeDpClassifyWbmRxDesc(const UINT32 desc[8]);

/* Classify one 32-byte REO_EXCEPTION (0x09) descriptor -> UKE_DP_RX_DELIVER_* (dp_rx_err_process) */
UINT32 UkeDpClassifyReoExcepDesc(const UINT32 desc[8]);

/* Carve 256 x 2048 B data TX slots + 16 x 2048 B mgmt TX slots from remaining DP DMA pool */
UINT32 UkeDpInitTxPools(UKE_DP_STATE *dp);

/* Allocate/free SMMU-mapped DMA slot for WMI_MGMT_TX_SEND_CMDID (0x7008) */
UINT32 UkeDpAllocMgmtTxSlot(
    UKE_DP_STATE *dp,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT64 *outIova,
    UINT32 *outDescId
);
void UkeDpFreeMgmtTxSlot(UKE_DP_STATE *dp, UINT32 descId);

/* Enqueue one 802.3 Ethernet II frame onto TCL_DATA[0] (0x18) with PoC flush + HP doorbell */
UINT32 UkeDpTransmitEthFrameEx(
    UKE_DP_STATE *dp,
    UINT8 vdevId,
    const UINT8 *ethFrame,
    UINT32 ethLen,
    UINT8 encryptType,
    UINT8 searchType,
    UINT16 searchIndex,
    UINT8 cacheSetNum,
    UINT8 tid,
    UINT32 *outCookie
);

UINT32 UkeDpTransmitEthFrame(
    UKE_DP_STATE *dp,
    UINT8 vdevId,
    const UINT8 *ethFrame,
    UINT32 ethLen,
    UINT8 encryptType,
    UINT8 searchType,
    UINT16 searchIndex,
    UINT8 cacheSetNum,
    UINT32 *outCookie
);

/* Lookup active peer mapped by FW HTT_T2H_MSG_TYPE_PEER_MAP[_V2] */
int UkeDpLookupPeerByMac(
    const UKE_DP_STATE *dp,
    const UINT8 macAddr[6],
    UKE_DP_PEER_ENTRY *outPeer
);

/* Process one raw CE1 HTT T2H message body (handles PEER_MAP / PEER_UNMAP / V2) */
void UkeDpProcessHttT2hMsg(
    UKE_DP_STATE *dp,
    const UINT8 *httBody,
    UINT32 httLen
);

#ifdef __cplusplus
}
#endif
