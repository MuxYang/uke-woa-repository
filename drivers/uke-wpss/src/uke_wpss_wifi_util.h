// SPDX-License-Identifier: MIT
#pragma once

/*
 * Xiaomi Pad 7 (SM7675 / xiaomi-uke) QCA6750 WiFiCx Portable Utility Layer:
 *   - Frequency <-> IEEE 802.11 Channel & WDI Band ID mapping (2.4 GHz & 5 GHz)
 *   - RSSI (dBm) -> WDI LinkQuality (0..100)
 *   - 802.11 Management frame body stripping (24 B MAC header removal for WDI TLVs)
 *   - 802.11 IE search + WPA2-PSK (RSN) IE builder/extractor
 *   - BSS entry cache (up to 64 APs, storing raw Beacon & ProbeResp bodies)
 *   - RX Ethernet II staging ring (128 x 2048 B) between DP REO RX and NetAdapterCx
 *   - TX encryption / privacy exemption decision (EAPOL 0x888E + WDI exemption action)
 *
 * Pure C11 (/std:c11 /W4 /WX), zero kernel/CRT dependencies, unit-tested on x64 host.
 */

#include "uke_wpss_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_WIFI_BAND_ID_UNKNOWN                0U
#define UKE_WIFI_BAND_ID_2400                   1U /* matches WDI_BAND_ID_2400 */
#define UKE_WIFI_BAND_ID_5000                   2U /* matches WDI_BAND_ID_5000 */

#define UKE_WIFI_EXEMPT_NO_EXEMPTION            0U /* WDI_EXEMPT_NO_EXEMPTION */
#define UKE_WIFI_EXEMPT_ALWAYS                  1U /* WDI_EXEMPT_ALWAYS */
#define UKE_WIFI_EXEMPT_ON_KEY_UNAVAILABLE      2U /* WDI_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE */

#define UKE_WIFI_EXEMPT_PKT_UNICAST             1U /* WDI_EXEMPT_PACKET_TYPE_UNICAST */
#define UKE_WIFI_EXEMPT_PKT_MULTICAST           2U /* WDI_EXEMPT_PACKET_TYPE_MULTICAST */
#define UKE_WIFI_EXEMPT_PKT_BOTH                3U /* WDI_EXEMPT_PACKET_TYPE_BOTH */
#define UKE_WIFI_MAX_PRIVACY_EXEMPTIONS         16U

#define UKE_WIFI_MGMT_HDR_LEN                   24U
#define UKE_WIFI_BEACON_FIXED_LEN               12U
#define UKE_WIFI_ASSOC_REQ_FIXED_LEN            4U
#define UKE_WIFI_ASSOC_RESP_FIXED_LEN           6U

#define UKE_WIFI_IE_SSID                        0U
#define UKE_WIFI_IE_DS_PARAMS                   3U   /* 0x03: DS Parameter Set (2.4 GHz primary chan) */
#define UKE_WIFI_IE_CSA                         37U  /* 0x25: Channel Switch Announcement [mode, chan, count] */
#define UKE_WIFI_IE_RSN                         48U  /* 0x30 */
#define UKE_WIFI_IE_ECSA                        60U  /* 0x3C: Extended CSA [mode, op_class, chan, count] */
#define UKE_WIFI_IE_HT_OPERATION                61U  /* 0x3D: HT Operation (byte 0 = primary chan) */
#define UKE_WIFI_IE_SECONDARY_CHAN_OFFSET       62U  /* 0x3E: Secondary Channel Offset */
#define UKE_WIFI_IE_WBCS                        194U /* 0xC2: Wide Bandwidth Channel Switch */
#define UKE_WIFI_IE_CS_WRAPPER                  196U /* 0xC4: Channel Switch Wrapper */
#define UKE_WIFI_IE_RSNXE                       244U /* 0xF4 */

#define UKE_WIFI_RSNXE_CAP_SAE_H2E              0x20U /* Bit 5 of RSNXE octet 0 */

/* IEEE 802.11 RSN Cipher Suite types (OUI 00-0F-AC) */
#define UKE_WIFI_RSN_CIPHER_NONE                0U
#define UKE_WIFI_RSN_CIPHER_TKIP                2U
#define UKE_WIFI_RSN_CIPHER_CCMP                4U
#define UKE_WIFI_RSN_CIPHER_BIP_CMAC_128        6U
#define UKE_WIFI_RSN_CIPHER_GCMP_128            8U

/* IEEE 802.11 RSN AKM Suite types (OUI 00-0F-AC) */
#define UKE_WIFI_RSN_AKM_NONE                   0U
#define UKE_WIFI_RSN_AKM_1X_SHA1                1U
#define UKE_WIFI_RSN_AKM_PSK                    2U
#define UKE_WIFI_RSN_AKM_1X_SHA256              5U
#define UKE_WIFI_RSN_AKM_PSK_SHA256             6U
#define UKE_WIFI_RSN_AKM_SAE                    8U

/* WDI auth/cipher numeric mirrors (keeps portable C11 module independent of WDK) */
#define UKE_WIFI_WDI_AUTH_OPEN                  1U
#define UKE_WIFI_WDI_AUTH_WPA                   3U
#define UKE_WIFI_WDI_AUTH_WPA_PSK               4U
#define UKE_WIFI_WDI_AUTH_RSNA                  6U
#define UKE_WIFI_WDI_AUTH_RSNA_PSK              7U
#define UKE_WIFI_WDI_AUTH_WPA3_SAE              9U
#define UKE_WIFI_WDI_AUTH_WPA3_ENT              11U

#define UKE_WIFI_WDI_CIPHER_NONE                0x00U
#define UKE_WIFI_WDI_CIPHER_TKIP                0x02U
#define UKE_WIFI_WDI_CIPHER_CCMP                0x04U
#define UKE_WIFI_WDI_CIPHER_BIP                 0x06U
#define UKE_WIFI_WDI_CIPHER_GCMP                0x08U

#define UKE_WIFI_BSS_MAX_ENTRIES                64U
#define UKE_WIFI_BSS_MAX_BODY_BYTES             1024U
#define UKE_WIFI_BSS_MAX_SSID_LEN               32U
/* Aligned with Pad 7 stock qca_cld3_qca6750.ko: gScanAgingTime=30 s, last_scan_ageout_time=30000 ms */
#define UKE_WIFI_BSS_DEFAULT_TTL_US             30000000ULL /* 30 s unseen BSS expiry */
#define UKE_WIFI_BSS_MAX_MISSED_SCANS           2U          /* evict UNCONNECTED APs after 2 missed full scans */
/* Connected-AP software fallback thresholds (stock relies on FW BMISS 10+20 beacons & g_wow_data_inactivity_timeout=50 s) */
#define UKE_WIFI_CONN_MAX_MISSED_SCANS_NON_DFS  4U          /* connected AP non-DFS fallback */
#define UKE_WIFI_CONN_MAX_MISSED_SCANS_DFS      5U          /* connected AP DFS (ch 52..144) passive-scan fallback */
#define UKE_WIFI_CONN_IDLE_LOSS_US              50000000ULL /* 50 s zero RX/TX/beacon inactivity (stock g_wow_data_inactivity_timeout=50) */
#define UKE_WIFI_CONN_PROTECT_US                60000000ULL /* 60 s connected BSS cache protection window */

#define UKE_WIFI_RX_RING_SLOTS                  512U /* power of 2 for high-throughput Wi-Fi 6 bursts */
#define UKE_WIFI_RX_RING_MASK                   (UKE_WIFI_RX_RING_SLOTS - 1U)
#define UKE_WIFI_RX_MAX_FRAME_BYTES             2048U

/* Security flags detected from AP Beacon/ProbeResp */
#define UKE_WIFI_BSS_SEC_PRIVACY                0x0001U
#define UKE_WIFI_BSS_SEC_RSN_CCMP               0x0002U
#define UKE_WIFI_BSS_SEC_RSN_PSK                0x0004U
#define UKE_WIFI_BSS_SEC_RSN_SAE                0x0008U
#define UKE_WIFI_BSS_SEC_RSN_MFP_CAP            0x0010U
#define UKE_WIFI_BSS_SEC_RSN_MFP_REQ            0x0020U
#define UKE_WIFI_BSS_SEC_RSN_1X                 0x0040U
#define UKE_WIFI_BSS_SEC_RSN_1X_SHA256          0x0080U
#define UKE_WIFI_BSS_SEC_RSN_PSK_SHA256         0x0100U
#define UKE_WIFI_BSS_SEC_RSN_GCMP               0x0200U
#define UKE_WIFI_BSS_SEC_RSN_TKIP               0x0400U
#define UKE_WIFI_BSS_SEC_RSNXE_H2E              0x0800U

/* Pairwise/AKM bitmasks in UKE_WIFI_RSN_INFO */
#define UKE_WIFI_RSN_CIPHER_MASK_TKIP           (1U << 2U)
#define UKE_WIFI_RSN_CIPHER_MASK_CCMP           (1U << 4U)
#define UKE_WIFI_RSN_CIPHER_MASK_GCMP           (1U << 8U)

#define UKE_WIFI_RSN_AKM_MASK_1X_SHA1           (1U << 1U)
#define UKE_WIFI_RSN_AKM_MASK_PSK               (1U << 2U)
#define UKE_WIFI_RSN_AKM_MASK_1X_SHA256         (1U << 5U)
#define UKE_WIFI_RSN_AKM_MASK_PSK_SHA256        (1U << 6U)
#define UKE_WIFI_RSN_AKM_MASK_SAE               (1U << 8U)

typedef struct _UKE_WIFI_RSN_INFO {
    UINT8  Valid;
    UINT8  GroupDataCipher;    /* UKE_WIFI_RSN_CIPHER_* */
    UINT8  GroupMgmtCipher;    /* UKE_WIFI_RSN_CIPHER_BIP_CMAC_128 or 0 */
    UINT8  HasRsnxeH2e;
    UINT16 RsnCaps;            /* bit 6 = MFPR (0x40), bit 7 = MFPC (0x80) */
    UINT16 Reserved0;
    UINT32 PairwiseCipherMask; /* UKE_WIFI_RSN_CIPHER_MASK_* */
    UINT32 AkmMask;            /* UKE_WIFI_RSN_AKM_MASK_* */
} UKE_WIFI_RSN_INFO;

typedef struct _UKE_WIFI_RSN_BUILD_PARAMS {
    UINT8  GroupDataCipher;    /* UKE_WIFI_RSN_CIPHER_* (default CCMP=4) */
    UINT8  PairwiseCipher;     /* UKE_WIFI_RSN_CIPHER_* (default CCMP=4) */
    UINT8  AkmType;            /* UKE_WIFI_RSN_AKM_* */
    UINT8  MfpCapable;
    UINT8  MfpRequired;
    UINT8  GroupMgmtCipher;    /* UKE_WIFI_RSN_CIPHER_BIP_CMAC_128 (6) if PMF enabled */
    UINT8  HasPmkid;
    UINT8  Reserved0;
    UINT8  Pmkid[16];
} UKE_WIFI_RSN_BUILD_PARAMS;

typedef struct _UKE_WIFI_SECURITY_PLAN {
    UINT32 WdiAuth;            /* UKE_WIFI_WDI_AUTH_* */
    UINT32 WdiUnicastCipher;   /* UKE_WIFI_WDI_CIPHER_* */
    UINT32 WdiMulticastCipher; /* UKE_WIFI_WDI_CIPHER_* */
    UINT32 WdiMgmtCipher;      /* WDI_CIPHER_ALGO_BIP or NONE */
    UINT8  GroupDataCipher;    /* IEEE RSN suite type */
    UINT8  PairwiseCipher;     /* IEEE RSN suite type */
    UINT8  AkmType;            /* IEEE RSN AKM suite type */
    UINT8  MfpCapable;
    UINT8  MfpRequired;
    UINT8  IsProtected;
    UINT8  UseSae;
    UINT8  Reserved0;
} UKE_WIFI_SECURITY_PLAN;

typedef struct _UKE_WIFI_EXEMPTION_ENTRY {
    UINT16 EtherTypeBe;        /* Big-endian IEEE EtherType as passed by WDI (e.g. 0x8E88 on LE for 0x888E) */
    UINT8  ActionType;         /* UKE_WIFI_EXEMPT_* */
    UINT8  PacketType;         /* UKE_WIFI_EXEMPT_PKT_* */
} UKE_WIFI_EXEMPTION_ENTRY;

typedef struct _UKE_WIFI_BSS_ENTRY {
    UINT8  Valid;
    UINT8  Bssid[6];
    UINT8  SsidLen;
    UINT8  Ssid[32];
    UINT32 FreqMhz;
    UINT32 Channel;
    UINT32 BandId;
    INT32  RssiDbm;
    UINT32 LinkQuality;
    UINT32 SecFlags;
    UINT64 LastSeenUs;
    UINT64 LastSeenHostTime;   /* Windows 100ns FILETIME recorded at actual Beacon/ProbeResp RX */
    UINT32 LastScanGen;
    UINT8  MissedScans;
    UINT8  ReservedBss[3];
    UINT16 BeaconBodyLen;
    UINT16 ProbeRespBodyLen;
    UINT8  BeaconBody[UKE_WIFI_BSS_MAX_BODY_BYTES];
    UINT8  ProbeRespBody[UKE_WIFI_BSS_MAX_BODY_BYTES];
} UKE_WIFI_BSS_ENTRY;

typedef struct _UKE_WIFI_BSS_CACHE {
    UINT32             Count;
    UINT32             ScanGen;
    UKE_WIFI_BSS_ENTRY Entries[UKE_WIFI_BSS_MAX_ENTRIES];
} UKE_WIFI_BSS_CACHE;

typedef struct _UKE_WIFI_RX_SLOT {
    UINT16 FrameLen;
    UINT16 Reserved;
    UINT8  Frame[UKE_WIFI_RX_MAX_FRAME_BYTES];
} UKE_WIFI_RX_SLOT;

typedef struct _UKE_WIFI_RX_RING {
    UINT32           Head;     /* next slot to pop */
    UINT32           Tail;     /* next slot to push */
    UINT32           PushCount;
    UINT32           PopCount;
    UINT32           DropCount;
    UKE_WIFI_RX_SLOT Slots[UKE_WIFI_RX_RING_SLOTS];
} UKE_WIFI_RX_RING;

typedef struct _UKE_WIFI_CSA_INFO {
    UINT8  Valid;
    UINT8  IsExtended;         /* 1 if parsed from ECSA (IE 60 or Public Action 4/4) */
    UINT8  Mode;               /* 0 = normal TX, 1 = quiet until switch */
    UINT8  OperatingClass;     /* ECSA operating class (0 for legacy CSA) */
    UINT8  NewChannel;         /* Target IEEE 802.11 channel number */
    UINT8  Count;              /* TBTTs until switch (0 or 1 => switch immediately) */
    UINT8  NewBwMhz;           /* 0 = unspecified, else 20/40/80/160 */
    UINT8  Reserved0;
    UINT32 NewFreqMhz;         /* Resolved target primary frequency in MHz */
    UINT32 NewCenter1Mhz;      /* Resolved center1 frequency in MHz (0 if unspecified) */
    UINT32 NewCenter2Mhz;      /* Resolved 160 MHz center frequency in MHz (0 if not 160) */
} UKE_WIFI_CSA_INFO;

/* Frequency / Channel / Band / Signal conversions */
int    UkeWifiFreqToChannelAndBand(UINT32 FreqMhz, UINT32 *OutChannel, UINT32 *OutBandId);
UINT32 UkeWifiChannelToFreq(UINT32 BandId, UINT32 Channel);
int    UkeWifiIsDfsFreqMhz(UINT32 FreqMhz);
UINT32 UkeWifiRssiToLinkQuality(INT32 RssiDbm);

/* True primary channel extraction (DS Parameter Set IE 3 / HT Operation IE 61) */
int UkeWifiExtractPrimaryFreqFromIes(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT32 RxFreqMhz,
    UINT32 *OutPrimaryFreqMhz
);

/* 802.11h CSA (IE 37 / Spectrum Mgmt Action 0/4) & ECSA (IE 60 / Public Action 4/4) parsing */
UINT32 UkeWifiCsaChannelToFreq(UINT8 OpClass, UINT8 NewChannel, UINT32 CurrentFreqMhz);

int UkeWifiParseCsaFromIeStream(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT32 CurrentFreqMhz,
    UKE_WIFI_CSA_INFO *OutCsa
);

int UkeWifiParseCsaFromMgmtFrame(
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 CurrentFreqMhz,
    UKE_WIFI_CSA_INFO *OutCsa
);

/* Connected-AP software out-of-range fallback evaluator (DFS-safe) */
int UkeWifiEvalConnectedScanMiss(
    UINT32 ConnectedFreqMhz,
    UINT8 SeenInScan,
    UINT64 NowUs,
    UINT64 LastActivityUs,
    UINT32 *IoMissedScans,
    UINT32 *IoMissedScansMax
);

/* BSS entry validation / sanitization used before WDI indications.
 * The WDI_TLV_BEACON_FRAME / WDI_TLV_PROBE_RESPONSE_FRAME TLVs carry the raw
 * 802.11 management frame body (fixed fields + IE chain, no MAC header).  The
 * OS walks that IE chain using the length bytes, so a truncated or malformed
 * tail must never be forwarded. */
UINT32 UkeWifiBssTrimToValidIeBoundary(const UINT8 *Body, UINT32 BodyLen);
int    UkeWifiBssChannelBandValid(UINT32 Channel, UINT32 BandId);
int    UkeWifiBssBssidIsUnicast(const UINT8 Bssid[6]);
INT32  UkeWifiBssClampRssi(INT32 RssiDbm);

/* 802.11 IE parsing & RSN / RSNXE builders */
int UkeWifiFindIeInStream(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT8 TargetId,
    const UINT8 **OutIePtr,
    UINT32 *OutIeTotalLen
);

int UkeWifiParseRsnIe(
    const UINT8 *RsnIe,
    UINT32 RsnIeTotalLen,
    UKE_WIFI_RSN_INFO *OutInfo
);

int UkeWifiParseRsnxeH2e(
    const UINT8 *IeStream,
    UINT32 IeStreamLen
);

int UkeWifiBuildRsnIe(
    const UKE_WIFI_RSN_BUILD_PARAMS *Params,
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
);

int UkeWifiBuildRsnxeH2eIe(
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
);

int UkeWifiBuildWpa2CcmpRsnIe(
    UINT8 MfpCapable,
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
);

UINT32 UkeWifiParseRsnSecFlags(const UINT8 *RsnIe, UINT32 RsnIeTotalLen);

int UkeWifiSelectSecurityPlan(
    const UINT32 *AuthAlgos,
    UINT32 AuthCount,
    const UINT32 *UnicastAlgos,
    UINT32 UnicastCount,
    const UINT32 *MulticastAlgos,
    UINT32 MulticastCount,
    UINT8 OsMfpEnabled,
    const UKE_WIFI_RSN_INFO *ApRsn,
    UKE_WIFI_SECURITY_PLAN *OutPlan
);

/* BSS cache operations */
void   UkeWifiBssCacheReset(UKE_WIFI_BSS_CACHE *Cache);
UINT32 UkeWifiBssCacheBeginFullScan(UKE_WIFI_BSS_CACHE *Cache);

int UkeWifiBssCacheUpsertEx(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    UINT64 NowUs,
    UINT64 HostTime100ns
);

int UkeWifiBssCacheUpsertFromMgmtRx(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    UINT64 NowUs
);

UINT32 UkeWifiBssCachePruneStale(
    UKE_WIFI_BSS_CACHE *Cache,
    UINT64 NowUs,
    UINT64 TtlUs,
    UINT32 IsFullScan,
    UINT32 MaxMissedScans,
    const UINT8 *ProtectedBssid
);

int UkeWifiBssCacheUpdateChannel(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 Bssid[6],
    UINT32 NewFreqMhz,
    UINT64 NowUs,
    UINT64 HostTime100ns
);

const UKE_WIFI_BSS_ENTRY *UkeWifiBssCacheFindBest(
    const UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *Ssid,
    UINT32 SsidLen,
    const UINT8 (*AllowedBssids)[6],
    UINT32 AllowedCount
);

/* RX Ethernet II staging ring */
void   UkeWifiRxRingReset(UKE_WIFI_RX_RING *Ring);
UINT32 UkeWifiRxRingCount(const UKE_WIFI_RX_RING *Ring);
int    UkeWifiRxRingPush(UKE_WIFI_RX_RING *Ring, const UINT8 *EthFrame, UINT32 FrameLen);
int    UkeWifiRxRingPop(UKE_WIFI_RX_RING *Ring, UINT8 *OutBuf, UINT32 BufCap, UINT32 *OutLen);

/* Native 802.11 + LLC/SNAP <-> 802.3 Ethernet II datapath translation (required by WiFiCx / nwifi.sys) */
int UkeWifiEthTo80211Data(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    const UINT8 Bssid[6],
    UINT16 SeqNum,
    UINT8 *Out80211,
    UINT32 OutCap,
    UINT32 *OutLen
);

int UkeWifi80211DataToEth(
    const UINT8 *Frame80211,
    UINT32 FrameLen,
    UINT8 *OutEth,
    UINT32 OutCap,
    UINT32 *OutLen
);

/* TX cipher / exemption selection (returns UKE_DP_TX_ENC_* hardware value) */
UINT8 UkeWifiSelectTxEncryptTypeEx(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    UINT8 PtkInstalled,
    UINT8 InstalledHwEncryptType,
    UINT8 WdiExemptionAction,
    const UKE_WIFI_EXEMPTION_ENTRY *ExemptList,
    UINT32 ExemptCount
);

UINT8 UkeWifiSelectTxEncryptType(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    UINT8 PtkInstalled,
    UINT8 InstalledHwEncryptType,
    UINT8 WdiExemptionAction
);

/* Map WDI cipher algorithm enum to WMI cipher & HW TCL encrypt_type */
UINT32 UkeWifiWdiCipherToWmi(UINT32 WdiCipherAlgo);
UINT8  UkeWifiWdiCipherToHwEncType(UINT32 WdiCipherAlgo);

#ifdef __cplusplus
}
#endif
