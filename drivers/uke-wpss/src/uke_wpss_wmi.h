// SPDX-License-Identifier: MIT
#pragma once

/*
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) WCN6750 Gate F3 Protocol Stack:
 *   - HTC Framing, Service Connect (0x0100 / 0x0300 / 0x0107), SETUP_COMPLETE_EX,
 *     TX Credit Accounting (NEED_CREDIT_UPDATE), & RX Trailer Credit Parsing
 *   - WMI TLV Boot Handshake (SERVICE_READY, EXT, EXT2, Dynamic Host Memory Chunks,
 *     WMI_INIT_CMDID, WMI_READY_EVENTID, Offloaded/Fallback Regdomain)
 *   - WMI STA VDEV Create (0x5001) & Active/Passive Scan (0x3001 / 0x3002)
 *   - WMI_MGMT_RX_EVENTID (0x7001) 802.11 Beacon / Probe-Response & RSN IE Parser
 *
 * Pure C11 (/std:c11 /W4 /WX), zero CRT dependencies, zero large stack buffers.
 * Verified verbatim against stock Pad 7 qca_cld3_qca6750.ko (Spec 04).
 */

#include "uke_wpss_ce.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Layer 1: HTC Wire Constants (Spec 04 Sec.1)
 * ========================================================================= */

#define UKE_HTC_HDR_BYTES                   8U
#define UKE_HTC_MAX_ENDPOINTS               9U          /* validated < 9 */

/* HTC_FRAME_HDR.Flags bits */
#define UKE_HTC_FLAG_NEED_CREDIT_UPDATE     0x01U       /* TX: request credit report */
#define UKE_HTC_FLAG_RECV_TRAILER           0x02U       /* RX: ControlBytes[0] = TrailerLen */

/* HTC Trailer Record IDs */
#define UKE_HTC_RECORD_CREDITS              0x01U       /* 4B hdr + N*4B {ep, credits, rsv16} */

/* HTC EP0 Control Message IDs */
#define UKE_HTC_MSG_CONNECT_SERVICE_ID      0x0002U
#define UKE_HTC_MSG_CONNECT_SERVICE_RESP_ID 0x0003U
#define UKE_HTC_MSG_SETUP_COMPLETE_EX_ID    0x0005U

/* HTC Service IDs & QCA6750 ConnectionFlags */
#define UKE_HTC_SVC_CTRL_RSVD               0x0001U
#define UKE_HTC_SVC_WMI_CONTROL             0x0100U     /* CE3 TX / CE2 RX, credit flow ON */
#define UKE_HTC_SVC_WMI_CONTROL_WMAC        0x0107U     /* CE7 RX-only, credit_alloc=0 */
#define UKE_HTC_SVC_HTT_DATA_MSG            0x0300U     /* CE4 TX / CE1 RX, flow OFF (0x0008) */

#define UKE_HTC_CONN_FLAG_DISABLE_CRED_FLOW 0x0008U
#define UKE_HTC_DEFAULT_CREDIT_COUNT        2U
#define UKE_HTC_DEFAULT_CREDIT_SIZE         2176U

/* =========================================================================
 * Layer 2: WMI TLV Framing, Command IDs, Event IDs & Service Bits (Spec 04 Sec.2-3)
 * ========================================================================= */

#define UKE_WMI_CMD_HDR_BYTES               4U
#define UKE_WMI_TLV_HDR_BYTES               4U
#define UKE_WMI_MAX_PKT_BYTES               3584U       /* >= CE2/CE3 3520 B */
#define UKE_WMI_CMD_SCRATCH_BYTES           2048U       /* fits WMI_INIT (32 chunks) & SCAN */

#define UKE_WMITLV_SET_HDR(tag, len) \
    ((((UINT32)(tag)) << 16U) | ((UINT32)(len) & 0xFFFFU))
#define UKE_WMITLV_GET_TAG(hdr)             (((UINT32)(hdr)) >> 16U)
#define UKE_WMITLV_GET_LEN(hdr)             (((UINT32)(hdr)) & 0xFFFFU)
#define UKE_WMITLV_ALIGN4(n)                (((UINT32)(n) + 3U) & ~3U)

/* Standard WMI TLV Array Wrapper Tags */
#define UKE_WMITLV_TAG_ARRAY_UINT32         0x0010U
#define UKE_WMITLV_TAG_ARRAY_BYTE           0x0011U
#define UKE_WMITLV_TAG_ARRAY_STRUC          0x0012U
#define UKE_WMITLV_TAG_ARRAY_FIXED_STRUC    0x0013U

/* WMI TLV Struct Tags (verified from cmd_attr_list / evt_attr_list) */
#define UKE_WMITLV_TAG_SVC_READY_FIXED      0x0020U
#define UKE_WMITLV_TAG_HAL_REG_CAP          0x0021U
#define UKE_WMITLV_TAG_READY_FIXED          0x0023U
#define UKE_WMITLV_TAG_SCAN_EVENT           0x0024U
#define UKE_WMITLV_TAG_MGMT_RX_HDR          0x002CU
#define UKE_WMITLV_TAG_INIT_FIXED           0x004AU
#define UKE_WMITLV_TAG_RESOURCE_CFG         0x004BU
#define UKE_WMITLV_TAG_HOST_MEM_CHUNK       0x004CU
#define UKE_WMITLV_TAG_START_SCAN_FIXED     0x004DU
#define UKE_WMITLV_TAG_STOP_SCAN_FIXED      0x004EU
#define UKE_WMITLV_TAG_SCAN_CHAN_LIST_FIXED 0x004FU
#define UKE_WMITLV_TAG_CHANNEL              0x0050U
#define UKE_WMITLV_TAG_SET_REGDOMAIN        0x0051U
#define UKE_WMITLV_TAG_PDEV_SET_PARAM       0x0052U
#define UKE_WMITLV_TAG_VDEV_CREATE_FIXED    0x0056U
#define UKE_WMITLV_TAG_VDEV_START_REQ_FIXED 0x0058U
#define UKE_WMITLV_TAG_VDEV_UP_FIXED        0x005CU
#define UKE_WMITLV_TAG_VDEV_STOP_FIXED      0x005DU
#define UKE_WMITLV_TAG_VDEV_DOWN_FIXED      0x005EU
#define UKE_WMITLV_TAG_VDEV_SET_PARAM_FIXED 0x005FU
#define UKE_WMITLV_TAG_VDEV_INSTALL_KEY     0x0060U
#define UKE_WMITLV_TAG_PEER_CREATE          0x0061U
#define UKE_WMITLV_TAG_PEER_DELETE          0x0062U
#define UKE_WMITLV_TAG_PEER_SET_PARAM       0x0064U
#define UKE_WMITLV_TAG_PEER_ASSOC_FIXED     0x0065U
#define UKE_WMITLV_TAG_VHT_RATE_SET         0x0066U
#define UKE_WMITLV_TAG_DBGLOG_CFG           0x00BEU
#define UKE_WMITLV_TAG_VDEV_TXRX_STREAMS    0x019BU
#define UKE_WMITLV_TAG_MGMT_TX_SEND_FIXED   0x01A6U
#define UKE_WMITLV_TAG_SVC_READY_EXT_FIXED  0x01ACU
#define UKE_WMITLV_TAG_INIT_HW_MODE_PARAM   0x0203U
#define UKE_WMITLV_TAG_SOC_HW_MODE_CAPS     0x0212U
#define UKE_WMITLV_TAG_BAND_TO_MAC_PARAM    0x024BU
#define UKE_WMITLV_TAG_MGMT_TX_SEND_PARAMS  0x0284U
#define UKE_WMITLV_TAG_PEER_HE_MCS          0x0285U
#define UKE_WMITLV_TAG_SVC_READY_EXT2_FIXED 0x0334U

/* Verified WMI Command IDs (Host -> Target over CE3) */
#define UKE_WMI_INIT_CMDID                  0x0001U
#define UKE_WMI_START_SCAN_CMDID            0x3001U
#define UKE_WMI_STOP_SCAN_CMDID             0x3002U
#define UKE_WMI_SCAN_CHAN_LIST_CMDID        0x3003U
#define UKE_WMI_PDEV_SET_REGDOMAIN_CMDID    0x4001U
#define UKE_WMI_PDEV_SET_PARAM_CMDID        0x4003U
#define UKE_WMI_VDEV_CREATE_CMDID           0x5001U
#define UKE_WMI_VDEV_START_REQUEST_CMDID    0x5003U
#define UKE_WMI_VDEV_RESTART_REQUEST_CMDID  0x5004U
#define UKE_WMI_VDEV_UP_CMDID               0x5005U
#define UKE_WMI_VDEV_STOP_CMDID             0x5006U
#define UKE_WMI_VDEV_DOWN_CMDID             0x5007U
#define UKE_WMI_VDEV_SET_PARAM_CMDID        0x5008U
#define UKE_WMI_VDEV_INSTALL_KEY_CMDID      0x5009U
#define UKE_WMI_PEER_CREATE_CMDID           0x6001U
#define UKE_WMI_PEER_DELETE_CMDID           0x6002U
#define UKE_WMI_PEER_SET_PARAM_CMDID        0x6004U
#define UKE_WMI_PEER_ASSOC_CMDID            0x6005U
#define UKE_WMI_MGMT_TX_SEND_CMDID          0x7008U
#define UKE_WMI_DBGLOG_CFG_CMDID            0x0001D003U
#define UKE_WMI_SET_CURRENT_COUNTRY_CMDID   0x3A001U
#define UKE_WMI_SET_INIT_COUNTRY_CMDID      0x3A004U

#define UKE_WMI_DBGLOG_CFG_BODY_BYTES           80U
#define UKE_WMI_DBGLOG_MAX_ARGS                 16U
#define UKE_WMI_DBGLOG_PARAM_LOG_LEVEL          1U
#define UKE_WMI_DBGLOG_PARAM_VDEV_ENABLE_BITMAP 4U
#define UKE_WMI_DBGLOG_PARAM_MOD_ENABLE_BITMAP  5U
#define UKE_WMI_DBGLOG_DEFAULT_MOD_LO           0xFFFFFFFFU
#define UKE_WMI_DBGLOG_DEFAULT_MOD_HI           0x0000001FU
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
#define UKE_WMI_DBGLOG_BUF_BYTES                131072U
#else
#define UKE_WMI_DBGLOG_BUF_BYTES                4096U
#endif

#define UKE_WMI_PEER_TYPE_DEFAULT           0U
#define UKE_WMI_PEER_TYPE_SELF              1U

/* Verified QCA6750 WMI_PEER_PARAM_* IDs (from sme_set_peer_authorized / wma_peer_send_phymode) */
#define UKE_WMI_PEER_PARAM_MIMO_PS_STATE    0x01U
#define UKE_WMI_PEER_PARAM_AMPDU            0x02U
#define UKE_WMI_PEER_PARAM_AUTHORIZE        0x03U
#define UKE_WMI_PEER_PARAM_CHWIDTH          0x04U
#define UKE_WMI_PEER_PARAM_NSS              0x05U
#define UKE_WMI_PEER_PARAM_PHYMODE          0x0DU

/* Canonical QCA WMI_PEER_ASSOC peer_flags (qcacld / ath11k enum wmi_tlv_peer_flags) */
#define UKE_WMI_PEER_FLAG_AUTH              0x00000001U
#define UKE_WMI_PEER_FLAG_QOS               0x00000002U
#define UKE_WMI_PEER_FLAG_NEED_PTK_4_WAY    0x00000004U
#define UKE_WMI_PEER_FLAG_NEED_GTK_2_WAY    0x00000010U
#define UKE_WMI_PEER_FLAG_HE                0x00000400U
#define UKE_WMI_PEER_FLAG_HT                0x00001000U
#define UKE_WMI_PEER_FLAG_40MHZ             0x00002000U
#define UKE_WMI_PEER_FLAG_LDPC              0x00010000U
#define UKE_WMI_PEER_FLAG_VHT               0x02000000U
#define UKE_WMI_PEER_FLAG_80MHZ             0x04000000U
#define UKE_WMI_PEER_FLAG_160MHZ            0x40000000U
#define UKE_WMI_PEER_FLAG_PMF               0x08000000U

/* Verified QCA6750 WMI_CIPHER_* & key_flags (from wlan_crypto_cipher_to_wmi_cipher / send_setup_install_key_cmd_tlv) */
#define UKE_WMI_CIPHER_NONE                 0U
#define UKE_WMI_CIPHER_WEP                  1U
#define UKE_WMI_CIPHER_TKIP                 2U
#define UKE_WMI_CIPHER_AES_CCM              4U
#define UKE_WMI_CIPHER_WAPI                 5U
#define UKE_WMI_CIPHER_AES_CMAC             7U
#define UKE_WMI_CIPHER_AES_GCM              9U

/* Verified verbatim from stock qca_cld3_qca6750.ko target_if_crypto_set_key (0x862dc..0x86588)
 * and wlan_cfg80211_translate_key (0x6a090):
 *   PAIRWISE_USAGE = 0x00 (bit 0 = 0), GROUP_USAGE = 0x01 (bit 0 = 1),
 *   TX_USAGE = 0x02 (bit 1 = 1), RX_USAGE = 0x04 (bit 2 = 1).
 */
#define UKE_WMI_KEY_FLAG_PAIRWISE           0x00000000U
#define UKE_WMI_KEY_FLAG_GROUP              0x00000001U
#define UKE_WMI_KEY_FLAG_TX_USAGE           0x00000002U
#define UKE_WMI_KEY_FLAG_RX_USAGE           0x00000004U

/* Verified QCA6750 WMI_CHAN_MODE_* phymodes (exact wmi_host_to_fw_phymode table in qca_cld3_qca6750.ko) */
#define UKE_WMI_PHYMODE_11A                 0U
#define UKE_WMI_PHYMODE_11G                 1U
#define UKE_WMI_PHYMODE_11B                 2U
#define UKE_WMI_PHYMODE_11GONLY             3U
#define UKE_WMI_PHYMODE_11NA_HT20           4U
#define UKE_WMI_PHYMODE_11NG_HT20           5U
#define UKE_WMI_PHYMODE_11NA_HT40           6U
#define UKE_WMI_PHYMODE_11NG_HT40           7U
#define UKE_WMI_PHYMODE_11AC_VHT20          8U
#define UKE_WMI_PHYMODE_11AC_VHT40          9U
#define UKE_WMI_PHYMODE_11AC_VHT80          10U
#define UKE_WMI_PHYMODE_11AC_VHT20_2G       11U
#define UKE_WMI_PHYMODE_11AC_VHT40_2G       12U
#define UKE_WMI_PHYMODE_11AC_VHT80_2G       13U
#define UKE_WMI_PHYMODE_11AC_VHT80_80       14U
#define UKE_WMI_PHYMODE_11AC_VHT160         15U
#define UKE_WMI_PHYMODE_11AX_HE20           16U
#define UKE_WMI_PHYMODE_11AX_HE40           17U
#define UKE_WMI_PHYMODE_11AX_HE80           18U
#define UKE_WMI_PHYMODE_11AX_HE80_80        19U
#define UKE_WMI_PHYMODE_11AX_HE160          20U
#define UKE_WMI_PHYMODE_11AX_HE20_2G        21U
#define UKE_WMI_PHYMODE_11AX_HE40_2G        22U
#define UKE_WMI_PHYMODE_11AX_HE80_2G        23U

/* Verified pre-scan WMI_PDEV_PARAM_* IDs (Spec 05 Sec.5.2) */
#define UKE_WMI_PDEV_PARAM_TX_CHAIN_MASK    0x01U
#define UKE_WMI_PDEV_PARAM_RX_CHAIN_MASK    0x02U
#define UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT2G  0x07U
#define UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT5G  0x08U
#define UKE_WMI_PDEV_PARAM_ANI_ENABLE       0x25U
#define UKE_WMI_PDEV_PARAM_RTS_SIFS_BURST   0x89U

/* Verified WMI Event IDs (Target -> Host over CE2) */
#define UKE_WMI_SERVICE_READY_EVENTID       0x0001U
#define UKE_WMI_READY_EVENTID               0x0002U
#define UKE_WMI_SERVICE_AVAILABLE_EVENTID   0x0003U
#define UKE_WMI_SCAN_EVENTID                0x3001U
#define UKE_WMI_SERVICE_READY_EXT_EVENTID   0x4009U
#define UKE_WMI_SERVICE_READY_EXT2_EVENTID  0x4022U
#define UKE_WMI_VDEV_START_RESP_EVENTID     0x5001U
#define UKE_WMI_VDEV_STOPPED_EVENTID        0x5002U
#define UKE_WMI_VDEV_INSTALL_KEY_COMP_EVTID 0x5003U
#define UKE_WMI_PEER_STA_KICKOUT_EVENTID    0x6001U
#define UKE_WMI_PEER_DELETE_RESP_EVTID      0x6003U
#define UKE_WMI_MGMT_RX_EVENTID             0x7001U
#define UKE_WMI_MGMT_TX_COMPLETION_EVENTID  0x7006U
#define UKE_WMI_ROAM_EVENTID                0xB001U
#define UKE_WMI_ROAM_REASON_BMISS           1U
#define UKE_WMI_DIAG_EVENTID                0x00016005U
#define UKE_WMI_DEBUG_MESG_EVENTID          0x0001D001U
#define UKE_WMI_GRP_REGULATORY_MASK         0xFFFFF000U
#define UKE_WMI_GRP_REGULATORY_BASE         0x0003A000U

/* 802.11 Authentication constants (Open System & WPA3-SAE) */
#define UKE_WMI_AUTH_ALGO_OPEN              0U
#define UKE_WMI_AUTH_ALGO_SAE               3U
#define UKE_WMI_AUTH_ALGO_ANY               0xFFFFU
#define UKE_WMI_AUTH_STATUS_SUCCESS         0U
#define UKE_WMI_AUTH_STATUS_ANTI_CLOG_REQ   76U
#define UKE_WMI_AUTH_STATUS_UNSUP_GROUP     77U
#define UKE_WMI_AUTH_STATUS_SAE_H2E         126U
#define UKE_WMI_SAE_MAX_AUTH_BODY           512U

/* Wire Service IDs (verified in is_service_enabled_tlv & wmi_tlv_attach) */
#define UKE_WMI_WIRE_SVC_EXT_MSG            77U         /* 0x4D: bm32[19] & 0x02 */
#define UKE_WMI_WIRE_SVC_REGULATORY_DB      117U        /* 0x75 (host 131): bm32[29] & 0x02 */
#define UKE_WMI_WIRE_SVC_HOST_MEM_PTR_HI    179U        /* 0xB3: ext[1] & (1<<19) */
#define UKE_WMI_WIRE_SVC_EXT2_MSG           220U        /* 0xDC: ext[2] & (1<<28) */

/* Host Memory Chunk Constants (Spec 04 Sec.2.3 & 2.5) */
#define UKE_WMI_MAX_HOST_MEM_CHUNKS         32U
#define UKE_WMI_HOST_MEM_MAX_CHUNK_BYTES    0x00040000U /* 256 KiB non-contiguous cap */
#define UKE_WMI_HOST_MEM_CONTIG_BYPASS_MASK 0x0000021CU /* req_id in {2,3,4,9} */
#define UKE_WMI_MEM_INFO_NUM_PEERS          0x00000002U /* bit 1 */
#define UKE_WMI_MEM_INFO_NUM_ACTIVE_PEERS   0x00000004U /* bit 2 */
#define UKE_WMI_MEM_INFO_CONTIGUOUS         0x00000008U /* bit 3 */

/* Stock QCA6750 wmi_resource_config sizing */
#define UKE_WMI_CFG_NUM_VDEVS               4U
#define UKE_WMI_CFG_NUM_PEERS               38U         /* num_vdevs(4) + max_sta(32) + 2 */
#define UKE_WMI_CFG_NUM_TIDS                76U         /* ((4+32)*2) + 4 */

/* VDEV & Scan constants (Spec 04 Sec.3.3 - 3.6) */
#define UKE_WMI_VDEV_TYPE_STA               2U
#define UKE_WMI_SCAN_FLAG_PASSIVE           0x00000001U
#define UKE_WMI_SCAN_FLAG_BCAST_PROBE       0x00000002U
#define UKE_WMI_SCAN_FLAG_CCK_RATES         0x00000004U
#define UKE_WMI_SCAN_FLAG_OFDM_RATES        0x00000008U
#define UKE_WMI_SCAN_FLAG_FILTER_PROBE_REQ  0x00000020U
#define UKE_WMI_SCAN_FLAG_STRICT_PASSIVE    0x00010000U
#define UKE_WMI_SCAN_CTRL_ACTIVE_BCAST      0x0000002EU
#define UKE_WMI_SCAN_CTRL_PASSIVE           0x0001002DU
#define UKE_WMI_SCAN_CTRL_EXT_PASSIVE       0x00000004U
#define UKE_WMI_SCAN_NOTIFY_ALL_BASE        0x000001FFU
#define UKE_WMI_SCAN_STOP_ONE               0x00000000U
#define UKE_WMI_CANCEL_POWER 1U
#define UKE_WMI_CANCEL_TASK  2U
#define UKE_WMI_SCAN_STOP_ALL               0x04000000U

#define UKE_WMI_SCAN_EVT_STARTED            0x0001U
#define UKE_WMI_SCAN_EVT_COMPLETED          0x0002U
#define UKE_WMI_SCAN_EVT_BSS_CHAN           0x0004U
#define UKE_WMI_SCAN_EVT_FOREIGN_CHAN       0x0008U
#define UKE_WMI_SCAN_EVT_DEQUEUED           0x0010U
#define UKE_WMI_SCAN_EVT_PREEMPTED          0x0020U
#define UKE_WMI_SCAN_EVT_START_FAILED       0x0040U
#define UKE_WMI_SCAN_EVT_RESTARTED          0x0080U
#define UKE_WMI_SCAN_EVT_FOREIGN_EXIT       0x0100U

/* WMI_SCAN_CHAN_LIST_CMDID (0x3003) & wmi_channel flags */
#define UKE_WMI_SCAN_CHAN_LIST_MAX_PER_CMD  58U
#define UKE_WMI_SCAN_CHAN_FLAG_APPEND       0x00000001U
#define UKE_WMI_SCAN_CHAN_FLAG_MAX_BW_PRES  0x00000002U
#define UKE_WMI_CHAN_MODE_11A               0U
#define UKE_WMI_CHAN_MODE_11G               1U
#define UKE_WMI_CHAN_INFO_PASSIVE           0x00000080U
#define UKE_WMI_CHAN_INFO_DFS               0x00000400U
#define UKE_WMI_CHAN_INFO_ALLOW_HT          0x00000800U
#define UKE_WMI_CHAN_INFO_ALLOW_VHT         0x00001000U
#define UKE_WMI_CHAN_INFO_ALLOW_HE          0x00020000U
#define UKE_WMI_RECENT_EVT_CAP              8U

/* Default Gate F3 2.4 GHz (ch 1-13) + 5 GHz (25 std ch incl. full UNII-2C) = 38 channels */
#define UKE_WMI_DEFAULT_SCAN_CHAN_COUNT     38U
#define UKE_WMI_MAX_SCAN_CHANNELS           64U

/* Default timeouts (ms) */
#define UKE_WMI_HTC_CONN_TIMEOUT_MS         3000U
#define UKE_WMI_BOOT_EVENT_TIMEOUT_MS       5000U
#define UKE_WMI_CREDIT_TIMEOUT_MS           2000U
#define UKE_WMI_REG_DRAIN_MS                150U
#define UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS     15000U

/* Diagnostic step codes */
#define UKE_WMI_STEP_NONE                   0U
#define UKE_WMI_STEP_HTC_CONNECT_HTT        1U
#define UKE_WMI_STEP_HTC_CONNECT_WMI        2U
#define UKE_WMI_STEP_HTC_CONNECT_WMAC       3U
#define UKE_WMI_STEP_HTC_SETUP_COMPLETE     4U
#define UKE_WMI_STEP_WAIT_SVC_READY         5U
#define UKE_WMI_STEP_WAIT_SVC_READY_EXT     6U
#define UKE_WMI_STEP_WAIT_SVC_READY_EXT2    7U
#define UKE_WMI_STEP_ALLOC_HOST_MEM         8U
#define UKE_WMI_STEP_SEND_WMI_INIT          9U
#define UKE_WMI_STEP_WAIT_WMI_READY         10U
#define UKE_WMI_STEP_SET_REGDOMAIN          11U
#define UKE_WMI_STEP_VDEV_CREATE            12U
#define UKE_WMI_STEP_START_SCAN             13U
#define UKE_WMI_STEP_POLL_SCAN              14U
#define UKE_WMI_STEP_STOP_SCAN              15U
#define UKE_WMI_STEP_DONE                   16U
#define UKE_WMI_STEP_DP_UMAC_INIT           17U
#define UKE_WMI_STEP_DP_HTT_ATTACH          18U
#define UKE_WMI_STEP_PDEV_SET_PARAM         19U

/* Status / Error codes (0 = success) */
#define UKE_WMI_OK                          0U
#define UKE_WMI_ERR_INVALID_ARG             1U
#define UKE_WMI_ERR_NOT_READY               2U
#define UKE_WMI_ERR_CE_TX                   3U
#define UKE_WMI_ERR_HTC_CONNECT_TIMEOUT     4U
#define UKE_WMI_ERR_HTC_CONNECT_FAILED      5U
#define UKE_WMI_ERR_NO_CREDITS              6U
#define UKE_WMI_ERR_SVC_READY_TIMEOUT       7U
#define UKE_WMI_ERR_SVC_EXT_TIMEOUT         8U
#define UKE_WMI_ERR_SVC_EXT2_TIMEOUT        9U
#define UKE_WMI_ERR_HOST_MEM_LIMIT          10U
#define UKE_WMI_ERR_HOST_MEM_ALLOC          11U
#define UKE_WMI_ERR_WMI_READY_TIMEOUT       12U
#define UKE_WMI_ERR_WMI_READY_STATUS        13U
#define UKE_WMI_ERR_PKT_TOO_LARGE           14U
#define UKE_WMI_ERR_SCAN_START_FAILED       15U
#define UKE_WMI_ERR_SCAN_TIMEOUT            16U
#define UKE_WMI_ERR_WDOG_FIRED              17U
#define UKE_WMI_ERR_DP_UMAC_INIT            18U
#define UKE_WMI_ERR_DP_HTT_ATTACH           19U
#define UKE_WMI_ERR_VDEV_START_TIMEOUT      20U
#define UKE_WMI_ERR_VDEV_START_STATUS       21U
#define UKE_WMI_ERR_VDEV_STOP_TIMEOUT       22U
#define UKE_WMI_ERR_MGMT_TX_DMA             23U
#define UKE_WMI_ERR_AUTH_TIMEOUT            24U
#define UKE_WMI_ERR_AUTH_REJECTED           25U
#define UKE_WMI_ERR_ASSOC_TIMEOUT           26U
#define UKE_WMI_ERR_ASSOC_REJECTED          27U
#define UKE_WMI_ERR_SCAN_QUIESCED           28U

typedef UKE_WPSS_WIFI_AP_INFO UKE_WMI_SCAN_AP;

typedef struct _UKE_WMI_HOST_MEM_REQ {
    UINT32 ReqId;
    UINT32 UnitSize;
    UINT32 NumUnitInfo;
    UINT32 NumMaxUnits;
} UKE_WMI_HOST_MEM_REQ;

typedef struct _UKE_WMI_HOST_MEM_CHUNK {
    UINT32 ReqId;
    UINT32 SizeBytes;       /* Wire size = units * align4(unit_size) */
    UINT32 AllocBytes;      /* 4 KiB-aligned SMMU mapping size */
    UINT32 Reserved0;
    UINT64 Iova;
    UINT64 Pa;
} UKE_WMI_HOST_MEM_CHUNK;

struct _UKE_WMI_CTX;

typedef UINT64 (*UKE_WMI_GET_TIME_US_FN)(void *userCtx);
typedef void   (*UKE_WMI_DELAY_US_FN)(void *userCtx, UINT32 microseconds);
typedef UINT32 (*UKE_WMI_CHECK_WDOG_FN)(void *userCtx);
typedef UINT32 (*UKE_WMI_STAGE_HOOK_FN)(void *userCtx, struct _UKE_WMI_CTX *wmiCtx);
typedef void   (*UKE_WMI_POLL_TICK_FN)(void *userCtx);
typedef void   (*UKE_WMI_ON_MGMT_RX_FN)(
    void *userCtx,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT32 chanFreqMhz,
    INT32 rssiDbm
);
typedef UINT32 (*UKE_WMI_ALLOC_MGMT_TX_DMA_FN)(
    void *userCtx,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT64 *outIova,
    UINT32 *outDescId
);
typedef void   (*UKE_WMI_FREE_MGMT_TX_DMA_FN)(
    void *userCtx,
    UINT32 descId,
    UINT32 status
);
typedef void   (*UKE_WMI_ON_HTT_T2H_FN)(
    void *userCtx,
    const UINT8 *httBody,
    UINT32 httLen
);
typedef void   (*UKE_WMI_ON_LINK_LOST_FN)(
    void *userCtx,
    UINT32 vdevId,
    UINT32 reason
);

/*
 * Allocate 4 KiB-aligned contiguous DMA chunk, zero + PoC flush it, map into
 * SMMU at [0xB0200000..0xC0000000), and return its IOVA/PA. Return 0 on success.
 */
typedef UINT32 (*UKE_WMI_ALLOC_MAP_CHUNK_FN)(
    void *userCtx,
    UINT32 reqId,
    UINT32 allocBytes,
    UINT64 *outIova,
    UINT64 *outPa
);

typedef struct _UKE_WMI_OPS {
    UKE_WMI_GET_TIME_US_FN       GetTimeUs;
    UKE_WMI_DELAY_US_FN          DelayUs;
    UKE_WMI_ALLOC_MAP_CHUNK_FN   AllocMapHostChunk;
    UKE_WMI_CHECK_WDOG_FN        CheckWdogFired;
    UKE_WMI_STAGE_HOOK_FN        BeforeSetupComplete; /* Invoked before HTC_MSG_SETUP_COMPLETE_EX (UMAC SRNG init) */
    UKE_WMI_STAGE_HOOK_FN        OnWmiReady;          /* Invoked after WMI_READY status==0 (HTT attach target) */
    UKE_WMI_POLL_TICK_FN         OnPollTick;          /* Invoked per WMI poll iteration (DP RX drain/replenish) */
    void                        *UserCtx;
    UINT32                       ConnectOptionalServices; /* 1 = connect 0x0300 & 0x0107 if CE7 ready */
    UINT32                       ConnectHttService;       /* 1 = connect HTT_DATA_MSG_SVC (0x0300) on CE4/CE1 */
    UKE_WMI_ON_MGMT_RX_FN        OnMgmtRxFrame;       /* Optional callback for all 802.11 mgmt RX frames */
    UKE_WMI_ALLOC_MGMT_TX_DMA_FN AllocMgmtTxDma;      /* Optional DMA slot allocator for WMI_MGMT_TX_SEND */
    UKE_WMI_FREE_MGMT_TX_DMA_FN  FreeMgmtTxDma;       /* Optional DMA slot releaser on WMI_MGMT_TX_COMPLETION */
    UKE_WMI_ON_HTT_T2H_FN        OnHttT2h;            /* Optional callback for CE1 HTT T2H payloads */
    UINT32                     (*ScanQuiescing)(void *userCtx);
    UKE_WMI_ON_LINK_LOST_FN      OnLinkLost;          /* Optional callback for FW BMISS / PEER_STA_KICKOUT */
} UKE_WMI_OPS;

typedef struct _UKE_WMI_CTX {
    UKE_CE_STATE              *Ce;
    UKE_WMI_OPS                Ops;
    UKE_HTC_READY_INFO         HtcReady;

    /* HTC endpoint & credit state */
    UINT8                      WmiEpId;
    UINT8                      HttEpId;
    UINT8                      WmacEpId;
    UINT8                      EpSeqNo[UKE_HTC_MAX_ENDPOINTS];
    UINT16                     WmiMaxMsgSize;
    UINT16                     HttMaxMsgSize;
    UINT16                     CreditSize;
    UINT16                     ReservedHtc;
    UINT32                     PauseCe1Drain;
    UINT32                     InitialWmiCredits;
    UINT32                     WmiTxCredits;
    UINT32                     WmiTxCreditsPerMaxMsg;
    UINT32                     EpCredits[UKE_HTC_MAX_ENDPOINTS];
    UINT32                     HtcCreditReqCount;
    UINT32                     HtcCreditsReturned;
    UINT32                     HtcCreditOnlyRxCount;
    UINT32                     HtcUnhandledRecordCount;
    UINT32                     SetupCompleteSent;

    /* Pending EP0 CONNECT_SERVICE_RESPONSE capture */
    UINT32                     WaitConnRespActive;
    UINT16                     WaitConnRespSvcId;
    UINT8                      WaitConnRespStatus;
    UINT8                      WaitConnRespEpId;
    UINT16                     WaitConnRespMaxMsg;
    UINT16                     WaitConnRespDone;

    /* WMI boot & service capability state */
    UINT32                     LastStep;
    UINT32                     ServiceReadyReceived;
    UINT32                     ServiceReadyExtReceived;
    UINT32                     ServiceReadyExt2Received;
    UINT32                     WmiInitSent;
    UINT32                     WmiReadyReceived;
    UINT32                     RegdomainSent;
    UINT32                     RegChanListEvents;
    UINT32                     PdevParamsSent;
    UINT32                     ScanChanListSent;
    UINT32                     VdevCreated;
    UINT32                     SvcExtRequired;
    UINT32                     SvcExt2Required;
    UINT32                     SvcPtrHiEnabled;
    UINT32                     SvcRegdbOffload;

    UINT32                     SvcBitmap[32];           /* wire svc 0..127 (4 bits/dword) */
    UINT32                     SvcExtBitmap[8];         /* wire svc 128..255 (32 bits/dword) */
    UINT32                     SvcExtDwords;
    UINT32                     SvcAvailBitmap[8];       /* wire svc 256+ (32 bits/dword) */
    UINT32                     SvcAvailDwords;

    UINT32                     FwSwVersion;
    UINT32                     FwSwVersion1;
    UINT32                     FwAbiVersion[6];
    UINT32                     FwReadyStatus;
    UINT32                     TxRxChainmask;
    UINT32                     DefaultDbsHwModeIdx;
    UINT32                     Low2GhzChan;
    UINT32                     High2GhzChan;
    UINT32                     Low5GhzChan;
    UINT32                     High5GhzChan;
    UINT32                     NumHwModes;
    UINT32                     HwModeIds[8];
    UINT32                     SelectedHwModeId;
    UINT8                      MacAddr[6];
    UINT8                      ReservedMac[2];

    /* Host memory requests & allocated chunks */
    UINT32                     HostMemReqCount;
    UKE_WMI_HOST_MEM_REQ       HostMemReqs[UKE_WMI_MAX_HOST_MEM_CHUNKS];
    UINT32                     HostMemChunkCount;
    UINT64                     HostMemTotalBytes;
    UKE_WMI_HOST_MEM_CHUNK     HostMemChunks[UKE_WMI_MAX_HOST_MEM_CHUNKS];

    /* WMI TX/RX telemetry */
    UINT32                     WmiTxCmdCount;
    UINT32                     WmiRxEvtCount;
    UINT32                     LastWmiEventId;
    UINT32                     Ce1DrainedCount;
    UINT32                     Ce7DrainedCount;
    UINT32                     MgmtRxDropCount;
    UINT32                     RecentEventCount;
    UINT32                     RecentEventIds[UKE_WMI_RECENT_EVT_CAP];

    /* Scan state & deduplicated AP table */
    UINT32                     ScanSeq;
    UINT32                     ScanActive;
    UINT32                     ActiveScanId;
    UINT32                     ActiveScanReqId;
    UINT32                     ChannelsRequested;
    UINT32                     ScanDurationMs;
    UINT32                     ScanSent;
    UINT32                     ScanStarted;
    UINT32                     ScanCompleted;
    UINT32                     ScanStartFailed;
    UINT32                     ScanTimedOut;
    UINT32                     ScanStopped;
    UINT32                     ScanEventsCount;
    UINT32                     ScanEventMask;
    UINT32                     ScanCompletedReason;
    UINT32                     LastScanChannelFreq;
    UINT32                     MgmtRxCount;
    UINT32                     BeaconRxCount;
    UINT32                     ProbeRespRxCount;
    UINT32                     ApCount;
    UINT32                     XiaomiF29fFound;
    UINT32                     XiaomiF29fIndex;
    UKE_WMI_SCAN_AP            Aps[UKE_WPSS_MAX_SCAN_APS];

    /* Firmware WMI debug/diag & CE7 capture ring */
    UINT32                     DbgLogEventCount;
    UINT32                     DiagEventCount;
    UINT32                     Ce7CapturedCount;
    UINT32                     DbgLogDropCount;
    UINT32                     DbgLogBytesCaptured;
    UINT8                      DbgLogBuf[UKE_WMI_DBGLOG_BUF_BYTES];

    /* STA VDEV / Auth / Assoc / Mgmt-TX event capture state */
    UINT32                     VdevStartRespReceived;
    UINT32                     VdevStartRespVdevId;
    UINT32                     VdevStartRespStatus;
    UINT32                     VdevStoppedReceived;
    UINT32                     VdevStoppedVdevId;
    UINT32                     MgmtTxCompCount;
    UINT32                     LastMgmtTxCompDescId;
    UINT32                     LastMgmtTxCompStatus;
    UINT16                     MgmtSeqNum;
    UINT16                     ReservedSta0;

    UINT32                     ConnectCaptureActive;
    UINT8                      ConnectTargetBssid[6];
    UINT8                      ReservedSta1[2];
    UINT32                     ConnectedChanFreqMhz;
    UINT32                     MgmtRxAuthReceived;
    UINT16                     MgmtRxAuthAlgo;
    UINT16                     MgmtRxAuthSeq;
    UINT16                     MgmtRxAuthStatus;
    UINT16                     MgmtRxAuthExpectedAlgo;
    UINT16                     MgmtRxAuthExpectedSeq;
    UINT16                     MgmtRxAuthBodyLen;
    UINT8                      MgmtRxAuthBody[UKE_WMI_SAE_MAX_AUTH_BODY];
    UINT32                     MgmtRxAssocRespReceived;
    UINT16                     MgmtRxAssocRespCapInfo;
    UINT16                     MgmtRxAssocRespStatus;
    UINT16                     MgmtRxAssocRespAid;
    UINT16                     MgmtRxAssocRespIeLen;
    UINT8                      MgmtRxAssocRespIes[512];
    UINT32                     AssocQcnPresent;
    UINT32                     AssocQcnHeMcs13Supp80;
    UINT32                     AssocQcnHeMcs13Supp160;
    UINT32                     AssocHeMcs1213Map;
    UINT32                     MgmtRxDeauthCount;
    UINT16                     MgmtRxDeauthReason;
    UINT16                     ReservedSta3;
    UINT32                     RoamBmissEventCount;
    UINT32                     PeerKickoutEventCount;
    UINT32                     KeyInstallCompCount;
    UINT32                     LastKeyCompIdx;
    UINT32                     LastKeyCompFlags;
    UINT32                     LastKeyCompStatus;
    UINT32                     PeerDeleteRespReceived;
    UINT32                     PeerDeleteRespCount;
    UINT32                     CsaSwitchCount;

    /* Heap-resident TX/RX/Cmd buffers (ZERO large arrays on kernel stack!) */
    UINT8                      TxBuf[UKE_WMI_MAX_PKT_BYTES];
    UINT8                      RxBuf[UKE_WMI_MAX_PKT_BYTES];
    UINT8                      CmdScratch[UKE_WMI_CMD_SCRATCH_BYTES];
    UINT8                      MgmtFrameScratch[512];
} UKE_WMI_CTX;

/* Service bitmap query (exact 4-bit/dword 0..127 and 32-bit/dword 128+ rules) */
int UkeWmiIsServiceEnabled(const UKE_WMI_CTX *ctx, UINT32 wireSvcId);

/* Parse HTC RX trailer records (HTC_RECORD_CREDITS = 0x01) */
int UkeWmiProcessHtcTrailer(
    UKE_WMI_CTX *ctx,
    const UINT8 *trailer,
    UINT32 trailerLen
);

/* Parse one raw 802.11 Beacon / Probe Response frame into ctx->Aps[] */
int UkeWmiParseMgmtFrame80211(
    UKE_WMI_CTX *ctx,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT32 chanFreqMhz,
    INT32 rssiDbm
);

/* Pump up to one packet from CE2 (plus silently draining CE1/CE7) */
UINT32 UkeWmiPumpRxOnce(UKE_WMI_CTX *ctx);

/*
 * Full Gate F3 HTC + WMI TLV Boot + Host Chunks + WMI_READY + Regdomain + STA VDEV 0.
 * Consumes pre-captured HTC_READY from Gate F2b (never waits for HTC_READY twice!).
 */
UINT32 UkeWmiInit(
    UKE_WMI_CTX *ctx,
    UKE_CE_STATE *ce,
    const UKE_HTC_READY_INFO *htcReady,
    const UKE_WMI_OPS *ops
);

/* Explicit WMI_PDEV_SET_REGDOMAIN_CMDID (0x4001, pdev_id=0) helper */
UINT32 UkeWmiSendSetRegdomain(
    UKE_WMI_CTX *ctx,
    UINT32 regDomain,
    UINT32 rd2g,
    UINT32 rd5g,
    UINT32 ctl2g,
    UINT32 ctl5g,
    UINT32 dfsDomain
);

/* Explicit WMI_PDEV_SET_PARAM_CMDID (0x4003, 16 B exact, pdev_id=0) helper */
UINT32 UkeWmiSendPdevSetParam(
    UKE_WMI_CTX *ctx,
    UINT32 paramId,
    UINT32 paramValue
);

/* Explicit WMI_VDEV_CREATE_CMDID (0x5001, 88 B exact, vdev_id=0 STA, pdev_id=0) */
UINT32 UkeWmiCreateStaVdev(UKE_WMI_CTX *ctx);

/* Explicit WMI_SCAN_CHAN_LIST_CMDID (0x3003, pdev_id=0) helper */
UINT32 UkeWmiSendScanChanList(
    UKE_WMI_CTX *ctx,
    const UINT32 *chanList,
    UINT32 chanCount
);

/* Explicit WMI_STOP_SCAN_CMDID (0x3002, 24 B exact, pdev_id=0) */
UINT32 UkeWmiStopScan(UKE_WMI_CTX *ctx, UINT32 stopAll);

/*
 * Run active (broadcast probe) or passive Wi-Fi scan across 2.4G + 5G channels.
 * If chanList == NULL or chanCount == 0, uses the default 29-channel 2.4G+5G table.
 */
UINT32 UkeWmiRunScan(
    UKE_WMI_CTX *ctx,
    const UINT32 *chanList,
    UINT32 chanCount,
    UINT32 passiveOnly,
    UINT32 timeoutMs
);

/* Retrieve default 29-channel 2.4 GHz (ch 1-13) + 5 GHz (16 ch) frequency table */
const UINT32 *UkeWmiGetDefaultScanChannels(UINT32 *outCount);

/* Firmware WMI_DBGLOG_CFG_CMDID (0x0001D003) & debug/diag capture helpers */
void UkeWmiResetDbglogCapture(UKE_WMI_CTX *ctx);
UINT32 UkeWmiBuildDbglogCfgCmd(
    UINT8 *outBuf,
    UINT32 outBufLen,
    UINT32 param,
    UINT32 value,
    const UINT32 *args,
    UINT32 numArgs
);
UINT32 UkeWmiSendDbglogCfg(
    UKE_WMI_CTX *ctx,
    UINT32 param,
    UINT32 value,
    const UINT32 *args,
    UINT32 numArgs
);
UINT32 UkeWmiEnableFwDbglog(
    UKE_WMI_CTX *ctx,
    UINT32 logLevel,
    UINT32 modBitmapLo,
    UINT32 modBitmapHi
);

/* =========================================================================
 * Stage 1 STA Connect / Auth / Assoc / Key / Mgmt-TX WMI Primitives
 * Verified verbatim against stock Pad 7 qca_cld3_qca6750.ko.
 * ========================================================================= */

typedef struct _UKE_WMI_VDEV_START_PARAMS {
    UINT32 VdevId;
    UINT32 IsRestart;
    UINT32 ChanFreqMhz;
    UINT32 CenterFreq1Mhz;
    UINT32 CenterFreq2Mhz;
    UINT32 PhyMode;
    UINT32 BeaconInterval;
    UINT32 DtimPeriod;
    UINT32 Flags;           /* bit0=hidden, bit1=pmf, bit2=ldpc; bit3 (0x08) always added */
    UINT32 IsDfs;
    UINT32 HeOps;
    UINT8  MaxPowerDbm;
    UINT8  SsidLen;
    UINT8  Ssid[32];
} UKE_WMI_VDEV_START_PARAMS;

typedef struct _UKE_WMI_PEER_ASSOC_PARAMS {
    UINT32 VdevId;
    UINT8  PeerMac[6];
    UINT16 AssocId;
    UINT32 NewAssoc;
    UINT32 PeerFlags;
    UINT32 PeerCaps;
    UINT32 ListenInterval;
    UINT32 HtCaps;
    UINT32 VhtCaps;
    UINT32 MaxMpdu;
    UINT32 MpduDensity;
    UINT32 RateCaps;
    UINT32 Nss;
    UINT32 PhyMode;
    UINT32 NumLegacyRates;
    UINT8  LegacyRates[16];
    UINT32 NumHtRates;
    UINT8  HtRates[16];
    UINT32 VhtValid;
    UINT32 VhtRxMaxRate;
    UINT32 VhtRxMcsSet;
    UINT32 VhtTxMaxRate;
    UINT32 VhtTxMcsSet;
    UINT32 VhtTxMaxMcsNss;
    UINT32 HeValid;
    UINT32 HeCapInfo;       /* HE MAC Cap Info bytes [0..3] */
    UINT32 HeCapInfoExt;    /* HE MAC Cap Info bytes [4..5] */
    UINT32 HeCapPhyInfo[3]; /* HE PHY Cap Info bytes [0..10] packed into 3 u32s */
    UINT32 HeOps;           /* HE Operation params */
    UINT32 HeMcsCount;      /* 1 for <=80 MHz, 2 for 160 MHz (80 + 160 MCS entries) */
    UINT32 HeRxMcsMap;      /* e.g. 0x0000FFFA (2x2 MCS 0-11) */
    UINT32 HeTxMcsMap;      /* e.g. 0x0000FFFA (2x2 MCS 0-11) */
    UINT32 HeRxMcsMap2;     /* second (160 MHz) entry; 0 = reuse first map */
    UINT32 HeTxMcsMap2;     /* second (160 MHz) entry; 0 = reuse first map */
} UKE_WMI_PEER_ASSOC_PARAMS;

typedef struct _UKE_WMI_INSTALL_KEY_PARAMS {
    UINT32 VdevId;
    UINT8  PeerMac[6];
    UINT16 KeyLen;
    UINT32 KeyIndex;
    UINT32 KeyFlags;        /* UKE_WMI_KEY_FLAG_* */
    UINT32 KeyCipher;       /* UKE_WMI_CIPHER_* */
    UINT16 KeyTxMicLen;     /* Non-zero (8) for TKIP */
    UINT16 KeyRxMicLen;     /* Non-zero (8) for TKIP */
    UINT8  KeyRsc[8];
    UINT8  KeyTsc[8];
    UINT8  KeyData[64];
} UKE_WMI_INSTALL_KEY_PARAMS;

typedef struct _UKE_WMI_STA_CONNECT_PARAMS {
    UINT32 VdevId;
    UINT8  Bssid[6];
    UINT8  SsidLen;
    UINT8  IsProtected;     /* 1 = WPA2/WPA3 RSNA (set NEED_PTK_4_WAY, wait for key install) */
    UINT8  IsMfp;           /* 1 = 802.11w Protected Management Frames enabled */
    UINT8  ApHasVht;        /* 1 = AP advertised VHT Capabilities (IE 191) */
    UINT8  ApHasHe;         /* 1 = AP advertised HE Capabilities (Ext IE 255/35) */
    UINT8  ApBwMhz;         /* 0/20/40/80/160 MHz parsed from AP HT/VHT/HE Op IEs */
    UINT8  Ssid[32];
    UINT32 ChanFreqMhz;
    UINT32 CenterFreq1Mhz;  /* 0 = same as ChanFreqMhz */
    UINT32 CenterFreq2Mhz;  /* 0 = none; 160 MHz center for HE160/VHT160 */
    UINT32 ApPhyMode;       /* 0 = auto, or UKE_WMI_PHYMODE_* */
    UINT32 ApVhtCaps;
    UINT32 ApHeMacInfo;
    UINT32 ApHeMacInfoExt;
    UINT32 ApHePhyInfo[3];
    UINT32 ApHeOps;
    UINT16 BeaconInterval;
    UINT16 CapInfo;
    UINT16 RsnIeLen;
    UINT16 ExtraIeLen;
    UINT8  RsnIe[128];      /* Full IE including 0x30 tag + length byte */
    UINT8  ExtraIes[128];
    UINT32 TimeoutMs;
} UKE_WMI_STA_CONNECT_PARAMS;

typedef struct _UKE_WMI_STA_CONNECT_RESULT {
    UINT32 WmiError;
    UINT32 ConnectStep;
    UINT32 NegotiatedPhyMode;
    UINT32 NegotiatedCenterFreq1Mhz;
    UINT32 NegotiatedCenterFreq2Mhz;
    UINT32 NegotiatedLinkSpeedKbps;
    UINT32 NegotiatedHeMcs1213Map; /* AP QCN supp80|supp160<<8 & FW mask */
    UINT32 AssocQcnPresent;
    UINT32 AssocQcnSupp80;
    UINT32 AssocQcnSupp160;
    UINT16 AuthStatus;
    UINT16 AssocStatus;
    UINT16 AssocId;
    UINT16 AssocReqIeLen;
    UINT16 AssocRespIeLen;
    UINT16 AssocRespCapInfo;
    UINT8  AssocReqIes[320];
    UINT8  AssocRespIes[512];
} UKE_WMI_STA_CONNECT_RESULT;

/* Explicit WMI_VDEV_SET_PARAM_CMDID (0x5008, 16 B exact) */
UINT32 UkeWmiSendVdevSetParamCmd(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 paramId,
    UINT32 paramValue
);

/* Explicit WMI_PEER_CREATE_CMDID (0x6001, 24 B exact) */
UINT32 UkeWmiSendPeerCreate(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6],
    UINT32 peerType
);

/* Explicit WMI_PEER_DELETE_CMDID (0x6002, 20 B exact) */
UINT32 UkeWmiSendPeerDelete(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6]
);

/* Explicit WMI_PEER_SET_PARAM_CMDID (0x6004, 24 B exact) */
UINT32 UkeWmiSendPeerSetParam(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6],
    UINT32 paramId,
    UINT32 paramValue
);

/* Explicit WMI_VDEV_START_REQUEST (0x5003, 168 B) / RESTART (0x5004, 164 B) */
UINT32 UkeWmiSendVdevStart(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_VDEV_START_PARAMS *params
);
UINT32 UkeWmiWaitVdevStartResp(UKE_WMI_CTX *ctx, UINT32 timeoutMs);

/* Explicit WMI_VDEV_UP (0x5005, 40 B), DOWN (0x5007, 8 B), STOP (0x5006, 12 B) */
UINT32 UkeWmiSendVdevUp(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT16 assocId,
    const UINT8 bssid[6]
);
UINT32 UkeWmiSendVdevDown(UKE_WMI_CTX *ctx, UINT32 vdevId);
UINT32 UkeWmiSendVdevStop(UKE_WMI_CTX *ctx, UINT32 vdevId);
UINT32 UkeWmiWaitVdevStopped(UKE_WMI_CTX *ctx, UINT32 timeoutMs);

/* Explicit WMI_PEER_ASSOC_CMDID (0x6005, 0x12C + align4(legacy) + align4(ht) B) */
UINT32 UkeWmiSendPeerAssoc(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_PEER_ASSOC_PARAMS *params
);

/* Explicit WMI_VDEV_INSTALL_KEY_CMDID (0x5009, 108 + align4(keyLen) B) */
UINT32 UkeWmiSendInstallKey(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_INSTALL_KEY_PARAMS *params
);

/* Explicit WMI_MGMT_TX_SEND_CMDID (0x7008, 60 + align4(min(frameLen, 64)) B) */
UINT32 UkeWmiSendMgmtTx(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 chanFreqMhz,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT64 frameIova,
    UINT32 descId
);

/* Pure-C 802.11 Management Frame Builders (Auth Req, Assoc Req, Deauth) */
UINT32 UkeWmiBuild80211AuthReq(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 authAlgo,
    UINT16 authSeq,
    UINT16 statusCode,
    const UINT8 *extraIes,
    UINT32 extraIeLen
);

UINT32 UkeWmiBuild80211AssocReq(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 capInfo,
    UINT16 listenInterval,
    const UINT8 *ssid,
    UINT8 ssidLen,
    UINT32 is5Ghz,
    const UINT8 *rsnIe,
    UINT32 rsnIeLen,
    const UINT8 *extraIes,
    UINT32 extraIeLen
);

UINT32 UkeWmiBuild80211Deauth(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 reasonCode
);

/* Pure-C AP Beacon/ProbeResp IE -> Wi-Fi 6/5/4 channel plan helper */
void UkeWmiPopulatePlanFromApIes(
    UINT32 chanFreqMhz,
    const UINT8 *ieStream,
    UINT32 ieStreamLen,
    UKE_WMI_STA_CONNECT_PARAMS *ioParams
);

/* Extended 802.11 Assoc Req builder with optional VHT (IE 191) and HE (Ext IE 255/35) capabilities */
UINT32 UkeWmiBuild80211AssocReqEx(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 capInfo,
    UINT16 listenInterval,
    const UINT8 *ssid,
    UINT8 ssidLen,
    UINT32 is5Ghz,
    UINT32 enableVht,
    UINT32 enableHe,
    const UINT8 *rsnIe,
    UINT32 rsnIeLen,
    const UINT8 *extraIes,
    UINT32 extraIeLen
);

typedef struct _UKE_WMI_RX_AUTH_FRAME {
    UINT16 AuthAlgo;
    UINT16 AuthSeq;
    UINT16 StatusCode;
    UINT16 BodyLen;                           /* bytes starting at frame+24 (excludes 24B MAC hdr) */
    UINT8  Body[UKE_WMI_SAE_MAX_AUTH_BODY];
} UKE_WMI_RX_AUTH_FRAME;

/* SAE Commit / Confirm payload builders (bytes after 6-byte Auth fixed header) */
int UkeWmiBuildSaeCommitPayload(
    UINT8 isH2e,
    UINT16 finiteCyclicGroup,
    const UINT8 *scalar,
    UINT32 scalarLen,
    const UINT8 *element,
    UINT32 elementLen,
    const UINT8 *antiCloggingToken,
    UINT32 antiCloggingTokenLen,
    const UINT8 *rejectedGroups,
    UINT32 rejectedGroupsLen,
    UINT8 *outBuf,
    UINT32 outCap,
    UINT32 *outLen
);

int UkeWmiBuildSaeConfirmPayload(
    UINT16 sendConfirm,
    const UINT8 *confirm,
    UINT32 confirmLen,
    UINT8 *outBuf,
    UINT32 outCap,
    UINT32 *outLen
);

/* Composable STA connect stages (used directly by SAE & wrapped by UkeWmiConnectSta) */
UINT32 UkeWmiStaPrepareChannel(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *params,
    UINT32 *outStartPhyMode,
    UINT32 *outStartCenter1,
    UKE_WMI_STA_CONNECT_RESULT *outResult
);

UINT32 UkeWmiStaExchangeAuthFrame(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 chanFreqMhz,
    const UINT8 bssid[6],
    UINT16 authAlgo,
    UINT16 txAuthSeq,
    UINT16 statusCode,
    const UINT8 *authPayload,
    UINT32 authPayloadLen,
    UINT16 expectedRxSeq,
    UINT32 timeoutMs,
    UKE_WMI_RX_AUTH_FRAME *outRxAuth
);

UINT32 UkeWmiStaAssocAndUp(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *params,
    UINT32 startPhyMode,
    UINT32 startCenter1,
    UKE_WMI_STA_CONNECT_RESULT *outResult
);

void UkeWmiStaCleanupFailedConnect(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 bssid[6],
    UINT32 vdevStarted
);

typedef struct _UKE_WMI_STA_CSA_PARAMS {
    UINT32 VdevId;
    UINT8  Bssid[6];
    UINT16 AssocId;
    UINT32 NewChanFreqMhz;
    UINT32 NewCenter1Mhz;   /* 0 = auto-compute from CurrentPhyMode & NewChanFreqMhz */
    UINT32 NewCenter2Mhz;   /* 0 = auto; 160 MHz center for HE160/VHT160 */
    UINT32 NewBwMhz;        /* 0 = auto, or 20/40/80/160 */
    UINT32 CurrentPhyMode;  /* Current negotiated UKE_WMI_PHYMODE_* */
    UINT32 HeMcs1213Map;    /* Current 4K-QAM map; 0 = none */
    UINT32 BeaconInterval;
    UINT32 HeOps;
    UINT8  IsMfp;
    UINT8  SsidLen;
    UINT8  Ssid[32];
    UINT32 TimeoutMs;
} UKE_WMI_STA_CSA_PARAMS;

typedef struct _UKE_WMI_STA_CSA_RESULT {
    UINT32 WmiError;
    UINT32 NewChanFreqMhz;
    UINT32 NewCenter1Mhz;
    UINT32 NewCenter2Mhz;
    UINT32 NewPhyMode;
    UINT32 NewLinkSpeedKbps;
} UKE_WMI_STA_CSA_RESULT;

/* High-level STA connect, CSA channel switch & disconnect orchestrators */
UINT32 UkeWmiConnectSta(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *params,
    UKE_WMI_STA_CONNECT_RESULT *outResult
);

UINT32 UkeWmiStaChannelSwitch(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CSA_PARAMS *params,
    UKE_WMI_STA_CSA_RESULT *outResult
);

UINT32 UkeWmiDisconnectSta(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 bssid[6],
    UINT16 reasonCode
);

#ifdef __cplusplus
}
#endif
