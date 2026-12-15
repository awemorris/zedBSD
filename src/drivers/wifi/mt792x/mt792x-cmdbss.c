/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x BSS, station, key, block-ack and EDCA command builders.
 *
 * Declared in mt792x-cmdbss.h.  Every builder composes its payload in a
 * scratch buffer of this file and copies it to the caller's buffer only when
 * the whole payload fits, so a refused call writes nothing.  The unified
 * commands (device, BSS and station-record updates) are lists of tag-length
 * values after a small request header; the station-record update also nests
 * a second list for the wireless table entry.  Connac3 builds the same
 * commands as one flat list of tag-length-values each (no wireless table
 * entry), and its EDCA command is a unified command.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/net/wlan-link.h>
#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-cmdbss.h"

/*
 * The command numbers.
 *
 * The unified device, BSS and station-record updates are unified commands
 * 0x01, 0x02 and 0x03.  The EDCA parameters are the "CE" command 0x1d.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_UNI_CMD_DEV_INFO_UPDATE, MCU_UNI_CMD_BSS_INFO_UPDATE,
 * MCU_UNI_CMD_STA_REC_UPDATE, MCU_CE_CMD_SET_EDCA_PARMS).
 */
#define COMMAND_UNI_DEVICE_INFO 0x01U
#define COMMAND_UNI_BSS_INFO 0x02U
#define COMMAND_UNI_STATION_RECORD 0x03U
#define COMMAND_CE_EDCA 0x1dU
#define COMMAND_CE_BSS_ABORT 0x17U

/*
 * The size of the scratch buffer.
 *
 * The longest payload built here is a station record of an associated access
 * point with every capability tag, about 360 bytes.
 */
#define PAYLOAD_SCRATCH_BYTES 512U

/* Every tag-length-value starts with a 16-bit tag and a 16-bit length. */
#define TLV_HEADER_BYTES 4U

/*
 * The request header of the device update: own-MAC index, band index and 2
 * pad bytes.  The request header of the BSS update: BSS index and 3 pad
 * bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_uni_add_dev, dev_req.hdr and
 * basic_req.hdr).
 */
#define DEVICE_REQUEST_BYTES 4U
#define BSS_REQUEST_BYTES 4U

/*
 * The request header of the station-record update, and where its fields are.
 *
 * Bytes: BSS index, low byte of the wireless-table index, 16-bit count of the
 * top-level tag-length-values, "append" flag (1), own-MAC index, high byte
 * of the table index, 1 reserved.  The own-MAC index of a record that
 * belongs to the interface itself (the group record) is 0x0e.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_req_hdr) and mt76_connac_mcu.c
 * (__mt76_connac_mcu_alloc_sta_req).
 */
#define STATION_REQUEST_BYTES 8U
#define STATION_REQUEST_BSS 0U
#define STATION_REQUEST_WCID_LOW 1U
#define STATION_REQUEST_COUNT 2U
#define STATION_REQUEST_APPEND 4U
#define STATION_REQUEST_OWN_MAC 5U
#define STATION_REQUEST_WCID_HIGH 6U
#define OWN_MAC_GROUP 0x0eU

/*
 * The device update tag-length-value: its tag, size and field offsets
 * (active flag, link index, MAC address).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (DEV_INFO_ACTIVE) and mt76_connac_mcu.c
 * (mt76_connac_mcu_uni_add_dev, struct req_tlv).
 */
#define DEVICE_TAG_ACTIVE 0U
#define DEVICE_TLV_BYTES 12U
#define DEVICE_ACTIVE 4U
#define DEVICE_LINK_INDEX 5U
#define DEVICE_ADDRESS 6U

/*
 * The BSS update tags: BASIC 0, RLM (channel and width) 2, BSS_COLOR 4,
 * HE_BASIC 5, QBSS (QoS) 15, BCNFT (beacon filter) 22.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (UNI_BSS_INFO_BASIC, UNI_BSS_INFO_RLM,
 * UNI_BSS_INFO_BSS_COLOR, UNI_BSS_INFO_HE_BASIC, UNI_BSS_INFO_QBSS,
 * UNI_BSS_INFO_BCNFT).
 */
#define BSS_TAG_BASIC 0U
#define BSS_TAG_RLM 2U
#define BSS_TAG_BSS_COLOR 4U
#define BSS_TAG_HE_BASIC 5U
#define BSS_TAG_QBSS 15U
#define BSS_TAG_BCNFT 22U

/*
 * The BCNFT tag-length-value (8 bytes): beacon interval (le16), DTIM period.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7921/
 * mcu.c (struct bcnft_tlv).
 */
#define BSS_BCNFT_BYTES 8U
#define BSS_BCNFT_INTERVAL 4U
#define BSS_BCNFT_DTIM 6U

/*
 * The BSS BASIC tag-length-value (32 bytes): the field offsets.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac_bss_basic_tlv).
 */
#define BSS_BASIC_BYTES 32U
#define BSS_BASIC_ACTIVE 4U
#define BSS_BASIC_OWN_MAC 5U
#define BSS_BASIC_HW_BSS 6U
#define BSS_BASIC_BAND 7U
#define BSS_BASIC_CONNECTION_TYPE 8U
#define BSS_BASIC_CONNECTION_STATE 12U
#define BSS_BASIC_WMM 13U
#define BSS_BASIC_BSSID 14U
#define BSS_BASIC_BROADCAST_WCID 20U
#define BSS_BASIC_BEACON_INTERVAL 22U
#define BSS_BASIC_DTIM_PERIOD 24U
#define BSS_BASIC_PHY_MODE 25U
#define BSS_BASIC_STATION_WCID 26U
#define BSS_BASIC_NON_HT_PHY 28U
#define BSS_BASIC_PHY_MODE_EXTENSION 30U
#define BSS_BASIC_LINK_INDEX 31U

/*
 * The values of the BSS BASIC tag-length-value.
 *
 * The connection type of a station interface is "station" (bit 0) in an
 * "infrastructure" network (bit 16).  The hardware BSS index is the own-MAC
 * index, except that an own-MAC index above 0x10 uses hardware BSS 0.  The
 * connection state byte is 0 while the BSS is active and 1 when it is being
 * deactivated.  The PHY mode byte lists the amendments the interface may use
 * (bit 0 a, 1 b, 2 g, 3 n on 2.4 GHz, 4 n on 5 GHz, 5 ac, 6 ax on 2.4 GHz,
 * 7 ax on 5 GHz); the non-HT basic PHY word lists the PHY types (bit 0 DSSS,
 * 1 ERP, 3 OFDM, 4 HT, 5 VHT, 6 HE).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (CONNECTION_INFRA_STA, STA_TYPE_STA, NETWORK_INFRA,
 * PHY_MODE_*, PHY_TYPE_BIT_*) and mt76_connac_mcu.c
 * (mt76_connac_mcu_uni_add_bss, mt76_connac_get_phy_mode,
 * mt76_connac_get_phy_mode_v2).
 */
#define CONNECTION_STATION_INFRA 0x00010001U
#define CONNECTION_BROADCAST_INFRA 0x00010020U
#define CONNECTION_AP_INFRA 0x00010002U
#define OWN_MAC_EXTENDED_START 0x10U
#define PHY_MODE_A 0x01U
#define PHY_MODE_B 0x02U
#define PHY_MODE_G 0x04U
#define PHY_MODE_GN 0x08U
#define PHY_MODE_AN 0x10U
#define PHY_MODE_AC 0x20U
#define PHY_MODE_AX_24G 0x40U
#define PHY_MODE_AX_5G 0x80U
#define PHY_TYPE_DSSS 0x01U
#define PHY_TYPE_ERP 0x02U
#define PHY_TYPE_OFDM 0x08U
#define PHY_TYPE_HT 0x10U
#define PHY_TYPE_VHT 0x20U
#define PHY_TYPE_HE 0x40U

/*
 * The BSS QBSS tag-length-value (QoS flag), the BSS_COLOR one (enable, color)
 * and the HE_BASIC one (RTS threshold, packet extension duration, SU
 * disable, three maximum-NSS-MCS words).
 *
 * The RTS threshold is 1023 and the packet extension duration 4 when the
 * access point announced none.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct mt76_connac_bss_qos_tlv, struct
 * bss_info_uni_bss_color, struct bss_info_uni_he) and mt76_connac_mcu.c
 * (mt76_connac_mcu_uni_bss_he_tlv, DEFAULT_HE_PE_DURATION,
 * DEFAULT_HE_DURATION_RTS_THRES).
 */
#define BSS_QBSS_BYTES 8U
#define BSS_QBSS_QOS 4U
#define BSS_COLOR_BYTES 8U
#define BSS_COLOR_ENABLE 4U
#define BSS_COLOR_VALUE 5U
#define BSS_HE_BYTES 16U
#define BSS_HE_RTS_THRESHOLD 4U
#define BSS_HE_PE_DURATION 6U
#define BSS_HE_SU_DISABLE 7U
#define BSS_HE_MCS_80 8U
#define BSS_HE_MCS_160 10U
#define BSS_HE_MCS_8080 12U
#define HE_RTS_THRESHOLD_DEFAULT 1023U
#define HE_PE_DURATION_DEFAULT 4U

/*
 * The BSS RLM tag-length-value (16 bytes): control channel, center channel,
 * second center channel, bandwidth code, transmit streams, receive chains,
 * short slot, HT operation flags, secondary channel offset, band.
 *
 * The bandwidth codes are 0 for 20 MHz up to 3 for 160 MHz, the same as
 * the WLAN link width codes.  The HT operation flags say 40 MHz is allowed
 * (4) for any width above 20 MHz.  The secondary channel offset is 1 when
 * the control channel is below the center, 3 when above, 0 when equal.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_uni_set_chctx, struct rlm_tlv) and
 * mt76_connac.h (CMD_CBW_*).
 */
#define BSS_RLM_BYTES 16U
#define BSS_RLM_CONTROL 4U
#define BSS_RLM_CENTER 5U
#define BSS_RLM_CENTER2 6U
#define BSS_RLM_BANDWIDTH 7U
#define BSS_RLM_TX_STREAMS 8U
#define BSS_RLM_RX_CHAINS 9U
#define BSS_RLM_SHORT_SLOT 10U
#define BSS_RLM_HT_OPERATION 11U
#define BSS_RLM_SECONDARY 12U
#define BSS_RLM_BAND 13U
#define RLM_HT_OPERATION_40MHZ 4U
#define RLM_SECONDARY_ABOVE 1U
#define RLM_SECONDARY_BELOW 3U

/*
 * The station record tags.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (the STA_REC_* enumeration).
 */
#define STATION_TAG_BASIC 0U
#define STATION_TAG_RA 1U
#define STATION_TAG_BA 6U
#define STATION_TAG_STATE 7U
#define STATION_TAG_HT 9U
#define STATION_TAG_VHT 10U
#define STATION_TAG_WTBL 13U
#define STATION_TAG_HE 14U
#define STATION_TAG_KEY 17U
#define STATION_TAG_PHY 21U
#define STATION_TAG_HE_V2 25U

/*
 * The station record BASIC tag-length-value (20 bytes): the field offsets,
 * the connection state values (0 disconnected, 2 port secure) and the
 * extra-information bits (version, new station).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_basic, CONN_STATE_*, EXTRA_INFO_*,
 * CONNECTION_INFRA_AP, CONNECTION_INFRA_BC) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_basic_tlv, mt76_connac_mcu_sta_cmd).
 */
#define STATION_BASIC_BYTES 20U
#define STATION_BASIC_CONNECTION_TYPE 4U
#define STATION_BASIC_CONNECTION_STATE 8U
#define STATION_BASIC_QOS 9U
#define STATION_BASIC_AID 10U
#define STATION_BASIC_ADDRESS 12U
#define STATION_BASIC_EXTRA 18U
#define CONNECTION_STATE_DISCONNECTED 0U
#define CONNECTION_STATE_PORT_SECURE 2U
#define EXTRA_INFO_VERSION 0x0001U
#define EXTRA_INFO_NEW 0x0002U

/*
 * The station record STATE tag-length-value (12 bytes): flags word, state,
 * VHT operating mode (width code in bits 1:0, receive streams minus one in
 * bits 6:4), action.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_state) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_tlv, the state tag-length-value).
 */
#define STATION_STATE_BYTES 12U
#define STATION_STATE_VALUE 8U
#define STATION_STATE_VHT_MODE 9U
#define VHT_MODE_STREAMS_SHIFT 4U

/*
 * The station record HT tag-length-value (8 bytes: capability word) and VHT
 * one (16 bytes: capability word, receive and transmit MCS maps, an RTS
 * bandwidth signaling byte).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_ht, struct sta_rec_vht) and
 * mt76_connac_mcu.c (mt76_connac_mcu_sta_tlv).
 */
#define STATION_HT_BYTES 8U
#define STATION_HT_CAPABILITY 4U
#define STATION_VHT_BYTES 16U
#define STATION_VHT_CAPABILITY 4U
#define STATION_VHT_RX_MCS_MAP 8U
#define STATION_VHT_TX_MCS_MAP 10U

/*
 * The station record HE tag-length-value (28 bytes) and its second form (28
 * bytes).
 *
 * The first form holds a word of capability flags the firmware derives from
 * the access point's HE MAC and PHY capabilities, then the fields below.  The
 * reference driver stores the DCM maximum RU field in the same byte as the
 * receive DCM maximum NSS, so the DCM maximum RU byte stays 0; that byte
 * layout is reproduced.  The second form carries the raw 6 MAC and 11 PHY
 * capability bytes, a packet extension byte (2, 16 microseconds nominal
 * padding) and the same maximum-NSS-MCS words.  The words are indexed 80 MHz,
 * 160 MHz, 80+80 MHz; the 160 MHz word is set for a 160 MHz link.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_he, struct sta_rec_he_v2,
 * STA_REC_HE_CAP_*) and mt76_connac_mcu.c (mt76_connac_mcu_sta_he_tlv,
 * mt76_connac_mcu_sta_he_tlv_v2) and include/linux/ieee80211-he.h
 * (IEEE80211_HE_MAC_CAP* and IEEE80211_HE_PHY_CAP* bit values).
 */
#define STATION_HE_BYTES 28U
#define STATION_HE_FLAGS 4U
#define STATION_HE_FRAME_DURATION 8U
#define STATION_HE_AMPDU_EXPONENT 9U
#define STATION_HE_BANDWIDTH_SET 10U
#define STATION_HE_DEVICE_CLASS 11U
#define STATION_HE_DCM_TX_MODE 12U
#define STATION_HE_DCM_TX_NSS 13U
#define STATION_HE_DCM_RX_MODE 14U
#define STATION_HE_DCM_RX_NSS 15U
#define STATION_HE_PUNCTURED_PREAMBLE 17U
#define STATION_HE_PACKET_EXTENSION 18U
#define STATION_HE_MCS_80 20U
#define STATION_HE_MCS_160 22U
#define STATION_HE_V2_BYTES 28U
#define STATION_HE_V2_MAC 4U
#define STATION_HE_V2_PHY 10U
#define STATION_HE_V2_PACKET_EXTENSION 21U
#define STATION_HE_V2_MCS_80 22U
#define STATION_HE_V2_MCS_160 24U
#define HE_PACKET_EXTENSION_FIRST 2U
#define HE_PACKET_EXTENSION_SECOND 2U
#define HE_MAC_BYTES 6U
#define HE_PHY_BYTES 11U

/*
 * The HE capability flag bits of the first HE form and the source bit of
 * each, as (byte, mask) of the access point's MAC or PHY capability bytes.
 */
#define HE_FLAG_HTC 0x00000001U
#define HE_FLAG_BQR 0x00000002U
#define HE_FLAG_BSR 0x00000004U
#define HE_FLAG_OM 0x00000008U
#define HE_FLAG_AMSDU_IN_AMPDU 0x00000010U
#define HE_FLAG_LDPC 0x00000040U
#define HE_FLAG_TRIGGERED_CQI 0x00000080U
#define HE_FLAG_PARTIAL_BW_EXT 0x00000100U
#define HE_FLAG_TX_STBC_80 0x00000200U
#define HE_FLAG_RX_STBC_80 0x00000400U
#define HE_FLAG_TX_STBC_ABOVE_80 0x00000800U
#define HE_FLAG_RX_STBC_ABOVE_80 0x00001000U
#define HE_FLAG_SU_1LTF_08GI 0x00002000U
#define HE_FLAG_SU_MU_4LTF_08GI 0x00004000U
#define HE_FLAG_ER_SU_1LTF_08GI 0x00008000U
#define HE_FLAG_ER_SU_4LTF_08GI 0x00010000U
#define HE_FLAG_NDP_4LTF 0x00020000U
#define HE_FLAG_RU242_BW20 0x00040000U
#define HE_FLAG_TX_1024QAM 0x00080000U
#define HE_FLAG_RX_1024QAM 0x00100000U

/*
 * The HE capability bytes' bit masks and field positions the HE tag-length-
 * value reads.  The suffix names the byte of the MAC (m) or PHY (p) array.
 */
#define HE_M0_HTC 0x01U
#define HE_M1_PAD_MASK 0x0cU
#define HE_M1_PAD_SHIFT 2U
#define HE_M2_BSR 0x08U
#define HE_M3_OM 0x02U
#define HE_M3_AMPDU_MASK 0x18U
#define HE_M3_AMPDU_SHIFT 3U
#define HE_M4_BQR 0x04U
#define HE_M4_AMSDU_IN_AMPDU 0x40U
#define HE_P0_80P80 0x10U
#define HE_P0_RU_2G 0x20U
#define HE_P0_RU_5G 0x40U
#define HE_P0_WIDTH_MASK 0xfeU
#define HE_P0_WIDTH_SHIFT 1U
#define HE_P1_PUNCTURED_MASK 0x0fU
#define HE_P1_CLASS_A 0x10U
#define HE_P1_CLASS_A_SHIFT 4U
#define HE_P1_LDPC 0x20U
#define HE_P1_SU_1LTF_08GI 0x40U
#define HE_P2_NDP_4LTF 0x02U
#define HE_P2_TX_STBC_80 0x04U
#define HE_P2_RX_STBC_80 0x08U
#define HE_P3_DCM_TX_MASK 0x03U
#define HE_P3_DCM_TX_NSS 0x04U
#define HE_P3_DCM_TX_NSS_SHIFT 2U
#define HE_P3_DCM_RX_MASK 0x18U
#define HE_P3_DCM_RX_SHIFT 3U
#define HE_P3_DCM_RX_NSS 0x20U
#define HE_P3_DCM_RX_NSS_SHIFT 5U
#define HE_P6_PARTIAL_BW_EXT 0x20U
#define HE_P7_SU_MU_4LTF_08GI 0x04U
#define HE_P7_TX_STBC_ABOVE_80 0x40U
#define HE_P7_RX_STBC_ABOVE_80 0x80U
#define HE_P8_ER_SU_4LTF_08GI 0x01U
#define HE_P8_ER_SU_1LTF_08GI 0x10U
#define HE_P8_DCM_RU_MASK 0xc0U
#define HE_P8_DCM_RU_SHIFT 6U
#define HE_P9_TRIGGERED_CQI 0x02U
#define HE_P9_TX_1024QAM 0x04U
#define HE_P9_RX_1024QAM 0x08U

/*
 * The station record PHY tag-length-value (12 bytes: basic rate word, PHY
 * type byte, A-MPDU byte, RTS policy, RCPI, maximum A-MPDU length) and RA
 * one (16 bytes: legacy rate word, 10 bytes of HT receive MCS bitmask).
 *
 * The PHY type byte uses the PHY type bits (DSSS, ERP, OFDM, HT, VHT, HE).
 * The A-MPDU byte holds the exponent in bits 1:0 and the minimum MPDU start
 * spacing in bits 4:2.  The legacy rate word holds the CCK rates in bits 3:0
 * and the OFDM rates in bits 13:6.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_phy, struct sta_rec_ra_info,
 * RA_LEGACY_OFDM, RA_LEGACY_CCK, HT_MCS_MASK_NUM) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_tlv) and include/linux/ieee80211-ht.h
 * (IEEE80211_HT_AMPDU_PARM_FACTOR, IEEE80211_HT_AMPDU_PARM_DENSITY).
 */
#define STATION_PHY_BYTES 12U
#define STATION_PHY_BASIC_RATE 4U
#define STATION_PHY_TYPE 6U
#define STATION_PHY_AMPDU 7U
#define STATION_PHY_RCPI 9U
#define STATION_RA_BYTES 16U
#define STATION_RA_LEGACY 4U
#define STATION_RA_HT_MASK 6U
#define AMPDU_EXPONENT_MASK 0x03U
#define AMPDU_DENSITY_SHIFT 2U
#define AMPDU_DENSITY_MASK 0x07U
#define RA_CCK_MASK 0x000fU
#define RA_OFDM_SHIFT 6U

/*
 * The capability bits the wireless table entry reads from the HT and VHT
 * capability words: HT LDPC (bit 0), VHT receive LDPC (bit 4) and the VHT
 * maximum A-MPDU length exponent (bits 25:23).
 *
 * Values referenced: Linux 7.2 include/linux/ieee80211-ht.h
 * (IEEE80211_HT_CAP_LDPC_CODING) and include/linux/ieee80211-vht.h
 * (IEEE80211_VHT_CAP_RXLDPC, IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK).
 */
#define HT_CAP_LDPC 0x0001U
#define VHT_CAP_RX_LDPC 0x00000010U
#define VHT_CAP_AMPDU_EXPONENT_MASK 0x03800000U
#define VHT_CAP_AMPDU_EXPONENT_SHIFT 23U

/*
 * The wireless table entry (WTBL) tag-length-value nested in a station
 * record.
 *
 * The tag-length-value STA_REC_WTBL holds a 8-byte request header (low and
 * high bytes of the table index, an operation, the 16-bit count of the
 * nested tag-length-values) and the nested tag-length-values: GENERIC (20
 * bytes: peer address, own-MAC index, skip-TX, CF-ack, QoS, mesh, admission,
 * partial AID, BAF enable, AAD-OM), RX (12 bytes: RCID, RCA1, RCA2, RV),
 * HDR_TRANS (8 bytes: to DS, from DS, no RX translation), HT (12 bytes: HT
 * flag, LDPC, A-MPDU factor, minimum spacing), VHT (12 bytes: LDPC, dynamic
 * bandwidth, VHT flag, TXOP power save), SMPS (8 bytes) and BA (28 bytes).
 * The operations are "reset and set" (1) and "set" (2).  For the access
 * point the generic entry has the AID and its address, for the group
 * record the BSSID (or broadcast) and the own-MAC index 0x0e.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct wtbl_req_hdr, struct wtbl_generic, struct
 * wtbl_rx, struct wtbl_ht, struct wtbl_vht, struct wtbl_hdr_trans, struct
 * wtbl_smps, struct wtbl_ba, the WTBL_* enumeration, WTBL_RESET_AND_SET,
 * WTBL_SET, RST_BA_MAC_TID_MATCH, MT_BA_TYPE_*) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_cmd, mt76_connac_mcu_wtbl_generic_tlv,
 * mt76_connac_mcu_wtbl_hdr_trans_tlv, mt76_connac_mcu_wtbl_ht_tlv,
 * mt76_connac_mcu_wtbl_smps_tlv, mt76_connac_mcu_wtbl_ba_tlv,
 * mt76_connac_mcu_alloc_wtbl_req).
 */
#define WTBL_REQUEST_BYTES 8U
#define WTBL_REQUEST_WCID_LOW 0U
#define WTBL_REQUEST_OPERATION 1U
#define WTBL_REQUEST_COUNT 2U
#define WTBL_REQUEST_WCID_HIGH 4U
#define WTBL_OPERATION_RESET_AND_SET 1U
#define WTBL_OPERATION_SET 2U
#define WTBL_TAG_GENERIC 0U
#define WTBL_TAG_RX 1U
#define WTBL_TAG_HT 2U
#define WTBL_TAG_VHT 3U
#define WTBL_TAG_HDR_TRANS 6U
#define WTBL_TAG_BA 8U
#define WTBL_TAG_SMPS 13U
#define WTBL_GENERIC_BYTES 20U
#define WTBL_GENERIC_ADDRESS 4U
#define WTBL_GENERIC_OWN_MAC 10U
#define WTBL_GENERIC_QOS 13U
#define WTBL_GENERIC_AID 16U
#define WTBL_RX_BYTES 12U
#define WTBL_RX_RCA1 5U
#define WTBL_RX_RCA2 6U
#define WTBL_RX_RV 7U
#define WTBL_HDR_TRANS_BYTES 8U
#define WTBL_HDR_TRANS_TO_DS 4U
#define WTBL_HDR_TRANS_NO_RX 6U
#define WTBL_HT_BYTES 12U
#define WTBL_HT_FLAG 4U
#define WTBL_HT_LDPC 5U
#define WTBL_HT_FACTOR 6U
#define WTBL_HT_DENSITY 7U
#define WTBL_VHT_BYTES 12U
#define WTBL_VHT_LDPC 4U
#define WTBL_VHT_FLAG 6U
#define WTBL_SMPS_BYTES 8U
#define WTBL_BA_BYTES 28U
#define WTBL_BA_TID 4U
#define WTBL_BA_TYPE 5U
#define WTBL_BA_SEQUENCE 8U
#define WTBL_BA_ENABLE 10U
#define WTBL_BA_WINDOW 12U
#define WTBL_BA_PEER 14U
#define WTBL_BA_RESET_TID 20U
#define WTBL_BA_RESET_SELECT 21U
#define WTBL_BA_RESET_SB 22U
#define BA_TYPE_ORIGINATOR 1U
#define BA_TYPE_RECIPIENT 2U
#define RESET_BA_MAC_TID_MATCH 0U

/*
 * The station record BA tag-length-value (12 bytes): TID, BA type, A-MSDU
 * flag, enable bits (one bit per TID, the TID's own bit), start sequence,
 * window size.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_ba) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_ba_tlv).
 */
#define STATION_BA_BYTES 12U
#define STATION_BA_TID 4U
#define STATION_BA_TYPE 5U
#define STATION_BA_ENABLE 7U
#define STATION_BA_SEQUENCE 8U
#define STATION_BA_WINDOW 10U

/*
 * The station record key tag-length-value, version 2 (80 bytes in the
 * request: 8 bytes of header and two key slots of 36 bytes).
 *
 * The tag-length-value's own length field is 44 for one key (header and one
 * slot) and 8 for a removal, but the request keeps the whole 80 bytes, the
 * way the reference driver sends it.  The "add" byte holds the reference
 * driver's key command number (0 for installing, 1 for removing) -- the
 * opposite of what the name suggests, reproduced because the firmware has
 * only been exercised with it.  The cipher is CCMP (5), 16 bytes long.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (struct sta_rec_sec, struct sec_key, MCU_CIPHER_AES_CCMP)
 * and mt76_connac_mcu.c (mt76_connac_mcu_sta_key_tlv) and
 * include/net/mac80211.h (enum set_key_cmd).
 */
#define KEY_TLV_BYTES 80U
#define KEY_TLV_LENGTH_ONE_KEY 44U
#define KEY_TLV_LENGTH_REMOVAL 8U
#define KEY_ADD 4U
#define KEY_CIPHER_COUNT 5U
#define KEY_SLOT 8U
#define KEY_SLOT_CIPHER 0U
#define KEY_SLOT_LENGTH 1U
#define KEY_SLOT_INDEX 2U
#define KEY_SLOT_KEY_LENGTH 3U
#define KEY_SLOT_KEY 4U
#define KEY_SLOT_BYTES 36U
#define KEY_COMMAND_INSTALL 0U
#define KEY_COMMAND_REMOVE 1U
#define KEY_CIPHER_CCMP 5U
#define KEY_BYTES 16U
#define KEY_INDEX_MAX 3U

/*
 * The EDCA command (CE command 0x1d): four records of contention window
 * minimum, maximum, TXOP and AIFS words, a guard time and an admission-
 * control byte, then the BSS index, the QoS flag, the WMM set and a pad
 * byte.  The firmware lists the categories video, voice, best effort,
 * background.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7921/
 * mcu.c (mt7921_mcu_set_tx, struct edca, struct mt7921_mcu_tx and the
 * to_aci table).
 */
#define EDCA_RECORD_BYTES 10U
#define EDCA_RECORD_COUNT 4U
#define EDCA_BYTES 44U
#define EDCA_CW_MIN 0U
#define EDCA_CW_MAX 2U
#define EDCA_TXOP 4U
#define EDCA_AIFS 6U
#define EDCA_BSS 40U
#define EDCA_QOS 41U
#define EDCA_WMM 42U
#define ECW_MAX 15U
#define AIFSN_MAX 15U

/*
 * The connac3 BSS update.
 *
 * The request header is the BSS index, a reserved byte and the 16-bit count
 * of the tag-length-values that follow (the same shape as the EDCA request).
 * The tags are SEC 16, RATE 11, IFS_TIME 23, MLD 26 and 11V_MBSSID 6, next to
 * the BASIC, RLM, BSS_COLOR, HE_BASIC and QBSS ones above.
 *
 * SEC (8 bytes): authentication mode, encryption status, cipher.  An open
 * BSS is mode 0, status 1, cipher 0; a WPA2-PSK BSS with CCMP is mode 7,
 * status 6, cipher 4.
 *
 * RATE (16 bytes): basic rate word at 6, short-preamble flag at 12, fixed
 * rate indexes of broadcast and multicast frames at 13 and 14.  The basic
 * rates are the four CCK and eight OFDM rates of 2.4 GHz (0x000f), or the
 * 6, 12 and 24 Mbit/s OFDM rates (0x0540) of 5 GHz.  The fixed rate index is
 * the band's lowest mandatory rate: 11 (1 Mbit/s) on 2.4 GHz, 15 (6 Mbit/s)
 * on 5 GHz.
 *
 * MLD (20 bytes): the "no MLD" form: group id 0xff at 4, own id (BSS index +
 * 32) at 5, the interface's address at 6, remap id 0xff at 12, link id 0xff
 * at 13.
 *
 * IFS_TIME (20 bytes): slot-valid flag at 4 and slot time at 8, in
 * microseconds.
 *
 * 11V_MBSSID (8 bytes): the three fields of an access point that is not part
 * of a multiple-BSSID set are all 0.
 *
 * The connac3 BASIC differs from connac2's in the band index (byte 7), the
 * connection state (1 while the BSS is not connected), the station index (the
 * access point's), the non-HT PHY (a PHY type number) and the link index.
 * The RLM tag-length-value has the band at 12, the secondary offset at 11 and
 * the HT operation at 10 (no short-slot byte).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.h (struct bss_rate_tlv, struct bss_mld_tlv, struct
 * bss_ifs_time_tlv, struct bss_rlm_tlv), mt7925/mcu.c
 * (mt7925_mcu_bss_sec_tlv, mt7925_mcu_bss_rate_tlv,
 * mt7925_mcu_bss_mld_tlv, mt7925_mcu_bss_ifs_time_tlv,
 * mt7925_mcu_bss_rlm_tlv, mt7925_mcu_bss_color_tlv), mt7925/mt7925.h
 * (MODE_OPEN, MODE_WPA2_PSK), mt7925/mcu.h (CONNAC3_CIPHER_AES_CCMP) and
 * mt76_connac_mcu.h (UNI_BSS_INFO_*, PHY_TYPE_ERP_INDEX,
 * PHY_TYPE_OFDM_INDEX, HR_DSSS_ERP_BASIC_RATE, OFDM_BASIC_RATE).
 */
#define BSS3_REQUEST_COUNT 2U
#define BSS3_TAG_MBSSID 6U
#define BSS3_TAG_RATE 11U
#define BSS3_TAG_SEC 16U
#define BSS3_TAG_IFS_TIME 23U
#define BSS3_TAG_MLD 26U
#define BSS3_SEC_BYTES 8U
#define BSS3_SEC_MODE 4U
#define BSS3_SEC_STATUS 5U
#define BSS3_SEC_CIPHER 6U
#define BSS3_SEC_MODE_OPEN 0U
#define BSS3_SEC_STATUS_OPEN 1U
#define BSS3_SEC_CIPHER_NONE 0U
#define BSS3_SEC_MODE_WPA2_PSK 7U
#define BSS3_SEC_STATUS_WPA2 6U
#define BSS3_SEC_CIPHER_CCMP 4U
#define BSS3_RATE_BYTES 16U
#define BSS3_RATE_BASIC 6U
#define BSS3_RATE_SHORT_PREAMBLE 12U
#define BSS3_RATE_BROADCAST 13U
#define BSS3_RATE_MULTICAST 14U
#define BSS3_BASIC_RATE_2GHZ 0x000fU
#define BSS3_BASIC_RATE_5GHZ 0x0540U
#define BSS3_FIXED_RATE_2GHZ 11U
#define BSS3_FIXED_RATE_5GHZ 15U
#define BSS3_MLD_BYTES 20U
#define BSS3_MLD_GROUP 4U
#define BSS3_MLD_OWN 5U
#define BSS3_MLD_ADDRESS 6U
#define BSS3_MLD_REMAP 12U
#define BSS3_MLD_LINK 13U
#define BSS3_MLD_NONE 0xffU
#define BSS3_MLD_OWN_BASE 32U
#define BSS3_IFS_BYTES 20U
#define BSS3_IFS_SLOT_VALID 4U
#define BSS3_IFS_SLOT_TIME 8U
#define BSS3_SLOT_TIME_SHORT 9U
#define BSS3_MBSSID_BYTES 8U
#define BSS3_RLM_HT_OPERATION 10U
#define BSS3_RLM_SECONDARY 11U
#define BSS3_RLM_BAND 12U
#define BSS3_RLM_BAND_2GHZ 1U
#define BSS3_RLM_BAND_5GHZ 2U
#define BSS3_PHY_TYPE_ERP_INDEX 1U
#define BSS3_PHY_TYPE_OFDM_INDEX 3U

/*
 * The connac3 station record tags and TLVs.
 *
 * The tags are MLD 0x20, MLD_OFF 0x23, REMOVE 0x25, KEY_V3 0x27 and
 * HDR_TRANS 0x2b, next to the ones above.
 *
 * PHY (12 bytes) adds the RTS policy at 8 and the maximum A-MPDU length at
 * 10 to the connac2 layout.  STATE (16 bytes): the state at 4, a 32-bit flag
 * word at 8, the VHT operating mode at 12 and an action byte at 13.  MLD
 * (28 bytes): the peer address at 4, primary id at 10, secondary id at 12,
 * station id at 14, link count at 16, then two link slots of 4 bytes at 20
 * and 24 (station id, BSS index).  HDR_TRANS (8 bytes): from-DS at 4, to-DS
 * at 5 and "receive header translation off" at 6.  REMOVE (8 bytes): the
 * action at 4.  MLD_OFF is a tag-length-value header alone.
 *
 * KEY_V3 (68 bytes): the install flag at 4, transmit-key flag at 5, key type
 * at 6, authenticator flag at 7, peer address at 8, BSS index at 14, cipher
 * at 15, key index at 16, key length at 17, table index at 18, management
 * protection at 19, the key at 20 (32 bytes) and the receive sequence at 52
 * (16 bytes).  The cipher is CCMP (4), the key 16 bytes long.
 *
 * BA (16 bytes): TID at 4, type at 5, A-MSDU flag at 6, enable bits at 7,
 * start sequence at 8, window at 10, RDD flag at 12.
 *
 * EDCA (12 bytes per category): the queue number at 4, the set mask (0x0f,
 * all four values) at 5, the exponents at 6 and 7, TXOP at 8 and AIFS at 10.
 * The queue numbers are voice 0, video 1, best effort 2, background 3.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (STA_REC_MLD, STA_REC_MLD_OFF, STA_REC_REMOVE,
 * STA_REC_KEY_V3, STA_REC_HDR_TRANS, struct sta_rec_phy, struct
 * sta_rec_remove), mt7925/mcu.h (struct sta_rec_mld, struct
 * sta_rec_hdr_trans, struct sta_rec_sec_uni, struct sta_rec_ba_uni, struct
 * edca, CONNAC3_CIPHER_AES_CCMP) and mt7925/mcu.c (the version 2 state
 * record, mt7925_mcu_sta_key_tlv, mt7925_mcu_set_tx).
 */
#define STATION3_TAG_MLD 0x20U
#define STATION3_TAG_MLD_OFF 0x23U
#define STATION3_TAG_REMOVE 0x25U
#define STATION3_TAG_KEY 0x27U
#define STATION3_TAG_HDR_TRANS 0x2bU
#define STATION3_PHY_RTS_POLICY 8U
#define STATION3_PHY_MAX_AMPDU 10U
#define STATION3_STATE_BYTES 16U
#define STATION3_STATE_VALUE 4U
#define STATION3_STATE_VHT_MODE 12U
#define STATION3_MLD_BYTES 28U
#define STATION3_MLD_ADDRESS 4U
#define STATION3_MLD_PRIMARY 10U
#define STATION3_MLD_SECONDARY 12U
#define STATION3_MLD_STATION 14U
#define STATION3_MLD_LINK_COUNT 16U
#define STATION3_MLD_LINK 20U
#define STATION3_MLD_LINK_BSS 2U
#define STATION3_HDR_TRANS_BYTES 8U
#define STATION3_HDR_TRANS_TO_DS 5U
#define STATION3_HDR_TRANS_NO_RX 6U
#define STATION3_REMOVE_BYTES 8U
#define STATION3_KEY_BYTES 68U
#define STATION3_KEY_ADD 4U
#define STATION3_KEY_TX 5U
#define STATION3_KEY_TYPE 6U
#define STATION3_KEY_PEER 8U
#define STATION3_KEY_BSS 14U
#define STATION3_KEY_CIPHER 15U
#define STATION3_KEY_INDEX 16U
#define STATION3_KEY_LENGTH 17U
#define STATION3_KEY_WCID 18U
#define STATION3_KEY_MGMT_PROTECT 19U
#define STATION3_KEY_BYTES_AT 20U
#define STATION3_KEY_CIPHER_CCMP 4U
#define STATION3_BA_BYTES 16U
#define STATION3_BA_TID 4U
#define STATION3_BA_TYPE 5U
#define STATION3_BA_ENABLE 7U
#define STATION3_BA_SEQUENCE 8U
#define STATION3_BA_WINDOW 10U
#define EDCA3_TAG 0U
#define EDCA3_BYTES 12U
#define EDCA3_QUEUE 4U
#define EDCA3_SET 5U
#define EDCA3_CW_MIN 6U
#define EDCA3_CW_MAX 7U
#define EDCA3_TXOP 8U
#define EDCA3_AIFS 10U
#define EDCA3_SET_ALL 0x0fU
#define COMMAND_UNI_EDCA 0x04U

/*
 * The limits of the inputs.
 *
 * A BA session has a window of at most 255 frames and the sequence numbers
 * are 12 bits wide; a traffic identifier is 0..7.
 */
#define TID_COUNT 8U
#define SEQUENCE_LIMIT 4096U
#define BA_WINDOW_MAX 255U

/*
 * The payload being composed.
 *
 * bytes is the scratch buffer, used the number of bytes written so far.
 * station_count and wtbl_count are the offsets of the two tag-length-value
 * counts (0 when the payload has none), wtbl_start the offset of the
 * station-record WTBL tag-length-value.
 */
struct payload {
	uint8_t bytes[PAYLOAD_SCRATCH_BYTES];
	size_t used;
	size_t station_count;
	size_t wtbl_count;
	size_t wtbl_start;
};

static int check_arguments(enum mt792x_gen gen, const uint8_t *out, const size_t *length, const struct mt792x_mcu_command *command);
static int finish(const struct payload *payload, uint8_t *out, size_t capacity, size_t *length);
static void describe(struct mt792x_mcu_command *command, enum mt792x_mcu_kind kind, uint16_t id, enum mt792x_mcu_answer answer);
static uint8_t *reserve(struct payload *payload, size_t bytes);
static uint8_t *tlv_add(struct payload *payload, uint16_t tag, size_t bytes);
static uint8_t *station_tlv_add(struct payload *payload, uint16_t tag, size_t bytes);
static uint8_t *wtbl_tlv_add(struct payload *payload, uint16_t tag, size_t bytes);
static void count_increment(struct payload *payload, size_t where);
static int station_request_begin(struct payload *payload, uint8_t bss_index, uint16_t wcid, uint8_t own_mac);
static int wtbl_begin(struct payload *payload, uint16_t wcid, uint8_t operation);
static void wtbl_finish(struct payload *payload);
static void address_copy(uint8_t *to, const uint8_t *from);
static void address_broadcast(uint8_t *to);
static int address_is_zero(const uint8_t *address);
static uint8_t own_mac_hardware_index(uint8_t own_mac_index);
static uint8_t bss_phy_mode(uint8_t band, uint8_t he);
static uint16_t bss_non_ht_phy(uint8_t band, uint8_t he);
static int bss_basic_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss_rlm_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss_he_add(struct payload *payload, const struct mt792x_bss_info *info);
static int station_basic_add(struct payload *payload, const struct mt792x_sta_info *info);
static int station_capabilities_add(struct payload *payload, const struct mt792x_sta_info *info);
static int station_he_add(struct payload *payload, const struct mt792x_sta_info *info);
static int station_phy_add(struct payload *payload, const struct mt792x_sta_info *info);
static int station_ra_add(struct payload *payload, const struct mt792x_sta_info *info);
static int station_state_add(struct payload *payload, const struct mt792x_sta_info *info, int with_caps);
static int station_wtbl_add(struct payload *payload, const struct mt792x_sta_info *info, int with_caps);
static uint32_t he_flags(const uint8_t *mac, const uint8_t *phy);
static uint8_t phy_type_of(const struct mt792x_sta_caps *caps);
static uint8_t ampdu_byte(const struct mt792x_sta_caps *caps);
static uint16_t ra_legacy_word(uint16_t rates);
static int station_info_check(enum mt792x_gen gen, const struct mt792x_sta_info *info);
static int bss_info_check(enum mt792x_gen gen, const struct mt792x_bss_info *info);
static int edca_info_check(const struct mt792x_edca_info *info);
static uint8_t *counted_tlv_add(struct payload *payload, uint16_t tag, size_t bytes);
static void bss_qbss_fill(uint8_t *tlv, const struct mt792x_bss_info *info);
static void bss_he_basic_fill(uint8_t *tlv, const struct mt792x_bss_info *info);
static void station_he_v2_fill(uint8_t *tlv, const struct mt792x_sta_caps *caps);
static int station_ht_vht_add(struct payload *payload, const struct mt792x_sta_info *info);
static int bss3_compose(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_basic_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_sec_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_rate_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_qos_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_mld_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_ifs_add(struct payload *payload);
static int bss3_he_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_color_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_rlm_add(struct payload *payload, const struct mt792x_bss_info *info);
static int bss3_mbssid_add(struct payload *payload);
static int sta3_compose(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_phy_add(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_he_v2_add(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_ra_add(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_state_add(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_mld_add(struct payload *payload, const struct mt792x_sta_info *info);
static int sta3_hdr_trans_add(struct payload *payload);
static int sta3_remove_add(struct payload *payload);
static int sta3_key_add(struct payload *payload, const struct mt792x_key_info *info);
static int sta3_ba_add(struct payload *payload, const struct mt792x_ba_info *info);
static int edca3_compose(struct payload *payload, const struct mt792x_edca_info *info);

/*
 * Builds the device information command.
 *
 * The payload is the own-MAC index and band index, then one tag-length-value
 * that says whether the interface is active and gives its MAC address.
 */
int
drv_mt792x_cmd_dev_info_build(
	enum mt792x_gen gen,
	const struct mt792x_dev_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t *tlv;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Writes the request header; both generations send the same bytes. */
	kern_memset(&payload, 0, sizeof(payload));
	reserve(&payload, DEVICE_REQUEST_BYTES);
	payload.bytes[0] = info->own_mac_index;
	payload.bytes[1] = info->band_index;

	/* Writes the active tag-length-value with the interface's address. */
	tlv = tlv_add(&payload, DEVICE_TAG_ACTIVE, DEVICE_TLV_BYTES);
	if (tlv == NULL)
		return EINVAL;

	tlv[DEVICE_ACTIVE] = 0U;
	if (info->active != 0U)
		tlv[DEVICE_ACTIVE] = 1U;

	tlv[DEVICE_LINK_INDEX] = 0U;
	address_copy(tlv + DEVICE_ADDRESS, info->address);

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_DEVICE_INFO, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the device information command is built. */
	return 0;
}

/*
 * Builds the BSS information command.
 *
 * Connac2: the BASIC tag-length-value is always present.  A connected BSS
 * adds the QoS flag, the HE description and color when HE is used, and the
 * channel and width, in the order the reference driver sends them.  Connac3
 * sends the whole BSS description in one command (bss3_compose).
 */
int
drv_mt792x_cmd_bss_info_build(
	enum mt792x_gen gen,
	const struct mt792x_bss_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t *tlv;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Refuses a description outside the ranges the firmware takes. */
	error = bss_info_check(gen, info);
	if (error != 0)
		return error;

	/* Writes the request header: the BSS index and 3 pad bytes. */
	kern_memset(&payload, 0, sizeof(payload));
	reserve(&payload, BSS_REQUEST_BYTES);
	payload.bytes[0] = info->bss_index;

	/* Connac3 composes every tag-length-value in one command. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = bss3_compose(&payload, info);
		if (error != 0)
			return error;

		/* Copies the payload out if it fits. */
		error = finish(&payload, out, capacity, length);
		if (error != 0)
			return error;

		/* Names the command: unified, answered with the unified result. */
		describe(command, MT792X_MCU_UNI, COMMAND_UNI_BSS_INFO, MT792X_MCU_ANSWER_UNI_STATUS);

		/* Succeeded: the connac3 BSS information command is built. */
		return 0;
	}

	/* Writes the BASIC tag-length-value. */
	error = bss_basic_add(&payload, info);
	if (error != 0)
		return error;

	/* A connected BSS adds the QoS flag, the HE parts and the channel. */
	if (info->connected != 0U) {
		tlv = tlv_add(&payload, BSS_TAG_QBSS, BSS_QBSS_BYTES);
		if (tlv == NULL)
			return EINVAL;

		bss_qbss_fill(tlv, info);

		if (info->he != 0U) {
			error = bss_he_add(&payload, info);
			if (error != 0)
				return error;
		}

		error = bss_rlm_add(&payload, info);
		if (error != 0)
			return error;
	}

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_BSS_INFO, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the BSS information command is built. */
	return 0;
}

/*
 * Builds the station record command.
 *
 * Connac2: a record that is being removed carries the BASIC tag-length-value
 * in the disconnected state and an empty table entry.  Otherwise the record
 * carries BASIC, then (access point only) the capability tag-length-values
 * when the record is associated with capabilities, the STATE value, and the
 * table entry with its values.  Connac3 is described at sta3_compose().
 */
int
drv_mt792x_cmd_sta_rec_build(
	enum mt792x_gen gen,
	const struct mt792x_sta_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t own_mac;
	int with_caps;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Refuses a record outside the ranges the firmware takes. */
	error = station_info_check(gen, info);
	if (error != 0)
		return error;

	/* Capabilities go only into an associated access point record. */
	with_caps = 0;
	if (info->group == 0U && info->enable != 0U && info->has_caps != 0U &&
	    info->state == MT792X_STA_STATE_ASSOC)
		with_caps = 1;

	/* Writes the request header; the group record belongs to the interface. */
	kern_memset(&payload, 0, sizeof(payload));
	own_mac = info->own_mac_index;
	if (info->group != 0U)
		own_mac = OWN_MAC_GROUP;

	error = station_request_begin(&payload, info->bss_index, info->wcid, own_mac);
	if (error != 0)
		return error;

	/* Connac3 lists the tag-length-values of the record without a table entry. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = sta3_compose(&payload, info);
		if (error != 0)
			return error;

		/* Copies the payload out if it fits. */
		error = finish(&payload, out, capacity, length);
		if (error != 0)
			return error;

		/* Names the command: unified, answered with the unified result. */
		describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

		/* Succeeded: the connac3 station record command is built. */
		return 0;
	}

	/* Writes the BASIC tag-length-value. */
	error = station_basic_add(&payload, info);
	if (error != 0)
		return error;

	/* An access point's enabled record carries its capabilities and state. */
	if (info->enable != 0U && info->group == 0U) {
		if (with_caps != 0) {
			error = station_capabilities_add(&payload, info);
			if (error != 0)
				return error;
		}

		error = station_state_add(&payload, info, with_caps);
		if (error != 0)
			return error;
	}

	/* Writes the wireless table entry tag-length-value. */
	error = station_wtbl_add(&payload, info, with_caps);
	if (error != 0)
		return error;

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the station record command is built. */
	return 0;
}

/*
 * Builds the key command of a station record.
 *
 * The payload is a station request header and the key tag-length-value of
 * the reference driver's full size.
 */
int
drv_mt792x_cmd_sta_key_build(
	enum mt792x_gen gen,
	const struct mt792x_key_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t *tlv;
	uint8_t own_mac;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Refuses a table index or key index the chip does not have. */
	if (info->wcid >= MT792X_WCID_COUNT)
		return EINVAL;
	if (info->key_index > KEY_INDEX_MAX)
		return EINVAL;

	/* The group record's own-MAC index is 0x0e, the access point's is 0. */
	own_mac = 0U;
	if (info->wcid == MT792X_WCID_GROUP)
		own_mac = OWN_MAC_GROUP;

	/* Writes the request header. */
	kern_memset(&payload, 0, sizeof(payload));
	error = station_request_begin(&payload, info->bss_index, info->wcid, own_mac);
	if (error != 0)
		return error;

	/* Connac3 has its own key layout, with the peer address and flags. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = sta3_key_add(&payload, info);
		if (error != 0)
			return error;

		/* Copies the payload out if it fits. */
		error = finish(&payload, out, capacity, length);
		if (error != 0)
			return error;

		/* Names the command: unified, answered with the unified result. */
		describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

		/* Succeeded: the connac3 key command is built. */
		return 0;
	}

	/* Writes the key tag-length-value at the reference driver's full size. */
	tlv = station_tlv_add(&payload, STATION_TAG_KEY, KEY_TLV_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The key command byte is 0 to install and 1 to remove. */
	tlv[KEY_ADD] = KEY_COMMAND_REMOVE;
	mt792x_le16_store(tlv + 2, KEY_TLV_LENGTH_REMOVAL);
	if (info->add != 0U) {
		/* Installs one CCMP key in the first slot. */
		tlv[KEY_ADD] = KEY_COMMAND_INSTALL;
		tlv[KEY_CIPHER_COUNT] = 1U;
		mt792x_le16_store(tlv + 2, KEY_TLV_LENGTH_ONE_KEY);
		tlv[KEY_SLOT + KEY_SLOT_CIPHER] = KEY_CIPHER_CCMP;
		tlv[KEY_SLOT + KEY_SLOT_LENGTH] = KEY_SLOT_BYTES;
		tlv[KEY_SLOT + KEY_SLOT_INDEX] = info->key_index;
		tlv[KEY_SLOT + KEY_SLOT_KEY_LENGTH] = KEY_BYTES;
		kern_memcpy(tlv + KEY_SLOT + KEY_SLOT_KEY, info->key, KEY_BYTES);
	}

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the key command is built. */
	return 0;
}

/*
 * Builds one of the two commands of a block-ack session.
 *
 * With info->wtbl set the command updates the wireless table entry (the
 * peer address matters for a recipient session); otherwise it carries the
 * station record's BA tag-length-value.
 */
int
drv_mt792x_cmd_sta_ba_build(
	enum mt792x_gen gen,
	const struct mt792x_ba_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t *tlv;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Connac3 has no wireless table step. */
	if (gen == MT792X_GEN_CONNAC3 && info->wtbl != 0U)
		return ENOTSUP;

	/* Refuses an index or window outside the ranges the firmware takes. */
	if (info->wcid >= MT792X_WCID_COUNT)
		return EINVAL;
	if (info->tid >= TID_COUNT)
		return EINVAL;
	if (info->start_sequence >= SEQUENCE_LIMIT)
		return EINVAL;
	if (info->enable != 0U && (info->window == 0U || info->window > BA_WINDOW_MAX))
		return EINVAL;

	/* Writes the request header. */
	kern_memset(&payload, 0, sizeof(payload));
	error = station_request_begin(&payload, info->bss_index, info->wcid, 0U);
	if (error != 0)
		return error;

	/* Connac3 carries the session in the unified block-ack record. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = sta3_ba_add(&payload, info);
		if (error != 0)
			return error;

		/* Copies the payload out if it fits. */
		error = finish(&payload, out, capacity, length);
		if (error != 0)
			return error;

		/* Names the command: unified, answered with the unified result. */
		describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

		/* Succeeded: the connac3 block-ack command is built. */
		return 0;
	}

	/* The wireless table form nests a BA entry in a table tag-length-value. */
	if (info->wtbl != 0U) {
		error = wtbl_begin(&payload, info->wcid, WTBL_OPERATION_SET);
		if (error != 0)
			return error;

		tlv = wtbl_tlv_add(&payload, WTBL_TAG_BA, WTBL_BA_BYTES);
		if (tlv == NULL)
			return EINVAL;

		tlv[WTBL_BA_TID] = info->tid;
		if (info->originator != 0U) {
			/* An originator session names its start and window. */
			tlv[WTBL_BA_TYPE] = BA_TYPE_ORIGINATOR;
			tlv[WTBL_BA_ENABLE] = 0U;
			if (info->enable != 0U) {
				tlv[WTBL_BA_ENABLE] = 1U;
				mt792x_le16_store(tlv + WTBL_BA_SEQUENCE, info->start_sequence);
				mt792x_le16_store(tlv + WTBL_BA_WINDOW, info->window);
			}
		} else {
			/* A recipient session names the peer and resets its state. */
			tlv[WTBL_BA_TYPE] = BA_TYPE_RECIPIENT;
			address_copy(tlv + WTBL_BA_PEER, info->peer_address);
			tlv[WTBL_BA_RESET_TID] = info->tid;
			tlv[WTBL_BA_RESET_SELECT] = RESET_BA_MAC_TID_MATCH;
			tlv[WTBL_BA_RESET_SB] = 1U;
			if (info->enable != 0U)
				mt792x_le16_store(tlv + WTBL_BA_WINDOW, info->window);
		}

		wtbl_finish(&payload);
	} else {
		/* The station record form carries the session itself. */
		tlv = station_tlv_add(&payload, STATION_TAG_BA, STATION_BA_BYTES);
		if (tlv == NULL)
			return EINVAL;

		tlv[STATION_BA_TID] = info->tid;
		tlv[STATION_BA_TYPE] = BA_TYPE_RECIPIENT;
		if (info->originator != 0U)
			tlv[STATION_BA_TYPE] = BA_TYPE_ORIGINATOR;

		tlv[STATION_BA_ENABLE] = 0U;
		if (info->enable != 0U)
			tlv[STATION_BA_ENABLE] = (uint8_t)(1U << info->tid);

		mt792x_le16_store(tlv + STATION_BA_SEQUENCE, info->start_sequence);
		mt792x_le16_store(tlv + STATION_BA_WINDOW, info->window);
	}

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_STATION_RECORD, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the block-ack command is built. */
	return 0;
}

/*
 * Builds the EDCA command.
 *
 * Connac2: the four access categories are written in the firmware's order
 * (video, voice, best effort, background) with contention windows as
 * 2^ecw - 1.  Connac3: edca3_compose().
 */
int
drv_mt792x_cmd_edca_build(
	enum mt792x_gen gen,
	const struct mt792x_edca_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	/*
	 * The firmware's position of each category and, for each position, the
	 * link's category (the link lists best effort, background, video,
	 * voice).
	 */
	static const uint8_t source_of_position[EDCA_RECORD_COUNT] = {
		WLAN_LINK_AC_VI, WLAN_LINK_AC_VO, WLAN_LINK_AC_BE, WLAN_LINK_AC_BK
	};
	struct payload payload;
	const struct wlan_link_edca *category;
	uint8_t *record;
	size_t position;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Refuses an exponent or AIFS number the firmware does not take. */
	error = edca_info_check(info);
	if (error != 0)
		return error;

	/* Connac3 sends the unified command, answered with a payload. */
	kern_memset(&payload, 0, sizeof(payload));
	if (gen == MT792X_GEN_CONNAC3) {
		error = edca3_compose(&payload, info);
		if (error != 0)
			return error;

		/* Copies the payload out if it fits. */
		error = finish(&payload, out, capacity, length);
		if (error != 0)
			return error;

		/* Names the command: unified, answered by seq only (the answer is not read). */
		describe(command, MT792X_MCU_UNI, COMMAND_UNI_EDCA, MT792X_MCU_ANSWER_PAYLOAD);

		/* Succeeded: the connac3 EDCA command is built. */
		return 0;
	}

	/* Writes the four category records in the firmware's order. */
	reserve(&payload, EDCA_BYTES);
	for (position = 0U;
	     position < EDCA_RECORD_COUNT;
	     position++) {
		category = &info->ac[source_of_position[position]];
		record = payload.bytes + position * EDCA_RECORD_BYTES;
		mt792x_le16_store(record + EDCA_CW_MIN, (uint16_t)((1U << category->ecw_min) - 1U));
		mt792x_le16_store(record + EDCA_CW_MAX, (uint16_t)((1U << category->ecw_max) - 1U));
		mt792x_le16_store(record + EDCA_TXOP, category->txop_32us);
		mt792x_le16_store(record + EDCA_AIFS, category->aifsn);
	}

	/* Writes the BSS index, the QoS flag and the WMM set 0. */
	payload.bytes[EDCA_BSS] = info->bss_index;
	payload.bytes[EDCA_QOS] = 1U;
	payload.bytes[EDCA_WMM] = 0U;

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: a "CE" set command whose answer is not waited for. */
	describe(command, MT792X_MCU_CE, COMMAND_CE_EDCA, MT792X_MCU_ANSWER_NONE);

	/* Succeeded: the EDCA command is built. */
	return 0;
}

/*
 * Builds the beacon-filter command (BSS information, BCNFT tag), connac2
 * only.
 */
int
drv_mt792x_cmd_bss_bcnft_build(
	enum mt792x_gen gen,
	const struct mt792x_bcnft_info *info,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	uint8_t *tlv;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a missing description. */
	if (info == NULL)
		return EINVAL;

	/* Connac3 has no such command here. */
	if (gen == MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Writes the request header: the BSS index and 3 pad bytes. */
	kern_memset(&payload, 0, sizeof(payload));
	reserve(&payload, BSS_REQUEST_BYTES);
	payload.bytes[0] = info->bss_index;

	/* Writes the BCNFT tag-length-value. */
	tlv = tlv_add(&payload, BSS_TAG_BCNFT, BSS_BCNFT_BYTES);
	if (tlv == NULL)
		return EINVAL;

	mt792x_le16_store(tlv + BSS_BCNFT_INTERVAL, info->beacon_interval);
	tlv[BSS_BCNFT_DTIM] = info->dtim_period;

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: unified, answered with the unified result. */
	describe(command, MT792X_MCU_UNI, COMMAND_UNI_BSS_INFO, MT792X_MCU_ANSWER_UNI_STATUS);

	/* Succeeded: the beacon-filter command is built. */
	return 0;
}

/*
 * Builds the BSS abort command (a "CE" command, connac2 only), which ends
 * the firmware's beacon watch.
 */
int
drv_mt792x_cmd_bss_abort_build(
	enum mt792x_gen gen,
	uint8_t bss_index,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	struct payload payload;
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac3 has no such command here. */
	if (gen == MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Writes the request header: the BSS index and 3 pad bytes. */
	kern_memset(&payload, 0, sizeof(payload));
	reserve(&payload, BSS_REQUEST_BYTES);
	payload.bytes[0] = bss_index;

	/* Copies the payload out if it fits. */
	error = finish(&payload, out, capacity, length);
	if (error != 0)
		return error;

	/* Names the command: a "CE" set command whose answer is not waited for. */
	describe(command, MT792X_MCU_CE, COMMAND_CE_BSS_ABORT, MT792X_MCU_ANSWER_NONE);

	/* Succeeded: the abort command is built. */
	return 0;
}

/* Refuses a missing pointer and a generation value that names no generation. */
static int
check_arguments(
	enum mt792x_gen gen,
	const uint8_t *out,
	const size_t *length,
	const struct mt792x_mcu_command *command)
{
	/* A builder needs its destination, its length and its identity. */
	if (out == NULL || length == NULL || command == NULL)
		return EINVAL;

	/* Only the two generations of the family exist. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Succeeded: the arguments are usable. */
	return 0;
}

/* Copies a composed payload to the caller's buffer if it fits there. */
static int
finish(
	const struct payload *payload,
	uint8_t *out,
	size_t capacity,
	size_t *length)
{
	/* A payload that does not fit is not written at all. */
	if (capacity < payload->used)
		return ENOBUFS;

	/* Copies the payload and reports its length. */
	kern_memcpy(out, payload->bytes, payload->used);
	*length = payload->used;

	/* Succeeded: the payload is in the caller's buffer. */
	return 0;
}

/* Fills every field of a command identity (a set, default option). */
static void
describe(
	struct mt792x_mcu_command *command,
	enum mt792x_mcu_kind kind,
	uint16_t id,
	enum mt792x_mcu_answer answer)
{
	/* Names the command. */
	command->kind = kind;
	command->id = id;
	command->ext_id = 0U;
	command->query = 0U;
	command->option = 0U;
	command->reserved[0] = 0U;
	command->reserved[1] = 0U;
	command->reserved[2] = 0U;
	command->answer = answer;
}

/* Appends bytes, all zero, to the payload; NULL when it would overflow. */
static uint8_t *
reserve(
	struct payload *payload,
	size_t bytes)
{
	uint8_t *start;

	/* The scratch buffer holds the longest payload; refuse an overflow. */
	if (bytes > PAYLOAD_SCRATCH_BYTES - payload->used)
		return NULL;

	/* The buffer starts zeroed, so the bytes are already zero. */
	start = payload->bytes + payload->used;
	payload->used += bytes;

	/* The first of the new bytes. */
	return start;
}

/* Appends a tag-length-value with its tag and length written. */
static uint8_t *
tlv_add(
	struct payload *payload,
	uint16_t tag,
	size_t bytes)
{
	uint8_t *tlv;

	/* Reserves the bytes. */
	tlv = reserve(payload, bytes);
	if (tlv == NULL)
		return NULL;

	/* Writes the tag and the length. */
	mt792x_le16_store(tlv, tag);
	mt792x_le16_store(tlv + 2, (uint16_t)bytes);

	/* The tag-length-value's first byte. */
	return tlv;
}

/* Appends a top-level tag-length-value of a station request and counts it. */
static uint8_t *
station_tlv_add(
	struct payload *payload,
	uint16_t tag,
	size_t bytes)
{
	uint8_t *tlv;

	/* Appends the tag-length-value. */
	tlv = tlv_add(payload, tag, bytes);
	if (tlv == NULL)
		return NULL;

	/* Counts it in the request header. */
	count_increment(payload, payload->station_count);

	/* The tag-length-value's first byte. */
	return tlv;
}

/* Appends a tag-length-value nested in the wireless table entry and counts it. */
static uint8_t *
wtbl_tlv_add(
	struct payload *payload,
	uint16_t tag,
	size_t bytes)
{
	uint8_t *tlv;

	/* Appends the tag-length-value. */
	tlv = tlv_add(payload, tag, bytes);
	if (tlv == NULL)
		return NULL;

	/* Counts it in the wireless table request header. */
	count_increment(payload, payload->wtbl_count);

	/* The tag-length-value's first byte. */
	return tlv;
}

/* Adds one to the 16-bit count at an offset of the payload. */
static void
count_increment(
	struct payload *payload,
	size_t where)
{
	uint16_t count;

	/* Reads, increments and writes back the count. */
	count = mt792x_le16_load(payload->bytes + where);
	count++;
	mt792x_le16_store(payload->bytes + where, count);
}

/* Writes the station request header and remembers where its count is. */
static int
station_request_begin(
	struct payload *payload,
	uint8_t bss_index,
	uint16_t wcid,
	uint8_t own_mac)
{
	uint8_t *header;

	/* Reserves the 8 header bytes. */
	header = reserve(payload, STATION_REQUEST_BYTES);
	if (header == NULL)
		return EINVAL;

	/* Names the BSS, the table entry and the own MAC. */
	header[STATION_REQUEST_BSS] = bss_index;
	header[STATION_REQUEST_WCID_LOW] = (uint8_t)(wcid & 0xffU);
	header[STATION_REQUEST_WCID_HIGH] = (uint8_t)(wcid >> 8);
	header[STATION_REQUEST_APPEND] = 1U;
	header[STATION_REQUEST_OWN_MAC] = own_mac;
	payload->station_count = STATION_REQUEST_COUNT;

	/* Succeeded: the header is written. */
	return 0;
}

/* Starts the wireless table entry tag-length-value: its header. */
static int
wtbl_begin(
	struct payload *payload,
	uint16_t wcid,
	uint8_t operation)
{
	uint8_t *tlv;
	uint8_t *header;

	/* The top-level tag-length-value is just its own 4 header bytes so far. */
	payload->wtbl_start = payload->used;
	tlv = station_tlv_add(payload, STATION_TAG_WTBL, TLV_HEADER_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Writes the table request header after it. */
	header = reserve(payload, WTBL_REQUEST_BYTES);
	if (header == NULL)
		return EINVAL;

	header[WTBL_REQUEST_WCID_LOW] = (uint8_t)(wcid & 0xffU);
	header[WTBL_REQUEST_OPERATION] = operation;
	header[WTBL_REQUEST_WCID_HIGH] = (uint8_t)(wcid >> 8);
	payload->wtbl_count = payload->wtbl_start + TLV_HEADER_BYTES + WTBL_REQUEST_COUNT;

	/* Succeeded: the nested list is open. */
	return 0;
}

/* Closes the wireless table entry: its length covers everything nested. */
static void
wtbl_finish(
	struct payload *payload)
{
	/* The length runs from the tag-length-value's start to the end. */
	mt792x_le16_store(payload->bytes + payload->wtbl_start + 2,
			  (uint16_t)(payload->used - payload->wtbl_start));
}

/* Copies a 6-byte MAC address. */
static void
address_copy(
	uint8_t *to,
	const uint8_t *from)
{
	/* Copies the 6 bytes. */
	kern_memcpy(to, from, 6U);
}

/* Writes the broadcast MAC address. */
static void
address_broadcast(
	uint8_t *to)
{
	/* Sets all 6 bytes. */
	kern_memset(to, 0xff, 6U);
}

/* Tells whether a MAC address is all zero. */
static int
address_is_zero(
	const uint8_t *address)
{
	size_t i;

	/* Looks for any nonzero byte. */
	for (i = 0U;
	     i < 6U;
	     i++) {
		if (address[i] != 0U)
			return 0;
	}

	/* Every byte is zero. */
	return 1;
}

/* The hardware BSS index of an own-MAC index (extended ones use 0). */
static uint8_t
own_mac_hardware_index(
	uint8_t own_mac_index)
{
	/* An own-MAC index above the extended start uses hardware BSS 0. */
	if (own_mac_index > OWN_MAC_EXTENDED_START)
		return 0U;

	/* Succeeded: the index is its own hardware BSS. */
	return own_mac_index;
}

/* The PHY mode byte of the BSS BASIC tag-length-value for a band. */
static uint8_t
bss_phy_mode(
	uint8_t band,
	uint8_t he)
{
	uint8_t mode;

	/* 2.4 GHz: b, g, n and, with HE, ax. */
	mode = 0U;
	if (band == WLAN_BAND_2GHZ) {
		mode = (uint8_t)(PHY_MODE_B | PHY_MODE_G | PHY_MODE_GN);
		if (he != 0U)
			mode |= PHY_MODE_AX_24G;
	} else {
		/* 5 GHz: a, n, ac and, with HE, ax. */
		mode = (uint8_t)(PHY_MODE_A | PHY_MODE_AN | PHY_MODE_AC);
		if (he != 0U)
			mode |= PHY_MODE_AX_5G;
	}

	/* The mode byte. */
	return mode;
}

/* The non-HT basic PHY word of the BSS BASIC tag-length-value for a band. */
static uint16_t
bss_non_ht_phy(
	uint8_t band,
	uint8_t he)
{
	uint16_t phy;

	/* 2.4 GHz: DSSS, ERP and HT; 5 GHz: OFDM, HT and VHT. */
	if (band == WLAN_BAND_2GHZ)
		phy = (uint16_t)(PHY_TYPE_DSSS | PHY_TYPE_ERP | PHY_TYPE_HT);
	else
		phy = (uint16_t)(PHY_TYPE_OFDM | PHY_TYPE_HT | PHY_TYPE_VHT);

	/* HE adds its bit. */
	if (he != 0U)
		phy |= PHY_TYPE_HE;

	/* The PHY word. */
	return phy;
}

/* Checks the BSS description against the ranges the firmware takes. */
static int
bss_info_check(
	enum mt792x_gen gen,
	const struct mt792x_bss_info *info)
{
	/* The band is one of the two the driver supports. */
	if (info->band > WLAN_BAND_5GHZ)
		return EINVAL;

	/* The width code is 20, 40, 80 or 160 MHz. */
	if (info->width_code > WLAN_LINK_WIDTH_160)
		return EINVAL;

	/* A connected BSS needs its channel and the radio's streams. */
	if (info->connected != 0U) {
		if (info->primary == 0U || info->center == 0U)
			return EINVAL;
		if (info->tx_streams == 0U)
			return EINVAL;

		/* Only connac2 sends the receive chain mask. */
		if (gen == MT792X_GEN_CONNAC2 && info->rx_chains == 0U)
			return EINVAL;
	}

	/* Connac3 sends the BSS's security: open or CCMP, nothing else. */
	if (gen == MT792X_GEN_CONNAC3 && info->security > MT792X_BSS_SECURITY_CCMP)
		return EINVAL;

	/* Succeeded: the description is in range. */
	return 0;
}

/* Writes the BSS BASIC tag-length-value. */
static int
bss_basic_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = tlv_add(payload, BSS_TAG_BASIC, BSS_BASIC_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Names the interface: active flag, own MAC, hardware BSS, band 0. */
	tlv[BSS_BASIC_ACTIVE] = 0U;
	if (info->active != 0U)
		tlv[BSS_BASIC_ACTIVE] = 1U;

	tlv[BSS_BASIC_OWN_MAC] = info->own_mac_index;
	tlv[BSS_BASIC_HW_BSS] = own_mac_hardware_index(info->own_mac_index);
	tlv[BSS_BASIC_BAND] = 0U;

	/* A station interface of an infrastructure network. */
	mt792x_le32_store(tlv + BSS_BASIC_CONNECTION_TYPE, CONNECTION_STATION_INFRA);

	/* The connection state is 1 only while the BSS is being deactivated. */
	tlv[BSS_BASIC_CONNECTION_STATE] = 0U;
	if (info->active == 0U)
		tlv[BSS_BASIC_CONNECTION_STATE] = 1U;

	/* The WMM set, the BSSID and the broadcast and station table indexes. */
	tlv[BSS_BASIC_WMM] = info->wmm_index;
	address_copy(tlv + BSS_BASIC_BSSID, info->bssid);
	mt792x_le16_store(tlv + BSS_BASIC_BROADCAST_WCID, info->group_wcid);
	mt792x_le16_store(tlv + BSS_BASIC_STATION_WCID, info->group_wcid);

	/* The beacon interval and the DTIM period. */
	mt792x_le16_store(tlv + BSS_BASIC_BEACON_INTERVAL, info->beacon_interval);
	tlv[BSS_BASIC_DTIM_PERIOD] = info->dtim_period;

	/* The PHY modes the interface may use on the band. */
	tlv[BSS_BASIC_PHY_MODE] = bss_phy_mode(info->band, info->he);
	mt792x_le16_store(tlv + BSS_BASIC_NON_HT_PHY, bss_non_ht_phy(info->band, info->he));
	tlv[BSS_BASIC_PHY_MODE_EXTENSION] = 0U;
	tlv[BSS_BASIC_LINK_INDEX] = 0U;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the BSS RLM (channel and width) tag-length-value. */
static int
bss_rlm_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = tlv_add(payload, BSS_TAG_RLM, BSS_RLM_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The channels, the bandwidth code, the streams and chains. */
	tlv[BSS_RLM_CONTROL] = info->primary;
	tlv[BSS_RLM_CENTER] = info->center;
	tlv[BSS_RLM_CENTER2] = 0U;
	tlv[BSS_RLM_BANDWIDTH] = info->width_code;
	tlv[BSS_RLM_TX_STREAMS] = info->tx_streams;
	tlv[BSS_RLM_RX_CHAINS] = info->rx_chains;
	tlv[BSS_RLM_SHORT_SLOT] = 1U;

	/* A width above 20 MHz allows 40 MHz operation. */
	tlv[BSS_RLM_HT_OPERATION] = 0U;
	if (info->width_code != WLAN_LINK_WIDTH_20)
		tlv[BSS_RLM_HT_OPERATION] = RLM_HT_OPERATION_40MHZ;

	/* The control channel's side of the center channel. */
	tlv[BSS_RLM_SECONDARY] = 0U;
	if (info->primary < info->center)
		tlv[BSS_RLM_SECONDARY] = RLM_SECONDARY_ABOVE;
	else if (info->primary > info->center)
		tlv[BSS_RLM_SECONDARY] = RLM_SECONDARY_BELOW;

	/* The band number is the link's band number. */
	tlv[BSS_RLM_BAND] = info->band;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Fills the QBSS (QoS flag) tag-length-value's body. */
static void
bss_qbss_fill(
	uint8_t *tlv,
	const struct mt792x_bss_info *info)
{
	/* The flag says whether the access point sent a WMM element. */
	tlv[BSS_QBSS_QOS] = 0U;
	if (info->qos != 0U)
		tlv[BSS_QBSS_QOS] = 1U;
}

/* Fills the HE_BASIC tag-length-value's body: thresholds and the radio's MCS maps. */
static void
bss_he_basic_fill(
	uint8_t *tlv,
	const struct mt792x_bss_info *info)
{
	/* The RTS threshold and the packet extension duration are the defaults. */
	mt792x_le16_store(tlv + BSS_HE_RTS_THRESHOLD, HE_RTS_THRESHOLD_DEFAULT);
	tlv[BSS_HE_PE_DURATION] = HE_PE_DURATION_DEFAULT;
	tlv[BSS_HE_SU_DISABLE] = 0U;

	/* The radio's own HE transmit maps; 80+80 is not used. */
	mt792x_le16_store(tlv + BSS_HE_MCS_80, info->he_tx_mcs_80);
	mt792x_le16_store(tlv + BSS_HE_MCS_160, info->he_tx_mcs_160);
	mt792x_le16_store(tlv + BSS_HE_MCS_8080, 0U);
}

/* Writes the BSS HE_BASIC and BSS_COLOR tag-length-values. */
static int
bss_he_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the HE description: thresholds and the radio's MCS maps. */
	tlv = tlv_add(payload, BSS_TAG_HE_BASIC, BSS_HE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	bss_he_basic_fill(tlv, info);

	/* Reserves the BSS color: enabled when the access point set a color. */
	tlv = tlv_add(payload, BSS_TAG_BSS_COLOR, BSS_COLOR_BYTES);
	if (tlv == NULL)
		return EINVAL;

	tlv[BSS_COLOR_ENABLE] = 0U;
	tlv[BSS_COLOR_VALUE] = 0U;
	if (info->he_bss_color != 0U) {
		tlv[BSS_COLOR_ENABLE] = 1U;
		tlv[BSS_COLOR_VALUE] = info->he_bss_color;
	}

	/* Succeeded: both tag-length-values are written. */
	return 0;
}

/* Checks the station record description against the firmware's ranges. */
static int
station_info_check(
	enum mt792x_gen gen,
	const struct mt792x_sta_info *info)
{
	/* The state is one of the two the driver uses. */
	if (info->state != MT792X_STA_STATE_NONE && info->state != MT792X_STA_STATE_ASSOC)
		return EINVAL;

	/* The group record has its own table index; an access point's is 1..14. */
	if (info->group != 0U) {
		if (info->wcid != MT792X_WCID_GROUP)
			return EINVAL;
	} else {
		if (info->wcid < MT792X_WCID_AP_FIRST || info->wcid > MT792X_WCID_AP_LAST)
			return EINVAL;
	}

	/* An enabled access point record that carries capabilities names a band and width. */
	if (info->enable != 0U && info->group == 0U && info->has_caps != 0U &&
	    info->state == MT792X_STA_STATE_ASSOC) {
		if (info->caps.band > WLAN_BAND_5GHZ)
			return EINVAL;
		if (info->caps.width_code > WLAN_LINK_WIDTH_160)
			return EINVAL;
	}

	/*
	 * Connac3 reads the band and the legacy rates of an access point
	 * record's capabilities even before association, so the band must be
	 * a known one and the rates must have been filled in.
	 */
	if (gen == MT792X_GEN_CONNAC3 && info->enable != 0U && info->group == 0U) {
		if (info->caps.band > WLAN_BAND_5GHZ)
			return EINVAL;
		if (info->caps.legacy_rates == 0U)
			return EINVAL;
		if (info->has_caps != 0U && info->caps.width_code > WLAN_LINK_WIDTH_160)
			return EINVAL;
	}

	/* Succeeded: the description is in range. */
	return 0;
}

/* Writes the station record BASIC tag-length-value. */
static int
station_basic_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;
	uint16_t extra;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_BASIC, STATION_BASIC_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The connection type: the access point, or the interface's group. */
	if (info->group != 0U)
		mt792x_le32_store(tlv + STATION_BASIC_CONNECTION_TYPE, CONNECTION_BROADCAST_INFRA);
	else
		mt792x_le32_store(tlv + STATION_BASIC_CONNECTION_TYPE, CONNECTION_AP_INFRA);

	/* The connection state: port secure while enabled. */
	tlv[STATION_BASIC_CONNECTION_STATE] = CONNECTION_STATE_DISCONNECTED;
	if (info->enable != 0U)
		tlv[STATION_BASIC_CONNECTION_STATE] = CONNECTION_STATE_PORT_SECURE;

	/* The access point's WMM support, its AID and its address. */
	tlv[STATION_BASIC_QOS] = 0U;
	if (info->group == 0U && info->has_caps != 0U && info->caps.qos != 0U)
		tlv[STATION_BASIC_QOS] = 1U;

	mt792x_le16_store(tlv + STATION_BASIC_AID, info->aid);
	address_copy(tlv + STATION_BASIC_ADDRESS, info->address);

	/* The extra information: version, and "new" until the record is associated. */
	extra = EXTRA_INFO_VERSION;
	if (info->enable != 0U && (info->group != 0U || info->state != MT792X_STA_STATE_ASSOC))
		extra |= EXTRA_INFO_NEW;

	mt792x_le16_store(tlv + STATION_BASIC_EXTRA, extra);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the capability tag-length-values of an associated access point. */
static int
station_capabilities_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	const struct mt792x_sta_caps *caps;
	int error;

	caps = &info->caps;

	/* The HT and VHT capabilities, as the access point speaks them. */
	error = station_ht_vht_add(payload, info);
	if (error != 0)
		return error;

	/* The two HE forms. */
	if ((caps->phy_modes & MT792X_PHY_HE) != 0U) {
		error = station_he_add(payload, info);
		if (error != 0)
			return error;
	}

	/* The PHY and rate-adaptation tag-length-values. */
	error = station_phy_add(payload, info);
	if (error != 0)
		return error;

	error = station_ra_add(payload, info);
	if (error != 0)
		return error;

	/* Succeeded: the capability tag-length-values are written. */
	return 0;
}

/* Writes the HT and VHT tag-length-values of an associated access point. */
static int
station_ht_vht_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	const struct mt792x_sta_caps *caps;
	uint8_t *tlv;

	caps = &info->caps;

	/* The HT capability, when the access point speaks HT. */
	if ((caps->phy_modes & MT792X_PHY_HT) != 0U) {
		tlv = station_tlv_add(payload, STATION_TAG_HT, STATION_HT_BYTES);
		if (tlv == NULL)
			return EINVAL;

		mt792x_le16_store(tlv + STATION_HT_CAPABILITY, caps->ht_capability_info);
	}

	/* The VHT capability and the MCS map, which serves both directions. */
	if ((caps->phy_modes & MT792X_PHY_VHT) != 0U) {
		tlv = station_tlv_add(payload, STATION_TAG_VHT, STATION_VHT_BYTES);
		if (tlv == NULL)
			return EINVAL;

		mt792x_le32_store(tlv + STATION_VHT_CAPABILITY, caps->vht_capability_info);
		mt792x_le16_store(tlv + STATION_VHT_RX_MCS_MAP, caps->vht_mcs_map);
		mt792x_le16_store(tlv + STATION_VHT_TX_MCS_MAP, caps->vht_mcs_map);
	}

	/* Succeeded: the HT and VHT tag-length-values are written. */
	return 0;
}

/* The HE capability flag word the firmware derives from the HE bytes. */
static uint32_t
he_flags(
	const uint8_t *mac,
	const uint8_t *phy)
{
	uint32_t flags;

	/* Sets one flag for each capability bit the access point announced. */
	flags = 0U;
	if ((mac[0] & HE_M0_HTC) != 0U)
		flags |= HE_FLAG_HTC;
	if ((mac[2] & HE_M2_BSR) != 0U)
		flags |= HE_FLAG_BSR;
	if ((mac[3] & HE_M3_OM) != 0U)
		flags |= HE_FLAG_OM;
	if ((mac[4] & HE_M4_AMSDU_IN_AMPDU) != 0U)
		flags |= HE_FLAG_AMSDU_IN_AMPDU;
	if ((mac[4] & HE_M4_BQR) != 0U)
		flags |= HE_FLAG_BQR;
	if ((phy[0] & (HE_P0_RU_2G | HE_P0_RU_5G)) != 0U)
		flags |= HE_FLAG_RU242_BW20;
	if ((phy[1] & HE_P1_LDPC) != 0U)
		flags |= HE_FLAG_LDPC;
	if ((phy[1] & HE_P1_SU_1LTF_08GI) != 0U)
		flags |= HE_FLAG_SU_1LTF_08GI;
	if ((phy[2] & HE_P2_NDP_4LTF) != 0U)
		flags |= HE_FLAG_NDP_4LTF;
	if ((phy[2] & HE_P2_TX_STBC_80) != 0U)
		flags |= HE_FLAG_TX_STBC_80;
	if ((phy[2] & HE_P2_RX_STBC_80) != 0U)
		flags |= HE_FLAG_RX_STBC_80;
	if ((phy[6] & HE_P6_PARTIAL_BW_EXT) != 0U)
		flags |= HE_FLAG_PARTIAL_BW_EXT;
	if ((phy[7] & HE_P7_SU_MU_4LTF_08GI) != 0U)
		flags |= HE_FLAG_SU_MU_4LTF_08GI;
	if ((phy[7] & HE_P7_TX_STBC_ABOVE_80) != 0U)
		flags |= HE_FLAG_TX_STBC_ABOVE_80;
	if ((phy[7] & HE_P7_RX_STBC_ABOVE_80) != 0U)
		flags |= HE_FLAG_RX_STBC_ABOVE_80;
	if ((phy[8] & HE_P8_ER_SU_4LTF_08GI) != 0U)
		flags |= HE_FLAG_ER_SU_4LTF_08GI;
	if ((phy[8] & HE_P8_ER_SU_1LTF_08GI) != 0U)
		flags |= HE_FLAG_ER_SU_1LTF_08GI;
	if ((phy[9] & HE_P9_TRIGGERED_CQI) != 0U)
		flags |= HE_FLAG_TRIGGERED_CQI;
	if ((phy[9] & HE_P9_TX_1024QAM) != 0U)
		flags |= HE_FLAG_TX_1024QAM;
	if ((phy[9] & HE_P9_RX_1024QAM) != 0U)
		flags |= HE_FLAG_RX_1024QAM;

	/* The flag word. */
	return flags;
}

/* Writes the two HE tag-length-values of an associated access point. */
static int
station_he_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	const struct mt792x_sta_caps *caps;
	uint8_t *tlv;

	caps = &info->caps;

	/* The first form: derived flags and the capability fields. */
	tlv = station_tlv_add(payload, STATION_TAG_HE, STATION_HE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	mt792x_le32_store(tlv + STATION_HE_FLAGS, he_flags(caps->he_mac, caps->he_phy));
	tlv[STATION_HE_FRAME_DURATION] = (uint8_t)((caps->he_mac[1] & HE_M1_PAD_MASK) >> HE_M1_PAD_SHIFT);
	tlv[STATION_HE_AMPDU_EXPONENT] = (uint8_t)((caps->he_mac[3] & HE_M3_AMPDU_MASK) >> HE_M3_AMPDU_SHIFT);
	tlv[STATION_HE_BANDWIDTH_SET] = (uint8_t)((caps->he_phy[0] & HE_P0_WIDTH_MASK) >> HE_P0_WIDTH_SHIFT);
	tlv[STATION_HE_DEVICE_CLASS] = (uint8_t)((caps->he_phy[1] & HE_P1_CLASS_A) >> HE_P1_CLASS_A_SHIFT);
	tlv[STATION_HE_DCM_TX_MODE] = (uint8_t)(caps->he_phy[3] & HE_P3_DCM_TX_MASK);
	tlv[STATION_HE_DCM_TX_NSS] = (uint8_t)((caps->he_phy[3] & HE_P3_DCM_TX_NSS) >> HE_P3_DCM_TX_NSS_SHIFT);
	tlv[STATION_HE_DCM_RX_MODE] = (uint8_t)((caps->he_phy[3] & HE_P3_DCM_RX_MASK) >> HE_P3_DCM_RX_SHIFT);

	/* The reference stores the DCM maximum RU field in the receive NSS byte. */
	tlv[STATION_HE_DCM_RX_NSS] = (uint8_t)((caps->he_phy[8] & HE_P8_DCM_RU_MASK) >> HE_P8_DCM_RU_SHIFT);
	tlv[STATION_HE_PUNCTURED_PREAMBLE] = (uint8_t)(caps->he_phy[1] & HE_P1_PUNCTURED_MASK);
	tlv[STATION_HE_PACKET_EXTENSION] = HE_PACKET_EXTENSION_FIRST;
	mt792x_le16_store(tlv + STATION_HE_MCS_80, caps->he_mcs_80);
	if (caps->width_code == WLAN_LINK_WIDTH_160)
		mt792x_le16_store(tlv + STATION_HE_MCS_160, caps->he_mcs_160);

	/* The second form: the raw capability bytes and the same MCS words. */
	tlv = station_tlv_add(payload, STATION_TAG_HE_V2, STATION_HE_V2_BYTES);
	if (tlv == NULL)
		return EINVAL;

	station_he_v2_fill(tlv, caps);

	/* Succeeded: both HE tag-length-values are written. */
	return 0;
}

/* Fills the second HE form's body: the raw capability bytes and the MCS words. */
static void
station_he_v2_fill(
	uint8_t *tlv,
	const struct mt792x_sta_caps *caps)
{
	/* The access point's HE MAC and PHY capability bytes, unchanged. */
	kern_memcpy(tlv + STATION_HE_V2_MAC, caps->he_mac, HE_MAC_BYTES);
	kern_memcpy(tlv + STATION_HE_V2_PHY, caps->he_phy, HE_PHY_BYTES);
	tlv[STATION_HE_V2_PACKET_EXTENSION] = HE_PACKET_EXTENSION_SECOND;

	/* The 80 MHz map always; the 160 MHz map only for a 160 MHz link. */
	mt792x_le16_store(tlv + STATION_HE_V2_MCS_80, caps->he_mcs_80);
	if (caps->width_code == WLAN_LINK_WIDTH_160)
		mt792x_le16_store(tlv + STATION_HE_V2_MCS_160, caps->he_mcs_160);
}

/* The PHY type byte of a station record. */
static uint8_t
phy_type_of(
	const struct mt792x_sta_caps *caps)
{
	uint8_t type;

	/* On 2.4 GHz the legacy modes are DSSS and ERP; on 5 GHz OFDM. */
	type = 0U;
	if (caps->band == WLAN_BAND_2GHZ) {
		if ((caps->phy_modes & MT792X_PHY_CCK) != 0U)
			type |= PHY_TYPE_DSSS;
		if ((caps->phy_modes & MT792X_PHY_OFDM) != 0U)
			type |= PHY_TYPE_ERP;
	} else {
		if ((caps->phy_modes & MT792X_PHY_OFDM) != 0U)
			type |= PHY_TYPE_OFDM;
	}

	/* The newer amendments add their bits. */
	if ((caps->phy_modes & MT792X_PHY_HT) != 0U)
		type |= PHY_TYPE_HT;
	if ((caps->phy_modes & MT792X_PHY_VHT) != 0U)
		type |= PHY_TYPE_VHT;
	if ((caps->phy_modes & MT792X_PHY_HE) != 0U)
		type |= PHY_TYPE_HE;

	/* The PHY type byte. */
	return type;
}

/* The A-MPDU byte: exponent in bits 1:0, minimum spacing in bits 4:2. */
static uint8_t
ampdu_byte(
	const struct mt792x_sta_caps *caps)
{
	uint8_t value;

	/* Packs the access point's receive limits. */
	value = (uint8_t)(caps->ampdu_exponent & AMPDU_EXPONENT_MASK);
	value |= (uint8_t)((caps->mpdu_density_code & AMPDU_DENSITY_MASK) << AMPDU_DENSITY_SHIFT);

	/* The A-MPDU byte. */
	return value;
}

/* Writes the station record PHY tag-length-value. */
static int
station_phy_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;
	uint16_t basic_rates;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_PHY, STATION_PHY_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/*
	 * The basic rates are a bitmap in the band's own rate order: on 5 GHz
	 * the first rate is 6 Mbit/s, so the four CCK bits drop out.
	 */
	basic_rates = info->basic_rates;
	if (info->caps.band != WLAN_BAND_2GHZ)
		basic_rates = (uint16_t)(basic_rates >> 4);

	mt792x_le16_store(tlv + STATION_PHY_BASIC_RATE, basic_rates);
	tlv[STATION_PHY_TYPE] = phy_type_of(&info->caps);
	tlv[STATION_PHY_AMPDU] = ampdu_byte(&info->caps);
	tlv[STATION_PHY_RCPI] = info->rcpi;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* The legacy rate word: CCK rates in bits 3:0, OFDM rates in bits 13:6. */
static uint16_t
ra_legacy_word(
	uint16_t rates)
{
	uint16_t word;

	/* The link's rates list 4 CCK rates then 8 OFDM rates. */
	word = (uint16_t)(rates & RA_CCK_MASK);
	word |= (uint16_t)(((rates >> 4) & 0xffU) << RA_OFDM_SHIFT);

	/* The legacy rate word. */
	return word;
}

/* Writes the station record RA (rate adaptation inputs) tag-length-value. */
static int
station_ra_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_RA, STATION_RA_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The legacy rates, and the HT receive MCS bitmask when HT is used. */
	mt792x_le16_store(tlv + STATION_RA_LEGACY, ra_legacy_word(info->caps.legacy_rates));
	if ((info->caps.phy_modes & MT792X_PHY_HT) != 0U) {
		tlv[STATION_RA_HT_MASK] = info->caps.ht_mcs[0];
		tlv[STATION_RA_HT_MASK + 1U] = info->caps.ht_mcs[1];
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the station record STATE tag-length-value. */
static int
station_state_add(
	struct payload *payload,
	const struct mt792x_sta_info *info,
	int with_caps)
{
	uint8_t *tlv;
	uint8_t streams;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_STATE, STATION_STATE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The state itself. */
	tlv[STATION_STATE_VALUE] = info->state;

	/* A VHT access point gets its width and receive streams as the mode. */
	if (with_caps != 0 && (info->caps.phy_modes & MT792X_PHY_VHT) != 0U) {
		streams = 0U;
		if (info->caps.nss != 0U)
			streams = (uint8_t)(info->caps.nss - 1U);

		tlv[STATION_STATE_VHT_MODE] = (uint8_t)(info->caps.width_code |
							(streams << VHT_MODE_STREAMS_SHIFT));
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* The generic part of the wireless table entry of an access point or group. */
static int
station_wtbl_add(
	struct payload *payload,
	const struct mt792x_sta_info *info,
	int with_caps)
{
	const struct mt792x_sta_caps *caps;
	uint8_t *tlv;
	uint8_t own_mac;
	uint8_t exponent;
	uint8_t vht_exponent;
	int error;

	caps = &info->caps;

	/* Opens the wireless table entry; "reset and set" replaces the entry. */
	error = wtbl_begin(payload, info->wcid, WTBL_OPERATION_RESET_AND_SET);
	if (error != 0)
		return error;

	/* A removed record leaves its entry empty. */
	if (info->enable == 0U) {
		wtbl_finish(payload);
		return 0;
	}

	/* The generic part: peer address, own MAC, QoS and AID. */
	tlv = wtbl_tlv_add(payload, WTBL_TAG_GENERIC, WTBL_GENERIC_BYTES);
	if (tlv == NULL)
		return EINVAL;

	own_mac = info->own_mac_index;
	if (info->group != 0U) {
		/* The group entry takes the BSSID once known, else broadcast. */
		own_mac = OWN_MAC_GROUP;
		if (address_is_zero(info->address) != 0)
			address_broadcast(tlv + WTBL_GENERIC_ADDRESS);
		else
			address_copy(tlv + WTBL_GENERIC_ADDRESS, info->address);
	} else {
		/* The access point's entry has its address, QoS and the AID. */
		address_copy(tlv + WTBL_GENERIC_ADDRESS, info->address);
		if (info->has_caps != 0U && caps->qos != 0U)
			tlv[WTBL_GENERIC_QOS] = 1U;

		mt792x_le16_store(tlv + WTBL_GENERIC_AID, info->aid);
	}

	tlv[WTBL_GENERIC_OWN_MAC] = own_mac;

	/* The receive part: accept frames of the BSS (RCA1, RCA2, RV set). */
	tlv = wtbl_tlv_add(payload, WTBL_TAG_RX, WTBL_RX_BYTES);
	if (tlv == NULL)
		return EINVAL;

	tlv[WTBL_RX_RCA1] = 1U;
	tlv[WTBL_RX_RCA2] = 1U;
	tlv[WTBL_RX_RV] = 1U;

	/* The header translation: frames travel to the DS, no translation. */
	tlv = wtbl_tlv_add(payload, WTBL_TAG_HDR_TRANS, WTBL_HDR_TRANS_BYTES);
	if (tlv == NULL)
		return EINVAL;

	tlv[WTBL_HDR_TRANS_TO_DS] = 1U;
	tlv[WTBL_HDR_TRANS_NO_RX] = 1U;

	/* The group entry stops here. */
	if (info->group != 0U) {
		wtbl_finish(payload);
		return 0;
	}

	/* The HT part, when the access point speaks HT. */
	exponent = (uint8_t)(caps->ampdu_exponent & AMPDU_EXPONENT_MASK);
	if (with_caps != 0 && (caps->phy_modes & MT792X_PHY_VHT) != 0U) {
		vht_exponent = (uint8_t)((caps->vht_capability_info & VHT_CAP_AMPDU_EXPONENT_MASK) >> VHT_CAP_AMPDU_EXPONENT_SHIFT);
		if (vht_exponent > exponent)
			exponent = vht_exponent;
	}

	if (with_caps != 0 && (caps->phy_modes & MT792X_PHY_HT) != 0U) {
		tlv = wtbl_tlv_add(payload, WTBL_TAG_HT, WTBL_HT_BYTES);
		if (tlv == NULL)
			return EINVAL;

		tlv[WTBL_HT_FLAG] = 1U;
		if ((caps->ht_capability_info & HT_CAP_LDPC) != 0U)
			tlv[WTBL_HT_LDPC] = 1U;

		tlv[WTBL_HT_FACTOR] = exponent;
		tlv[WTBL_HT_DENSITY] = (uint8_t)(caps->mpdu_density_code & AMPDU_DENSITY_MASK);
	}

	/* The VHT part, when the access point speaks VHT. */
	if (with_caps != 0 && (caps->phy_modes & MT792X_PHY_VHT) != 0U) {
		tlv = wtbl_tlv_add(payload, WTBL_TAG_VHT, WTBL_VHT_BYTES);
		if (tlv == NULL)
			return EINVAL;

		if ((caps->vht_capability_info & VHT_CAP_RX_LDPC) != 0U)
			tlv[WTBL_VHT_LDPC] = 1U;

		tlv[WTBL_VHT_FLAG] = 1U;
	}

	/* The spatial multiplexing power save part, always present, off. */
	tlv = wtbl_tlv_add(payload, WTBL_TAG_SMPS, WTBL_SMPS_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Closes the nested list. */
	wtbl_finish(payload);

	/* Succeeded: the wireless table entry is written. */
	return 0;
}

/*
 * Appends a tag-length-value of a connac3 request that keeps the count of its
 * tag-length-values in bytes 2..3 of the request header (the BSS and EDCA
 * requests), and counts it.
 */
static uint8_t *
counted_tlv_add(
	struct payload *payload,
	uint16_t tag,
	size_t bytes)
{
	uint8_t *tlv;

	/* Appends the tag-length-value. */
	tlv = tlv_add(payload, tag, bytes);
	if (tlv == NULL)
		return NULL;

	/* Counts it in the request header. */
	count_increment(payload, BSS3_REQUEST_COUNT);

	/* The tag-length-value's first byte. */
	return tlv;
}

/*
 * Writes every tag-length-value of the connac3 BSS information command after
 * its request header: BASIC, SEC, RATE, QBSS, MLD, IFS_TIME, then HE_BASIC and
 * BSS_COLOR when HE is used, then (connected only) RLM and 11V_MBSSID.
 */
static int
bss3_compose(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	int error;

	/* The always-present descriptions of the BSS. */
	error = bss3_basic_add(payload, info);
	if (error != 0)
		return error;

	error = bss3_sec_add(payload, info);
	if (error != 0)
		return error;

	error = bss3_rate_add(payload, info);
	if (error != 0)
		return error;

	error = bss3_qos_add(payload, info);
	if (error != 0)
		return error;

	error = bss3_mld_add(payload, info);
	if (error != 0)
		return error;

	error = bss3_ifs_add(payload);
	if (error != 0)
		return error;

	/* The HE description and color, when HE is used. */
	if (info->he != 0U) {
		error = bss3_he_add(payload, info);
		if (error != 0)
			return error;

		error = bss3_color_add(payload, info);
		if (error != 0)
			return error;
	}

	/* The channel and the multiple-BSSID description, once connected. */
	if (info->connected != 0U) {
		error = bss3_rlm_add(payload, info);
		if (error != 0)
			return error;

		error = bss3_mbssid_add(payload);
		if (error != 0)
			return error;
	}

	/* Succeeded: every tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS BASIC tag-length-value. */
static int
bss3_basic_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;
	uint16_t station_wcid;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS_TAG_BASIC, BSS_BASIC_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Names the interface: active flag, own MAC, hardware BSS and band. */
	tlv[BSS_BASIC_ACTIVE] = 0U;
	if (info->active != 0U)
		tlv[BSS_BASIC_ACTIVE] = 1U;

	tlv[BSS_BASIC_OWN_MAC] = info->own_mac_index;
	tlv[BSS_BASIC_HW_BSS] = own_mac_hardware_index(info->own_mac_index);
	tlv[BSS_BASIC_BAND] = info->band_index;

	/* A station interface of an infrastructure network. */
	mt792x_le32_store(tlv + BSS_BASIC_CONNECTION_TYPE, CONNECTION_STATION_INFRA);

	/* The connection state is 1 until the BSS is connected. */
	tlv[BSS_BASIC_CONNECTION_STATE] = 0U;
	if (info->connected == 0U)
		tlv[BSS_BASIC_CONNECTION_STATE] = 1U;

	/* The WMM set, the BSSID and the broadcast table index. */
	tlv[BSS_BASIC_WMM] = info->wmm_index;
	address_copy(tlv + BSS_BASIC_BSSID, info->bssid);
	mt792x_le16_store(tlv + BSS_BASIC_BROADCAST_WCID, info->group_wcid);

	/* The access point's table index; before it has one, the group's. */
	station_wcid = info->ap_wcid;
	if (info->connected == 0U && info->ap_wcid == 0U)
		station_wcid = info->group_wcid;

	mt792x_le16_store(tlv + BSS_BASIC_STATION_WCID, station_wcid);

	/* The beacon interval and the DTIM period. */
	mt792x_le16_store(tlv + BSS_BASIC_BEACON_INTERVAL, info->beacon_interval);
	tlv[BSS_BASIC_DTIM_PERIOD] = info->dtim_period;

	/* The PHY modes the interface may use; the basic PHY is a type number. */
	tlv[BSS_BASIC_PHY_MODE] = bss_phy_mode(info->band, info->he);
	if (info->band == WLAN_BAND_2GHZ)
		mt792x_le16_store(tlv + BSS_BASIC_NON_HT_PHY, BSS3_PHY_TYPE_ERP_INDEX);
	else
		mt792x_le16_store(tlv + BSS_BASIC_NON_HT_PHY, BSS3_PHY_TYPE_OFDM_INDEX);

	tlv[BSS_BASIC_PHY_MODE_EXTENSION] = 0U;
	tlv[BSS_BASIC_LINK_INDEX] = info->bss_index;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS SEC (security) tag-length-value. */
static int
bss3_sec_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS3_TAG_SEC, BSS3_SEC_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* An open BSS, or a WPA2-PSK one once its first key is on the way. */
	tlv[BSS3_SEC_MODE] = BSS3_SEC_MODE_OPEN;
	tlv[BSS3_SEC_STATUS] = BSS3_SEC_STATUS_OPEN;
	tlv[BSS3_SEC_CIPHER] = BSS3_SEC_CIPHER_NONE;
	if (info->security == MT792X_BSS_SECURITY_CCMP) {
		tlv[BSS3_SEC_MODE] = BSS3_SEC_MODE_WPA2_PSK;
		tlv[BSS3_SEC_STATUS] = BSS3_SEC_STATUS_WPA2;
		tlv[BSS3_SEC_CIPHER] = BSS3_SEC_CIPHER_CCMP;
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS RATE tag-length-value. */
static int
bss3_rate_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS3_TAG_RATE, BSS3_RATE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/*
	 * 2.4 GHz allows the CCK and OFDM rates, a short preamble, and sends
	 * group frames at 1 Mbit/s; 5 GHz sends them at 6 Mbit/s.
	 */
	if (info->band == WLAN_BAND_2GHZ) {
		mt792x_le16_store(tlv + BSS3_RATE_BASIC, BSS3_BASIC_RATE_2GHZ);
		tlv[BSS3_RATE_SHORT_PREAMBLE] = 1U;
		tlv[BSS3_RATE_BROADCAST] = BSS3_FIXED_RATE_2GHZ;
		tlv[BSS3_RATE_MULTICAST] = BSS3_FIXED_RATE_2GHZ;
	} else {
		mt792x_le16_store(tlv + BSS3_RATE_BASIC, BSS3_BASIC_RATE_5GHZ);
		tlv[BSS3_RATE_SHORT_PREAMBLE] = 0U;
		tlv[BSS3_RATE_BROADCAST] = BSS3_FIXED_RATE_5GHZ;
		tlv[BSS3_RATE_MULTICAST] = BSS3_FIXED_RATE_5GHZ;
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS QBSS (QoS flag) tag-length-value. */
static int
bss3_qos_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS_TAG_QBSS, BSS_QBSS_BYTES);
	if (tlv == NULL)
		return EINVAL;

	bss_qbss_fill(tlv, info);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS MLD tag-length-value in its "not part of an MLD" form. */
static int
bss3_mld_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS3_TAG_MLD, BSS3_MLD_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* No group, no remap, no link; the interface's own id and address. */
	tlv[BSS3_MLD_GROUP] = BSS3_MLD_NONE;
	tlv[BSS3_MLD_OWN] = (uint8_t)(info->bss_index + BSS3_MLD_OWN_BASE);
	address_copy(tlv + BSS3_MLD_ADDRESS, info->own_address);
	tlv[BSS3_MLD_REMAP] = BSS3_MLD_NONE;
	tlv[BSS3_MLD_LINK] = BSS3_MLD_NONE;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS IFS_TIME tag-length-value: a 9 us slot. */
static int
bss3_ifs_add(
	struct payload *payload)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS3_TAG_IFS_TIME, BSS3_IFS_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Only the slot time is given; the other times keep the firmware's. */
	tlv[BSS3_IFS_SLOT_VALID] = 1U;
	mt792x_le16_store(tlv + BSS3_IFS_SLOT_TIME, BSS3_SLOT_TIME_SHORT);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS HE_BASIC tag-length-value. */
static int
bss3_he_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS_TAG_HE_BASIC, BSS_HE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	bss_he_basic_fill(tlv, info);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/*
 * Writes the connac3 BSS_COLOR tag-length-value.
 *
 * The color is enabled only once connected and only when the access point
 * announced one; before that both fields are 0.
 */
static int
bss3_color_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS_TAG_BSS_COLOR, BSS_COLOR_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Enables the color of a connected BSS that has one. */
	tlv[BSS_COLOR_ENABLE] = 0U;
	tlv[BSS_COLOR_VALUE] = 0U;
	if (info->connected != 0U) {
		tlv[BSS_COLOR_VALUE] = info->he_bss_color;
		if (info->he_bss_color != 0U)
			tlv[BSS_COLOR_ENABLE] = 1U;
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS RLM (channel and width) tag-length-value. */
static int
bss3_rlm_add(
	struct payload *payload,
	const struct mt792x_bss_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = counted_tlv_add(payload, BSS_TAG_RLM, BSS_RLM_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The channels, the bandwidth code, and the stream count twice. */
	tlv[BSS_RLM_CONTROL] = info->primary;
	tlv[BSS_RLM_CENTER] = info->center;
	tlv[BSS_RLM_CENTER2] = 0U;
	tlv[BSS_RLM_BANDWIDTH] = info->width_code;
	tlv[BSS_RLM_TX_STREAMS] = info->tx_streams;
	tlv[BSS_RLM_RX_CHAINS] = info->tx_streams;

	/* A width above 20 MHz allows 40 MHz operation. */
	tlv[BSS3_RLM_HT_OPERATION] = 0U;
	if (info->width_code != WLAN_LINK_WIDTH_20)
		tlv[BSS3_RLM_HT_OPERATION] = RLM_HT_OPERATION_40MHZ;

	/* The control channel's side of the center channel. */
	tlv[BSS3_RLM_SECONDARY] = 0U;
	if (info->primary < info->center)
		tlv[BSS3_RLM_SECONDARY] = RLM_SECONDARY_ABOVE;
	else if (info->primary > info->center)
		tlv[BSS3_RLM_SECONDARY] = RLM_SECONDARY_BELOW;

	/* The band number: 1 for 2.4 GHz, 2 for 5 GHz. */
	tlv[BSS3_RLM_BAND] = BSS3_RLM_BAND_5GHZ;
	if (info->band == WLAN_BAND_2GHZ)
		tlv[BSS3_RLM_BAND] = BSS3_RLM_BAND_2GHZ;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 BSS 11V_MBSSID tag-length-value: not in a multiple-BSSID set. */
static int
bss3_mbssid_add(
	struct payload *payload)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value; its three fields are all 0. */
	tlv = counted_tlv_add(payload, BSS3_TAG_MBSSID, BSS3_MBSSID_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/*
 * Writes the tag-length-values of a connac3 station record after its request
 * header.
 *
 * A removal is REMOVE and MLD_OFF.  The group record is HDR_TRANS alone.  An
 * access point record is BASIC, PHY, (HT, VHT and HE_V2 when it is associated
 * with capabilities), RA, STATE, MLD (once it has a state other than NONE)
 * and HDR_TRANS.
 */
static int
sta3_compose(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	int with_caps;
	int error;

	/* A removal names the record and clears its MLD binding. */
	if (info->enable == 0U) {
		error = sta3_remove_add(payload);
		if (error != 0)
			return error;

		/* Succeeded: the removal is composed. */
		return 0;
	}

	/* The group record only turns the receive header translation off. */
	if (info->group != 0U) {
		error = sta3_hdr_trans_add(payload);
		if (error != 0)
			return error;

		/* Succeeded: the group record is composed. */
		return 0;
	}

	/* Capabilities go only into an associated record that has them. */
	with_caps = 0;
	if (info->has_caps != 0U && info->state == MT792X_STA_STATE_ASSOC)
		with_caps = 1;

	/* The access point's basic identity and its PHY description. */
	error = station_basic_add(payload, info);
	if (error != 0)
		return error;

	error = sta3_phy_add(payload, info);
	if (error != 0)
		return error;

	/* The HT, VHT and HE capabilities, as the access point speaks them. */
	if (with_caps != 0) {
		error = station_ht_vht_add(payload, info);
		if (error != 0)
			return error;

		if ((info->caps.phy_modes & MT792X_PHY_HE) != 0U) {
			error = sta3_he_v2_add(payload, info);
			if (error != 0)
				return error;
		}
	}

	/* The rate-adaptation inputs and the state. */
	error = sta3_ra_add(payload, info);
	if (error != 0)
		return error;

	error = sta3_state_add(payload, info);
	if (error != 0)
		return error;

	/* A record past state NONE binds itself to a one-link MLD. */
	if (info->state != MT792X_STA_STATE_NONE) {
		error = sta3_mld_add(payload, info);
		if (error != 0)
			return error;
	}

	/* The receive header translation is off. */
	error = sta3_hdr_trans_add(payload);
	if (error != 0)
		return error;

	/* Succeeded: the record is composed. */
	return 0;
}

/* Writes the connac3 station PHY tag-length-value. */
static int
sta3_phy_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;
	uint16_t basic_rates;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_PHY, STATION_PHY_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The basic rates are in the band's own rate order, as on connac2. */
	basic_rates = info->basic_rates;
	if (info->caps.band != WLAN_BAND_2GHZ)
		basic_rates = (uint16_t)(basic_rates >> 4);

	mt792x_le16_store(tlv + STATION_PHY_BASIC_RATE, basic_rates);

	/* The RTS policy and the RCPI are not used. */
	tlv[STATION_PHY_RCPI] = 0U;
	tlv[STATION3_PHY_RTS_POLICY] = 0U;

	/* An associated record with capabilities reports what it agreed. */
	if (info->has_caps != 0U) {
		tlv[STATION_PHY_TYPE] = phy_type_of(&info->caps);
		tlv[STATION_PHY_AMPDU] = ampdu_byte(&info->caps);
		tlv[STATION3_PHY_MAX_AMPDU] = info->caps.ampdu_exponent;
	} else if (info->caps.band == WLAN_BAND_2GHZ) {
		/* Before association 2.4 GHz is DSSS and ERP, no A-MPDU. */
		tlv[STATION_PHY_TYPE] = (uint8_t)(PHY_TYPE_DSSS | PHY_TYPE_ERP);
	} else {
		/* Before association 5 GHz is OFDM, no A-MPDU. */
		tlv[STATION_PHY_TYPE] = PHY_TYPE_OFDM;
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the HE_V2 tag-length-value of a connac3 station record. */
static int
sta3_he_v2_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_HE_V2, STATION_HE_V2_BYTES);
	if (tlv == NULL)
		return EINVAL;

	station_he_v2_fill(tlv, &info->caps);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 station RA tag-length-value. */
static int
sta3_ra_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_RA, STATION_RA_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The legacy rates always; the HT receive bitmask only with capabilities. */
	mt792x_le16_store(tlv + STATION_RA_LEGACY, ra_legacy_word(info->caps.legacy_rates));
	if (info->has_caps != 0U && (info->caps.phy_modes & MT792X_PHY_HT) != 0U) {
		tlv[STATION_RA_HT_MASK] = info->caps.ht_mcs[0];
		tlv[STATION_RA_HT_MASK + 1U] = info->caps.ht_mcs[1];
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 station STATE tag-length-value (the version 2 layout). */
static int
sta3_state_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_STATE, STATION3_STATE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The state itself; the flag word and the action stay 0. */
	tlv[STATION3_STATE_VALUE] = info->state;

	/* A VHT access point gets its width and stream count as the mode. */
	if (info->has_caps != 0U && (info->caps.phy_modes & MT792X_PHY_VHT) != 0U)
		tlv[STATION3_STATE_VHT_MODE] = (uint8_t)(info->caps.width_code |
							 (info->caps.nss << VHT_MODE_STREAMS_SHIFT));

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 station MLD tag-length-value: a one-link binding. */
static int
sta3_mld_add(
	struct payload *payload,
	const struct mt792x_sta_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION3_TAG_MLD, STATION3_MLD_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The peer's address, with the table index as primary and own id. */
	address_copy(tlv + STATION3_MLD_ADDRESS, info->address);
	mt792x_le16_store(tlv + STATION3_MLD_PRIMARY, info->wcid);
	mt792x_le16_store(tlv + STATION3_MLD_SECONDARY, 0U);
	mt792x_le16_store(tlv + STATION3_MLD_STATION, info->wcid);

	/* One link: the table index and the BSS it belongs to. */
	tlv[STATION3_MLD_LINK_COUNT] = 1U;
	mt792x_le16_store(tlv + STATION3_MLD_LINK, info->wcid);
	tlv[STATION3_MLD_LINK + STATION3_MLD_LINK_BSS] = info->bss_index;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 HDR_TRANS tag-length-value: to-DS, receive translation off. */
static int
sta3_hdr_trans_add(
	struct payload *payload)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION3_TAG_HDR_TRANS, STATION3_HDR_TRANS_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Frames travel to the DS and the firmware keeps the 802.11 header. */
	tlv[STATION3_HDR_TRANS_TO_DS] = 1U;
	tlv[STATION3_HDR_TRANS_NO_RX] = 1U;

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 removal of a station record: REMOVE, then MLD_OFF. */
static int
sta3_remove_add(
	struct payload *payload)
{
	uint8_t *tlv;

	/* Reserves REMOVE; its action 0 is the plain removal. */
	tlv = station_tlv_add(payload, STATION3_TAG_REMOVE, STATION3_REMOVE_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Reserves MLD_OFF, which is a tag-length-value header alone. */
	tlv = station_tlv_add(payload, STATION3_TAG_MLD_OFF, TLV_HEADER_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* Succeeded: both tag-length-values are written. */
	return 0;
}

/*
 * Writes the connac3 KEY_V3 tag-length-value.
 *
 * Every field but the key itself is written whether the key is installed or
 * removed; a removal leaves the cipher, key index, length and bytes 0.
 */
static int
sta3_key_add(
	struct payload *payload,
	const struct mt792x_key_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION3_TAG_KEY, STATION3_KEY_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The access point's key is the pairwise one; the group record's the group key. */
	tlv[STATION3_KEY_ADD] = 0U;
	if (info->add != 0U)
		tlv[STATION3_KEY_ADD] = 1U;

	tlv[STATION3_KEY_TX] = 1U;
	tlv[STATION3_KEY_TYPE] = 1U;
	if (info->wcid == MT792X_WCID_GROUP) {
		tlv[STATION3_KEY_TX] = 0U;
		tlv[STATION3_KEY_TYPE] = 0U;
	}

	/* The peer, the BSS, the table index and management frame protection. */
	address_copy(tlv + STATION3_KEY_PEER, info->peer_address);
	tlv[STATION3_KEY_BSS] = info->bss_index;
	tlv[STATION3_KEY_WCID] = (uint8_t)info->wcid;
	tlv[STATION3_KEY_MGMT_PROTECT] = 1U;

	/* An installed key names its cipher, index and the 16 key bytes. */
	if (info->add != 0U) {
		tlv[STATION3_KEY_CIPHER] = STATION3_KEY_CIPHER_CCMP;
		tlv[STATION3_KEY_INDEX] = info->key_index;
		tlv[STATION3_KEY_LENGTH] = KEY_BYTES;
		kern_memcpy(tlv + STATION3_KEY_BYTES_AT, info->key, KEY_BYTES);
	}

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/* Writes the connac3 block-ack tag-length-value. */
static int
sta3_ba_add(
	struct payload *payload,
	const struct mt792x_ba_info *info)
{
	uint8_t *tlv;

	/* Reserves the tag-length-value. */
	tlv = station_tlv_add(payload, STATION_TAG_BA, STATION3_BA_BYTES);
	if (tlv == NULL)
		return EINVAL;

	/* The TID and which side of the session the host is. */
	tlv[STATION3_BA_TID] = info->tid;
	tlv[STATION3_BA_TYPE] = BA_TYPE_RECIPIENT;
	if (info->originator != 0U)
		tlv[STATION3_BA_TYPE] = BA_TYPE_ORIGINATOR;

	/* The TID's own enable bit; a stop keeps the start and window given. */
	tlv[STATION3_BA_ENABLE] = 0U;
	if (info->enable != 0U)
		tlv[STATION3_BA_ENABLE] = (uint8_t)(1U << info->tid);

	mt792x_le16_store(tlv + STATION3_BA_SEQUENCE, info->start_sequence);
	mt792x_le16_store(tlv + STATION3_BA_WINDOW, info->window);

	/* Succeeded: the tag-length-value is written. */
	return 0;
}

/*
 * Writes the connac3 EDCA command after its request header: one
 * tag-length-value per access category in the queue order voice, video, best
 * effort, background, each carrying the exponents as they are.
 */
static int
edca3_compose(
	struct payload *payload,
	const struct mt792x_edca_info *info)
{
	/* The link's category of each queue number. */
	static const uint8_t source_of_queue[EDCA_RECORD_COUNT] = {
		WLAN_LINK_AC_VO, WLAN_LINK_AC_VI, WLAN_LINK_AC_BE, WLAN_LINK_AC_BK
	};
	const struct wlan_link_edca *category;
	uint8_t *tlv;
	size_t queue;

	/* Writes the request header: the BSS index and 3 bytes of which two count. */
	reserve(payload, BSS_REQUEST_BYTES);
	payload->bytes[0] = info->bss_index;

	/* Writes one tag-length-value per queue. */
	for (queue = 0U;
	     queue < EDCA_RECORD_COUNT;
	     queue++) {
		category = &info->ac[source_of_queue[queue]];
		tlv = counted_tlv_add(payload, EDCA3_TAG, EDCA3_BYTES);
		if (tlv == NULL)
			return EINVAL;

		tlv[EDCA3_QUEUE] = (uint8_t)queue;
		tlv[EDCA3_SET] = EDCA3_SET_ALL;
		tlv[EDCA3_CW_MIN] = category->ecw_min;
		tlv[EDCA3_CW_MAX] = category->ecw_max;
		mt792x_le16_store(tlv + EDCA3_TXOP, category->txop_32us);
		tlv[EDCA3_AIFS] = category->aifsn;
	}

	/* Succeeded: the four categories are written. */
	return 0;
}

/* Checks the EDCA description against the firmware's ranges. */
static int
edca_info_check(
	const struct mt792x_edca_info *info)
{
	size_t i;

	/* Each category's exponents and AIFS number are in range. */
	for (i = 0U;
	     i < WLAN_LINK_AC_COUNT;
	     i++) {
		if (info->ac[i].ecw_min > ECW_MAX)
			return EINVAL;
		if (info->ac[i].ecw_max > ECW_MAX)
			return EINVAL;
		if (info->ac[i].aifsn > AIFSN_MAX)
			return EINVAL;
	}

	/* Succeeded: the description is in range. */
	return 0;
}

/*
 * Tells whether a block-ack session of the generation needs the wireless
 * table step before the block-ack record.
 *
 * Connac2 sets the session up with two commands, the table entry first; the
 * connac3 firmware takes the block-ack record alone.  Any other value is
 * not a generation of this driver and needs nothing.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_sta_ba sends the table entry command and
 * then the block-ack command) and mt7925/mcu.c (mt7925_mcu_sta_ba sends the
 * block-ack record alone).
 */
int
drv_mt792x_cmd_sta_ba_needs_wtbl(
	enum mt792x_gen gen)
{
	/* Connac2 needs the table step. */
	if (gen == MT792X_GEN_CONNAC2)
		return 1;

	/* Connac3 and anything else go without it. */
	return 0;
}
