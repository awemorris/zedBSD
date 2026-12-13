/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The high-throughput element codec and link negotiation of the station.
 *
 * Building: the association request carries HT Capabilities, VHT
 * Capabilities, HE Capabilities and WMM Information, in that order, after
 * the elements the WPA2 codec already writes.  Each is sent only when the
 * radio supports the amendment on the band and the chosen BSS announced it,
 * and none is sent to a BSS without WMM, because an HT station is a QoS
 * station.  A radio that describes nothing gets no element at all, so its
 * association request stays byte for byte what it was.
 *
 * Parsing: the access point's elements are found once in the frame body and
 * then parsed one by one.  An element of the wrong length is treated as
 * absent rather than refused, so a malformed amendment costs only that
 * amendment and the association goes on with what remains.
 *
 * Negotiation: the link takes the highest amendment both ends support
 * (HE, then VHT on 5 GHz, then HT, else legacy), the narrowest width either
 * end allows (2.4 GHz is kept at 20 MHz so the 20/40 MHz coexistence rules
 * never apply), the transmit MCS both ends support, and the access point's
 * aggregation limits and EDCA parameters.  Regulatory limits are the
 * driver's to apply afterwards.
 *
 * Every multi-byte field of an element is little endian, and every read of
 * an element checks the element's length first: the bytes of an access
 * point are never trusted.
 */

#include "kern/net/wifi/wlan-ht.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/*
 * The general format of an element: one byte of identifier, one byte of
 * length, then the body.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Elements" (the element
 * format; section number unverified).
 */
#define HT_ELEMENT_ID_OFFSET 0U
#define HT_ELEMENT_LENGTH_OFFSET 1U
#define HT_ELEMENT_HEADER_LENGTH 2U

/*
 * The kinds of element the collector looks for, one bit each in its
 * bookkeeping of which kinds it has already decided.
 */
#define HT_KIND_RATES 0U
#define HT_KIND_EXTENDED_RATES 1U
#define HT_KIND_HT_CAPABILITIES 2U
#define HT_KIND_HT_OPERATION 3U
#define HT_KIND_VHT_CAPABILITIES 4U
#define HT_KIND_VHT_OPERATION 5U
#define HT_KIND_HE_CAPABILITIES 6U
#define HT_KIND_HE_OPERATION 7U
#define HT_KIND_WMM_PARAMETER 8U
#define HT_KIND_NONE 9U

/*
 * The layout of the HT Capabilities element body (26 bytes).
 *
 * Bytes 0-1 are the HT Capabilities Information, 2 the A-MPDU Parameters,
 * 3-18 the Supported MCS Set (3-12 the receive MCS bitmask, 13-14 the
 * highest supported data rate with its 10 bits, 15 the transmit MCS
 * parameters, 16-18 reserved), 19-20 the HT Extended Capabilities, 21-24
 * the Transmit Beamforming Capabilities and 25 the ASEL Capabilities.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "HT Capabilities element"
 * (section number unverified); Linux 7.2 include/linux/ieee80211-ht.h
 * (struct ieee80211_ht_cap and struct ieee80211_ht_mcs_info) and FreeBSD
 * 15.0 sys/net80211/ieee80211.h (struct ieee80211_ie_htcap) give the same
 * positions.
 */
#define HT_CAP_INFO_OFFSET 0U
#define HT_CAP_AMPDU_OFFSET 2U
#define HT_CAP_MCS_BITMASK_OFFSET 3U
#define HT_CAP_MCS_BITMASK_LENGTH 10U
#define HT_CAP_MCS_HIGHEST_OFFSET 13U
#define HT_CAP_MCS_TX_OFFSET 15U
#define HT_CAP_HIGHEST_MASK 0x03ffU

/*
 * The bits of the HT Capabilities Information and the A-MPDU Parameters
 * that the negotiation reads.
 *
 * Bit 0 is LDPC coding, bit 1 the 20/40 MHz channel width, bits 5 and 6 the
 * short guard interval at 20 and 40 MHz, bit 7 transmit STBC, bits 8-9 the
 * number of receive STBC streams and bit 11 the maximum A-MSDU length
 * (0: 3839 bytes, 1: 7935 bytes).  In the A-MPDU Parameters bits 0-1 are
 * the exponent of the maximum A-MPDU length and bits 2-4 the minimum MPDU
 * start spacing.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "HT Capabilities element"
 * (HT Capabilities Information field and A-MPDU Parameters field; section
 * number unverified); Linux 7.2 include/linux/ieee80211-ht.h
 * (IEEE80211_HT_CAP_* and IEEE80211_HT_AMPDU_PARM_*) and FreeBSD 15.0
 * sys/net80211/ieee80211.h (IEEE80211_HTCAP_*) give the same bits.
 */
#define HT_CAP_INFO_LDPC 0x0001U
#define HT_CAP_INFO_WIDTH_40 0x0002U
#define HT_CAP_INFO_SGI_20 0x0020U
#define HT_CAP_INFO_SGI_40 0x0040U
#define HT_CAP_INFO_TX_STBC 0x0080U
#define HT_CAP_INFO_RX_STBC_MASK 0x0300U
#define HT_CAP_INFO_RX_STBC_SHIFT 8U
#define HT_CAP_INFO_MAX_AMSDU 0x0800U
#define HT_CAP_AMPDU_EXPONENT_MASK 0x03U
#define HT_CAP_AMPDU_DENSITY_SHIFT 2U
#define HT_CAP_AMPDU_DENSITY_MASK 0x07U

/*
 * The largest A-MSDU an HT station accepts, by the Maximum A-MSDU Length
 * bit.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "HT Capabilities element"
 * (Maximum A-MSDU Length subfield; section number unverified).
 */
#define HT_MPDU_LENGTH_AMSDU_SMALL 3839U
#define HT_MPDU_LENGTH_AMSDU_LARGE 7935U

/*
 * The layout of the HT Operation element body (22 bytes) as far as the link
 * needs it.
 *
 * Byte 0 is the primary channel.  In byte 1 bits 0-1 are the secondary
 * channel offset (0 none, 1 above, 3 below) and bit 2 the STA channel
 * width.  Bits 0-1 of byte 2 are the HT Protection.  The rest are the
 * remaining operation information and the Basic MCS Set.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "HT Operation element"
 * (section number unverified); Linux 7.2 include/linux/ieee80211-ht.h
 * (struct ieee80211_ht_operation, IEEE80211_HT_PARAM_*,
 * IEEE80211_HT_OP_MODE_PROTECTION) and FreeBSD 15.0
 * sys/net80211/ieee80211.h (struct ieee80211_ie_htinfo) give the same
 * positions.
 */
#define HT_OP_PRIMARY_OFFSET 0U
#define HT_OP_INFO_OFFSET 1U
#define HT_OP_MODE_OFFSET 2U
#define HT_OP_SECONDARY_MASK 0x03U
#define HT_OP_SECONDARY_NONE 0U
#define HT_OP_SECONDARY_ABOVE 1U
#define HT_OP_SECONDARY_RESERVED 2U
#define HT_OP_SECONDARY_BELOW 3U
#define HT_OP_WIDTH_ANY 0x04U
#define HT_OP_PROTECTION_MASK 0x03U

/*
 * The layout of the VHT Capabilities element body (12 bytes).
 *
 * Bytes 0-3 are the VHT Capabilities Information, 4-5 the receive VHT-MCS
 * map, 6-7 the receive highest supported long GI data rate (13 bits), 8-9
 * the transmit VHT-MCS map and 10-11 the transmit highest rate (13 bits).
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Capabilities
 * element" (section number unverified); Linux 7.2
 * include/linux/ieee80211-vht.h (struct ieee80211_vht_cap and
 * struct ieee80211_vht_mcs_info) gives the same positions.
 */
#define VHT_CAP_INFO_OFFSET 0U
#define VHT_CAP_RX_MAP_OFFSET 4U
#define VHT_CAP_RX_HIGHEST_OFFSET 6U
#define VHT_CAP_TX_MAP_OFFSET 8U
#define VHT_CAP_TX_HIGHEST_OFFSET 10U
#define VHT_CAP_HIGHEST_MASK 0x1fffU

/*
 * The bits of the VHT Capabilities Information that the negotiation reads.
 *
 * Bits 0-1 are the maximum MPDU length code (0: 3895, 1: 7991, 2: 11454,
 * 3 reserved), bits 2-3 the supported channel width set (0: 80 MHz only,
 * 1: 160 MHz, 2: 160 and 80+80 MHz), bit 4 receive LDPC, bits 5 and 6 the
 * short guard interval at 80 and 160 MHz, bit 7 transmit STBC, bits 8-10
 * the number of receive STBC streams and bits 23-25 the exponent of the
 * maximum A-MPDU length.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Capabilities
 * element" (VHT Capabilities Information field; section number unverified);
 * Linux 7.2 include/linux/ieee80211-vht.h (IEEE80211_VHT_CAP_*) and
 * FreeBSD 15.0 sys/net80211/ieee80211.h (IEEE80211_VHTCAP_*) give the same
 * bits.
 */
#define VHT_CAP_INFO_MPDU_MASK 0x00000003UL
#define VHT_CAP_INFO_WIDTH_SHIFT 2U
#define VHT_CAP_INFO_WIDTH_MASK 0x3U
#define VHT_CAP_INFO_LDPC 0x00000010UL
#define VHT_CAP_INFO_SGI_80 0x00000020UL
#define VHT_CAP_INFO_SGI_160 0x00000040UL
#define VHT_CAP_INFO_TX_STBC 0x00000080UL
#define VHT_CAP_INFO_RX_STBC_MASK 0x00000700UL
#define VHT_CAP_INFO_RX_STBC_SHIFT 8U
#define VHT_CAP_INFO_EXPONENT_SHIFT 23U
#define VHT_CAP_INFO_EXPONENT_MASK 0x7U

/*
 * The maximum MPDU length a VHT station accepts, by the code in bits 0-1 of
 * the VHT Capabilities Information.  The reserved code 3 is read as the
 * smallest length.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Capabilities
 * element" (Maximum MPDU Length subfield; section number unverified).
 */
#define VHT_MPDU_LENGTH_SMALL 3895U
#define VHT_MPDU_LENGTH_MEDIUM 7991U
#define VHT_MPDU_LENGTH_LARGE 11454U

/*
 * The layout of the VHT Operation element body (5 bytes).
 *
 * Byte 0 is the channel width (0: 20 or 40 MHz, 1: 80, 160 or 80+80 MHz by
 * the two centre segments, 2: 160 MHz and 3: 80+80 MHz in the older form),
 * 1 the centre channel of segment 0, 2 that of segment 1 and 3-4 the Basic
 * VHT-MCS And NSS Set.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Operation element"
 * (section number unverified); Linux 7.2 include/linux/ieee80211-vht.h
 * (struct ieee80211_vht_operation) gives the same positions.
 */
#define VHT_OP_WIDTH_OFFSET 0U
#define VHT_OP_SEGMENT_0_OFFSET 1U
#define VHT_OP_SEGMENT_1_OFFSET 2U
#define VHT_OP_MAP_OFFSET 3U
#define VHT_OP_WIDTH_80 1U
#define VHT_OP_WIDTH_160_OLD 2U
#define VHT_OP_WIDTH_80_80_OLD 3U

/*
 * How far apart the two centre segments of a VHT Operation element are for
 * a 160 MHz channel: 8 channel numbers (40 MHz).  Two segments further apart
 * (16 or more) are an 80+80 MHz channel, which the link uses as 80 MHz.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Operation element"
 * (Channel Center Frequency Segment 0 and 1 subfields; section number
 * unverified).
 */
#define VHT_OP_SEGMENT_GAP_160 8U

/*
 * How far the centre of an 80 MHz half of a 160 MHz channel lies from the
 * centre of the whole channel, in channel numbers (one channel number is
 * 5 MHz).
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Channel numbering"
 * (section number unverified).
 */
#define VHT_SEGMENT_HALF_OFFSET 8U

/*
 * The layout of the HE Capabilities element body.
 *
 * Byte 0 is the extension identifier, 1-6 the HE MAC Capabilities
 * Information, 7-17 the HE PHY Capabilities Information and 18-21 the
 * HE-MCS maps for channels up to 80 MHz (receive then transmit, 16 bits
 * each).  A second pair of maps for 160 MHz and a third for 80+80 MHz
 * follow, each present only when the PHY capabilities announce it.  PPE
 * Thresholds may follow the maps.
 *
 * Values referenced: IEEE Std 802.11ax-2021, clause "HE Capabilities
 * element" (section number unverified); Linux 7.2
 * include/linux/ieee80211-he.h (struct ieee80211_he_cap_elem) gives the
 * same positions.
 */
#define HE_CAP_EXTENSION_OFFSET 0U
#define HE_CAP_MAC_OFFSET 1U
#define HE_CAP_MAC_LENGTH 6U
#define HE_CAP_PHY_OFFSET 7U
#define HE_CAP_PHY_LENGTH 11U
#define HE_CAP_MAPS_OFFSET 18U
#define HE_CAP_MAP_PAIR_LENGTH 4U

/*
 * The PHY capability bits that decide which HE-MCS maps follow and whether
 * PPE Thresholds do.
 *
 * Bit 3 of PHY byte 0 says 160 MHz is supported in the 5 GHz band, bit 4 that
 * 160 MHz or 80+80 MHz is supported there.  Bit 7 of PHY byte 6 says PPE
 * Thresholds are present.
 *
 * Values referenced: IEEE Std 802.11ax-2021, clause "HE Capabilities
 * element" (HE PHY Capabilities Information field; section number
 * unverified); Linux 7.2 include/linux/ieee80211-he.h
 * (IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G,
 * IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G,
 * IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT) gives the same bits.
 */
#define HE_PHY_0_WIDTH_160 0x08U
#define HE_PHY_0_WIDTH_80_80 0x10U
#define HE_PHY_6_PPE_THRESHOLDS 0x80U

/*
 * The layout of the HE Operation element body as far as the link needs it.
 *
 * Byte 0 is the extension identifier, 1-3 the HE Operation Parameters (24
 * bits), 4 the BSS Color Information (bits 0-5 the colour, bit 7 the
 * disabled flag) and 5-6 the Basic HE-MCS And NSS Set.  Optional fields
 * follow in this order, each present when its bit of the parameters is
 * set: the VHT Operation Information (bit 14, 3 bytes), the Max Co-Hosted
 * BSSID Indicator (bit 15, 1 byte) and the 6 GHz Operation Information
 * (bit 17, 5 bytes).
 *
 * Values referenced: IEEE Std 802.11ax-2021, clause "HE Operation element"
 * (section number unverified); Linux 7.2 include/linux/ieee80211-he.h
 * (struct ieee80211_he_operation, IEEE80211_HE_OPERATION_*) gives the same
 * positions and bits.
 */
#define HE_OP_EXTENSION_OFFSET 0U
#define HE_OP_PARAMETERS_OFFSET 1U
#define HE_OP_COLOR_OFFSET 4U
#define HE_OP_MAP_OFFSET 5U
#define HE_OP_FIXED_LENGTH 7U
#define HE_OP_PARAMETERS_VHT_INFO 0x00004000UL
#define HE_OP_PARAMETERS_CO_HOSTED 0x00008000UL
#define HE_OP_PARAMETERS_6GHZ_INFO 0x00020000UL
#define HE_OP_VHT_INFO_LENGTH 3U
#define HE_OP_CO_HOSTED_LENGTH 1U
#define HE_OP_6GHZ_INFO_LENGTH 5U
#define HE_OP_COLOR_MASK 0x3fU
#define HE_OP_COLOR_DISABLED 0x80U

/*
 * The layout of the WMM Information and WMM Parameter element bodies.
 *
 * Bytes 0-2 are the Wi-Fi Alliance OUI, 3 the OUI type, 4 the subtype, 5 the
 * version and 6 the QoS Info.  The Parameter element continues with a
 * reserved byte at 7 and four access category records of 4 bytes from 8:
 * the ACI and AIFSN byte (bits 0-3 AIFSN, bit 4 ACM, bits 5-6 ACI), the
 * ECW byte (bits 0-3 ECWmin, bits 4-7 ECWmax) and the TXOP limit (16 bits,
 * units of 32 microseconds).
 *
 * Values referenced: Wi-Fi Alliance, WMM (Wi-Fi Multimedia) Technical
 * Specification (the WMM Information Element and the WMM Parameter
 * Element); FreeBSD 15.0 sys/net80211/ieee80211.h (struct
 * ieee80211_wme_param, WME_PARAM_*) gives the same positions.
 */
#define WMM_OUI_OFFSET 0U
#define WMM_TYPE_OFFSET 3U
#define WMM_SUBTYPE_OFFSET 4U
#define WMM_VERSION_OFFSET 5U
#define WMM_QOS_INFO_OFFSET 6U
#define WMM_RECORDS_OFFSET 8U
#define WMM_RECORD_LENGTH 4U
#define WMM_RECORD_COUNT 4U
#define WMM_RECORD_ACI_SHIFT 5U
#define WMM_RECORD_ACI_MASK 0x03U
#define WMM_RECORD_AIFSN_MASK 0x0fU
#define WMM_RECORD_ECW_MASK 0x0fU
#define WMM_RECORD_ECW_MAX_SHIFT 4U
#define WMM_RECORD_TXOP_OFFSET 2U
#define WMM_PREFIX_LENGTH 6U

/*
 * The meaning of a code in the two-bit-per-stream VHT-MCS and HE-MCS maps:
 * 3 says the stream is not supported, and a smaller code supports a higher
 * MCS.  Eight streams fit in a 16-bit map.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "VHT Capabilities
 * element" (Rx VHT-MCS Map and Tx VHT-MCS Map subfields); IEEE Std
 * 802.11ax-2021, clause "HE Capabilities element" (HE-MCS Map subfield);
 * section numbers unverified.
 */
#define MCS_MAP_NONE 3U
#define MCS_MAP_STREAMS 8U
#define MCS_MAP_ALL_NONE 0xffffU

/*
 * The number of legacy rates the link's rate set holds, and the number of
 * streams the HT MCS bitmask bytes of a link carry.
 */
#define LEGACY_RATE_COUNT 12U
#define HT_MCS_STREAMS 2U

/*
 * The legacy rates the 5 GHz band does not use: the four CCK rates are the
 * first four bits of the link's rate set.
 */
#define LEGACY_RATES_CCK 0x000fU

/*
 * The channel widths in megahertz, as the negotiation computes them before
 * it turns them into a width code.
 */
#define WIDTH_MHZ_20 20U
#define WIDTH_MHZ_40 40U
#define WIDTH_MHZ_80 80U
#define WIDTH_MHZ_160 160U

/*
 * The channel switch announcements.
 *
 * Element 37 (Channel Switch Announcement) has a 3-byte body: the Channel
 * Switch Mode, the New Channel Number and the Channel Switch Count.
 * Element 60 (Extended Channel Switch Announcement) has a 4-byte body: the
 * mode, the New Operating Class, the New Channel Number and the count.  The
 * Spectrum Management action frame (category 0, action 4) carries element 37
 * after its two-byte action header, and the Public action frame (category 4,
 * action 4) carries the four bytes of the extended announcement without an
 * element header.  Both follow the 24-byte management header.
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "Channel Switch
 * Announcement element", "Extended Channel Switch Announcement element",
 * "Channel Switch Announcement frame format" and "Extended Channel Switch
 * Announcement frame format" (section numbers unverified); Linux 7.2
 * include/linux/ieee80211.h (WLAN_EID_CHANNEL_SWITCH,
 * WLAN_EID_EXT_CHANSWITCH_ANN, WLAN_CATEGORY_SPECTRUM_MGMT,
 * WLAN_CATEGORY_PUBLIC, WLAN_ACTION_SPCT_CHL_SWITCH,
 * WLAN_PUB_ACTION_EXT_CHANSW_ANN, struct ieee80211_channel_sw_ie and
 * struct ieee80211_ext_chansw_ie) gives the same values.
 */
#define CSA_ELEMENT_ID 37U
#define CSA_ELEMENT_LENGTH 3U
#define CSA_MODE_OFFSET 0U
#define CSA_CHANNEL_OFFSET 1U
#define CSA_COUNT_OFFSET 2U
#define ECSA_ELEMENT_ID 60U
#define ECSA_ELEMENT_LENGTH 4U
#define ECSA_MODE_OFFSET 0U
#define ECSA_CLASS_OFFSET 1U
#define ECSA_CHANNEL_OFFSET 2U
#define ECSA_COUNT_OFFSET 3U
#define ACTION_HEADER_LENGTH 24U
#define ACTION_CATEGORY_OFFSET 24U
#define ACTION_CODE_OFFSET 25U
#define ACTION_BODY_OFFSET 26U
#define ACTION_CATEGORY_SPECTRUM 0U
#define ACTION_CATEGORY_PUBLIC 4U
#define ACTION_CATEGORY_HT 7U
#define ACTION_CATEGORY_VHT 21U
#define ACTION_SPECTRUM_CHANNEL_SWITCH 4U
#define ACTION_PUBLIC_EXTENDED_CHANNEL_SWITCH 4U
#define ACTION_HT_NOTIFY_CHANNEL_WIDTH 0U
#define ACTION_VHT_OPERATING_MODE 2U

/*
 * The Notify Channel Width action: one byte, 0 for a station that receives
 * 20 MHz only and 1 for any width.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Notify Channel Width
 * frame format" (section number unverified); Linux 7.2
 * include/linux/ieee80211-ht.h (WLAN_HT_ACTION_NOTIFY_CHANWIDTH) and
 * net/mac80211/rx.c (the accepted values 0 and 1).
 */
#define NOTIFY_WIDTH_20_ONLY 0U
#define NOTIFY_WIDTH_ANY 1U

/*
 * The Operating Mode field of an Operating Mode Notification: bits 0-1 the
 * channel width (0 20 MHz, 1 40 MHz, 2 80 MHz, 3 160 or 80+80 MHz), bit 2 the
 * 160/80+80 MHz indicator that makes width 2 mean 160 MHz, bits 4-6 the
 * receive stream count minus one and bit 7 the receive stream type (set
 * when the count is for beamformed streams only).
 *
 * Values referenced: IEEE Std 802.11-2020, clauses "Operating Mode
 * Notification frame format" and "Operating Mode field" (section numbers
 * unverified); Linux 7.2 include/linux/ieee80211-vht.h
 * (WLAN_VHT_ACTION_OPMODE_NOTIF, IEEE80211_OPMODE_NOTIF_*) gives the same
 * positions.
 */
#define OPMODE_WIDTH_MASK 0x03U
#define OPMODE_WIDTH_80 2U
#define OPMODE_WIDTH_160 3U
#define OPMODE_BW_160_INDICATOR 0x04U
#define OPMODE_RX_NSS_MASK 0x70U
#define OPMODE_RX_NSS_SHIFT 4U
#define OPMODE_RX_NSS_TYPE_BF 0x80U

/*
 * The elements of the access point that one negotiation parsed.
 *
 * One instance lives for one call of wlan_ht_link_negotiate().  have_ht,
 * have_vht and have_he say that the pair of elements of that amendment was
 * present and parsed, and that the radio's band supports the amendment;
 * a field of an amendment whose flag is clear holds nothing meaningful.
 */
struct ht_negotiation {
	struct wlan_ht_peer_ht ht;
	struct wlan_ht_operation ht_operation;
	struct wlan_ht_peer_vht vht;
	struct wlan_ht_vht_operation vht_operation;
	struct wlan_ht_peer_he he;
	struct wlan_ht_he_operation he_operation;
	unsigned have_ht;
	unsigned have_vht;
	unsigned have_he;
};

/*
 * The legacy rate codes the link's legacy_rates set holds, in the bit order
 * of that set: a rate code is the rate in units of 500 kbit/s, and bit n of
 * the set stands for the rate at index n (1, 2, 5.5, 11, 6, 9, 12, 18, 24,
 * 36, 48 and 54 Mbit/s).  The table is read only and lives for the whole
 * run.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Supported Rates and BSS
 * Membership Selectors element" (rate encoding in units of 500 kbit/s;
 * section number unverified).
 */
static const uint8_t ht_legacy_rate_codes[LEGACY_RATE_COUNT] = {
	2U, 4U, 11U, 22U, 12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U
};

static uint16_t ht_get_le16(const uint8_t *bytes);
static uint32_t ht_get_le32(const uint8_t *bytes);
static void ht_put_le16(uint8_t *bytes, uint16_t value);
static void ht_put_le32(uint8_t *bytes, uint32_t value);
static unsigned ht_element_kind(unsigned id, const uint8_t *payload, unsigned length);
static unsigned ht_kind_length_valid(unsigned kind, unsigned length);
static struct wlan_ht_element *ht_kind_slot(struct wlan_ht_elements *elements, unsigned kind);
static int ht_element_check(const struct wlan_ht_element *element, const void *output, unsigned length, unsigned exact);
static unsigned ht_he_map_pairs(const uint8_t *phy);
static int ht_wmm_prefix_check(const uint8_t *body, unsigned subtype);
static uint16_t ht_legacy_rates_from(const struct wlan_ht_element *element);
static uint16_t ht_mcs_map_intersect(uint16_t ours, uint16_t theirs);
static unsigned ht_mcs_map_streams(uint16_t map);
static unsigned ht_link_uses_vht(const struct ht_negotiation *peers, unsigned mode);
static void ht_peers_parse(const struct wlan_radio_band_capabilities *caps, unsigned band, const struct wlan_ht_elements *access_point, struct ht_negotiation *peers);
static void ht_peers_parse_vht(const struct wlan_radio_band_capabilities *caps, unsigned band, const struct wlan_ht_elements *access_point, struct ht_negotiation *peers);
static void ht_peers_parse_he(const struct wlan_radio_band_capabilities *caps, const struct wlan_ht_elements *access_point, struct ht_negotiation *peers);
static void ht_link_legacy_fill(unsigned band, const struct wlan_ht_elements *access_point, uint8_t channel, struct wlan_link_capabilities *link);
static int ht_link_qos_fill(const struct wlan_radio_capabilities *radio, const struct wlan_ht_elements *access_point, struct wlan_link_capabilities *link);
static void ht_link_amendment_fill(const struct wlan_radio_band_capabilities *caps, unsigned band, const struct ht_negotiation *peers, unsigned mode, uint8_t channel, struct wlan_link_capabilities *link);
static unsigned ht_width_radio_limit(const struct wlan_radio_band_capabilities *caps, unsigned use_vht);
static unsigned ht_width_peer_limit(const struct ht_negotiation *peers, unsigned use_vht, unsigned *old_form);
static unsigned ht_width_center(const struct ht_negotiation *peers, uint8_t channel, unsigned width, unsigned old_form);
static unsigned ht_width_narrower(unsigned width);
static uint8_t ht_width_code(unsigned width);
static void ht_link_width_fill(const struct wlan_radio_band_capabilities *caps, unsigned band, const struct ht_negotiation *peers, unsigned mode, uint8_t channel, struct wlan_link_capabilities *link);
static void ht_link_coding_fill(const struct wlan_radio_band_capabilities *caps, const struct ht_negotiation *peers, unsigned mode, struct wlan_link_capabilities *link);
static void ht_link_ht_coding_fill(const struct wlan_radio_band_capabilities *caps, const struct ht_negotiation *peers, struct wlan_link_capabilities *link);
static void ht_link_vht_coding_fill(const struct wlan_radio_band_capabilities *caps, const struct ht_negotiation *peers, struct wlan_link_capabilities *link);
static void ht_link_mcs_fill(const struct wlan_radio_band_capabilities *caps, const struct ht_negotiation *peers, unsigned mode, struct wlan_link_capabilities *link);
static void ht_link_aggregation_fill(const struct ht_negotiation *peers, unsigned mode, struct wlan_link_capabilities *link);
static unsigned ht_width_mhz(uint8_t width_code);

/*
 * Finds the high-throughput elements of a frame body.
 *
 * body is the element list after the frame's fixed fields.  A truncated
 * element ends the walk; the elements found before it are kept.  The first
 * element of each kind decides: if its length is wrong the kind stays
 * absent, and a later element of the same kind is not looked at.  An empty
 * list (a NULL body of length 0) finds nothing and succeeds; a NULL body
 * with a length, or a NULL output, is refused with EINVAL.  On EINVAL the
 * output is not written.
 */
int
wlan_ht_elements_collect(
	const uint8_t *body,
	size_t length,
	struct wlan_ht_elements *elements)
{
	size_t offset;
	size_t element_length;
	unsigned id;
	unsigned kind;
	unsigned seen;
	unsigned bit;
	unsigned valid;
	const uint8_t *payload;
	struct wlan_ht_element *slot;

	/* Refuses a missing output and a missing body that claims bytes. */
	if (elements == NULL)
		return EINVAL;
	if (body == NULL && length != 0U)
		return EINVAL;

	/* Starts with every element absent. */
	kern_memset(elements, 0, sizeof(*elements));

	/* Walks the elements from the front, deciding each kind once. */
	seen = 0U;
	offset = 0U;
	while (length - offset >= HT_ELEMENT_HEADER_LENGTH) {
		id = body[offset + HT_ELEMENT_ID_OFFSET];
		element_length = body[offset + HT_ELEMENT_LENGTH_OFFSET];

		/* Stops at an element that runs past the end of the body. */
		if (element_length > length - offset - HT_ELEMENT_HEADER_LENGTH)
			break;

		/* Finds out which kind of element this is, if any we use. */
		payload = body + offset + HT_ELEMENT_HEADER_LENGTH;
		kind = ht_element_kind(id, payload, (unsigned)element_length);

		/* Decides the kind from this element, unless it was decided before. */
		if (kind != HT_KIND_NONE) {
			bit = 1U << kind;
			if ((seen & bit) == 0U) {
				seen |= bit;

				/* Keeps the element only when its length fits its kind. */
				valid = ht_kind_length_valid(kind, (unsigned)element_length);
				if (valid != 0U) {
					slot = ht_kind_slot(elements, kind);
					slot->body = payload;
					slot->length = (uint8_t)element_length;
					slot->present = 1U;
				}
			}
		}

		/* Moves on to the next element. */
		offset += HT_ELEMENT_HEADER_LENGTH + element_length;
	}

	/* Succeeded: the elements found before the end or a truncation. */
	return 0;
}

/*
 * Builds the HT Capabilities element of one band.
 *
 * Writes the whole element, header included, and reports EMSGSIZE when the
 * output is too small and EINVAL when the band has no HT or describes a
 * highest data rate that does not fit its 10 bits.  Nothing is written, and
 * the length is left alone, unless the call succeeds.
 */
int
wlan_ht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	size_t needed;
	unsigned index;

	/* Refuses missing arguments. */
	if (band == NULL || output == NULL || length == NULL)
		return EINVAL;

	/* Refuses a band that does not support HT. */
	if ((band->flags & WLAN_BAND_CAP_HT) == 0U)
		return EINVAL;

	/* Refuses a highest data rate wider than its 10-bit field. */
	if ((band->ht_rx_highest_mbps & ~HT_CAP_HIGHEST_MASK) != 0U)
		return EINVAL;

	/* Refuses an output too small for the whole element, writing nothing. */
	needed = HT_ELEMENT_HEADER_LENGTH + WLAN_HT_HT_CAPABILITIES_LENGTH;
	if (capacity < needed)
		return EMSGSIZE;

	/* Writes the element header and clears the body so reserved fields are zero. */
	output[HT_ELEMENT_ID_OFFSET] = WLAN_HT_ELEMENT_HT_CAPABILITIES;
	output[HT_ELEMENT_LENGTH_OFFSET] = WLAN_HT_HT_CAPABILITIES_LENGTH;
	kern_memset(output + HT_ELEMENT_HEADER_LENGTH, 0, WLAN_HT_HT_CAPABILITIES_LENGTH);

	/* Writes the capabilities the radio states, as they are. */
	ht_put_le16(output + HT_ELEMENT_HEADER_LENGTH + HT_CAP_INFO_OFFSET, band->ht_capability_info);
	output[HT_ELEMENT_HEADER_LENGTH + HT_CAP_AMPDU_OFFSET] = band->ht_ampdu_parameters;

	/* Writes the receive MCS bitmask, the highest rate and the transmit parameters. */
	for (index = 0U; index < HT_CAP_MCS_BITMASK_LENGTH; index++)
		output[HT_ELEMENT_HEADER_LENGTH + HT_CAP_MCS_BITMASK_OFFSET + index] = band->ht_rx_mcs_bitmask[index];
	ht_put_le16(output + HT_ELEMENT_HEADER_LENGTH + HT_CAP_MCS_HIGHEST_OFFSET, band->ht_rx_highest_mbps);
	output[HT_ELEMENT_HEADER_LENGTH + HT_CAP_MCS_TX_OFFSET] = band->ht_tx_mcs_parameters;

	/* Succeeded: the element is 28 bytes long. */
	*length = needed;
	return 0;
}

/*
 * Builds the VHT Capabilities element of one band.
 *
 * Writes the whole element, header included, and reports EMSGSIZE when the
 * output is too small and EINVAL when the band has no VHT.  The highest
 * data rates are written as 0, which says the MCS maps alone decide.
 * Nothing is written, and the length is left alone, unless the call
 * succeeds.
 */
int
wlan_ht_vht_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	size_t needed;

	/* Refuses missing arguments. */
	if (band == NULL || output == NULL || length == NULL)
		return EINVAL;

	/* Refuses a band that does not support VHT. */
	if ((band->flags & WLAN_BAND_CAP_VHT) == 0U)
		return EINVAL;

	/* Refuses an output too small for the whole element, writing nothing. */
	needed = HT_ELEMENT_HEADER_LENGTH + WLAN_HT_VHT_CAPABILITIES_LENGTH;
	if (capacity < needed)
		return EMSGSIZE;

	/* Writes the element header and clears the body so the highest rates are zero. */
	output[HT_ELEMENT_ID_OFFSET] = WLAN_HT_ELEMENT_VHT_CAPABILITIES;
	output[HT_ELEMENT_LENGTH_OFFSET] = WLAN_HT_VHT_CAPABILITIES_LENGTH;
	kern_memset(output + HT_ELEMENT_HEADER_LENGTH, 0, WLAN_HT_VHT_CAPABILITIES_LENGTH);

	/* Writes the capabilities and the MCS maps the radio states, as they are. */
	ht_put_le32(output + HT_ELEMENT_HEADER_LENGTH + VHT_CAP_INFO_OFFSET, band->vht_capability_info);
	ht_put_le16(output + HT_ELEMENT_HEADER_LENGTH + VHT_CAP_RX_MAP_OFFSET, band->vht_rx_mcs_map);
	ht_put_le16(output + HT_ELEMENT_HEADER_LENGTH + VHT_CAP_TX_MAP_OFFSET, band->vht_tx_mcs_map);

	/* Succeeded: the element is 14 bytes long. */
	*length = needed;
	return 0;
}

/*
 * Builds the HE Capabilities element of one band.
 *
 * Writes the extension element with the MAC and PHY capabilities and the
 * HE-MCS maps the PHY capabilities announce, without PPE thresholds; reports
 * EMSGSIZE when the output is too small and EINVAL when the band has no HE
 * or announces 80+80 MHz or PPE thresholds, for which the radio's
 * description has nothing to write.  Nothing is written, and the length is
 * left alone, unless the call succeeds.
 */
int
wlan_ht_he_capabilities_build(
	const struct wlan_radio_band_capabilities *band,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	size_t needed;
	size_t body_length;
	unsigned pairs;
	unsigned index;
	uint8_t *body;

	/* Refuses missing arguments. */
	if (band == NULL || output == NULL || length == NULL)
		return EINVAL;

	/* Refuses a band that does not support HE. */
	if ((band->flags & WLAN_BAND_CAP_HE) == 0U)
		return EINVAL;

	/* Refuses capabilities announcing fields the radio's description cannot supply. */
	if ((band->he_phy[0] & HE_PHY_0_WIDTH_80_80) != 0U)
		return EINVAL;
	if ((band->he_phy[6] & HE_PHY_6_PPE_THRESHOLDS) != 0U)
		return EINVAL;

	/* Works out the length: the 80 MHz maps, and the 160 MHz maps when announced. */
	pairs = ht_he_map_pairs(band->he_phy);
	body_length = WLAN_HT_HE_CAPABILITIES_MIN_LENGTH + (pairs - 1U) * HE_CAP_MAP_PAIR_LENGTH;

	/* Refuses an output too small for the whole element, writing nothing. */
	needed = HT_ELEMENT_HEADER_LENGTH + body_length;
	if (capacity < needed)
		return EMSGSIZE;

	/* Writes the element header and the extension identifier. */
	body = output + HT_ELEMENT_HEADER_LENGTH;
	output[HT_ELEMENT_ID_OFFSET] = WLAN_HT_ELEMENT_EXTENSION;
	output[HT_ELEMENT_LENGTH_OFFSET] = (uint8_t)body_length;
	body[HE_CAP_EXTENSION_OFFSET] = WLAN_HT_EXTENSION_HE_CAPABILITIES;

	/* Writes the MAC and PHY capabilities as the radio states them. */
	kern_memcpy(body + HE_CAP_MAC_OFFSET, band->he_mac, HE_CAP_MAC_LENGTH);
	kern_memcpy(body + HE_CAP_PHY_OFFSET, band->he_phy, HE_CAP_PHY_LENGTH);

	/* Writes the receive and transmit HE-MCS maps of each announced width. */
	for (index = 0U; index < pairs * 2U; index++)
		ht_put_le16(body + HE_CAP_MAPS_OFFSET + index * 2U, band->he_mcs[index]);

	/* Succeeded: the element is 24 or 28 bytes long with its header. */
	*length = needed;
	return 0;
}

/*
 * Builds the WMM Information element of a station without U-APSD.
 *
 * Reports EMSGSIZE when the output is too small; nothing is written, and
 * the length is left alone, unless the call succeeds.
 */
int
wlan_ht_wmm_information_build(
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	size_t needed;
	uint8_t *body;

	/* Refuses missing arguments. */
	if (output == NULL || length == NULL)
		return EINVAL;

	/* Refuses an output too small for the whole element, writing nothing. */
	needed = HT_ELEMENT_HEADER_LENGTH + WLAN_HT_WMM_INFORMATION_LENGTH;
	if (capacity < needed)
		return EMSGSIZE;

	/* Writes the vendor element header. */
	output[HT_ELEMENT_ID_OFFSET] = WLAN_HT_ELEMENT_VENDOR;
	output[HT_ELEMENT_LENGTH_OFFSET] = WLAN_HT_WMM_INFORMATION_LENGTH;

	/* Writes the OUI, type, subtype and version of the WMM Information element. */
	body = output + HT_ELEMENT_HEADER_LENGTH;
	body[WMM_OUI_OFFSET] = WLAN_HT_WMM_OUI_0;
	body[WMM_OUI_OFFSET + 1U] = WLAN_HT_WMM_OUI_1;
	body[WMM_OUI_OFFSET + 2U] = WLAN_HT_WMM_OUI_2;
	body[WMM_TYPE_OFFSET] = WLAN_HT_WMM_TYPE;
	body[WMM_SUBTYPE_OFFSET] = WLAN_HT_WMM_SUBTYPE_INFORMATION;
	body[WMM_VERSION_OFFSET] = WLAN_HT_WMM_VERSION;

	/* Writes a QoS Info of 0: this station does not use U-APSD. */
	body[WMM_QOS_INFO_OFFSET] = 0U;

	/* Succeeded: the element is 9 bytes long. */
	*length = needed;
	return 0;
}

/*
 * Builds the high-throughput elements of an association request.
 *
 * Writes, in the frame body's order, every element the radio supports on the
 * band and the BSS announced; writes nothing (length 0, success) when the
 * radio lacks WMM or the BSS sent no WMM Parameter element.  The order is
 * HT Capabilities, VHT Capabilities, HE Capabilities and WMM Information.
 * HT Capabilities needs the BSS's HT Operation element, and VHT and HE
 * Capabilities are written only after HT Capabilities was; VHT Capabilities
 * also needs the 5 GHz band.  Reports EMSGSIZE, writing nothing, when the
 * output cannot hold all of them, and EINVAL for a band index out of range
 * or a description a builder refuses.
 */
int
wlan_ht_association_elements_build(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *bss,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	uint8_t scratch[WLAN_HT_ASSOCIATION_ELEMENTS_MAX];
	const struct wlan_radio_band_capabilities *caps;
	size_t used;
	size_t built;
	unsigned write_ht;
	int error;

	/* Refuses missing arguments and a band index out of range. */
	if (radio == NULL || bss == NULL || output == NULL || length == NULL)
		return EINVAL;
	if (band >= WLAN_BAND_COUNT)
		return EINVAL;

	/* A station without WMM, or a BSS without it, gets no element at all. */
	if ((radio->flags & WLAN_RADIO_CAP_WMM) == 0U ||
	    bss->wmm_parameter.present == 0U) {
		*length = 0U;
		return 0;
	}

	/*
	 * Builds the elements into a scratch buffer first, so the output is
	 * written only when every element was built and fits.
	 */
	caps = &radio->band[band];
	used = 0U;

	/* Decides whether the HT amendment goes out: it carries VHT and HE with it. */
	write_ht = 0U;
	if ((caps->flags & WLAN_BAND_CAP_HT) != 0U && bss->ht_operation.present != 0U)
		write_ht = 1U;

	/* Builds HT Capabilities. */
	if (write_ht != 0U) {
		error = wlan_ht_capabilities_build(caps, scratch + used, sizeof(scratch) - used, &built);
		if (error != 0)
			return error;
		used += built;
	}

	/* Builds VHT Capabilities for a 5 GHz BSS that announced them. */
	if (write_ht != 0U &&
	    band == WLAN_BAND_5GHZ &&
	    (caps->flags & WLAN_BAND_CAP_VHT) != 0U &&
	    bss->vht_capabilities.present != 0U) {
		error = wlan_ht_vht_capabilities_build(caps, scratch + used, sizeof(scratch) - used, &built);
		if (error != 0)
			return error;
		used += built;
	}

	/* Builds HE Capabilities for a BSS that announced them. */
	if (write_ht != 0U &&
	    (caps->flags & WLAN_BAND_CAP_HE) != 0U &&
	    bss->he_capabilities.present != 0U) {
		error = wlan_ht_he_capabilities_build(caps, scratch + used, sizeof(scratch) - used, &built);
		if (error != 0)
			return error;
		used += built;
	}

	/* Builds WMM Information, which every station that got this far sends. */
	error = wlan_ht_wmm_information_build(scratch + used, sizeof(scratch) - used, &built);
	if (error != 0)
		return error;
	used += built;

	/* Refuses an output too small for all the elements, writing nothing. */
	if (capacity < used)
		return EMSGSIZE;

	/* Copies the elements to the output. */
	kern_memcpy(output, scratch, used);

	/* Succeeded: reports how many bytes of elements were written. */
	*length = used;
	return 0;
}

/*
 * Parses the access point's HT Capabilities element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument or
 * an element whose length is not 26.  The output is written only on
 * success.
 */
int
wlan_ht_peer_ht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_ht *peer)
{
	struct wlan_ht_peer_ht parsed;
	const uint8_t *body;
	unsigned index;
	int error;

	/* Refuses an element that is missing, absent or the wrong length. */
	error = ht_element_check(element, peer, WLAN_HT_HT_CAPABILITIES_LENGTH, 1U);
	if (error != 0)
		return error;

	/* Reads the fields of the element. */
	body = element->body;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.capability_info = ht_get_le16(body + HT_CAP_INFO_OFFSET);
	parsed.ampdu_parameters = body[HT_CAP_AMPDU_OFFSET];
	parsed.tx_mcs_parameters = body[HT_CAP_MCS_TX_OFFSET];
	parsed.rx_highest_mbps = (uint16_t)(ht_get_le16(body + HT_CAP_MCS_HIGHEST_OFFSET) & HT_CAP_HIGHEST_MASK);

	/* Reads the receive MCS bitmask. */
	for (index = 0U; index < HT_CAP_MCS_BITMASK_LENGTH; index++)
		parsed.rx_mcs_bitmask[index] = body[HT_CAP_MCS_BITMASK_OFFSET + index];

	/* Succeeded: hands over the parsed element. */
	*peer = parsed;
	return 0;
}

/*
 * Parses the access point's HT Operation element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument or
 * an element whose length is not 22.  The reserved secondary channel offset
 * 2 is read as no secondary channel.  The output is written only on
 * success.
 */
int
wlan_ht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_operation *operation)
{
	struct wlan_ht_operation parsed;
	const uint8_t *body;
	unsigned info;
	int error;

	/* Refuses an element that is missing, absent or the wrong length. */
	error = ht_element_check(element, operation, WLAN_HT_HT_OPERATION_LENGTH, 1U);
	if (error != 0)
		return error;

	/* Reads the primary channel and the channel width information. */
	body = element->body;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.primary_channel = body[HT_OP_PRIMARY_OFFSET];
	info = body[HT_OP_INFO_OFFSET];
	parsed.secondary_offset = (uint8_t)(info & HT_OP_SECONDARY_MASK);
	if ((info & HT_OP_WIDTH_ANY) != 0U)
		parsed.wide_allowed = 1U;

	/* Reads the HT Protection. */
	parsed.protection = (uint8_t)(body[HT_OP_MODE_OFFSET] & HT_OP_PROTECTION_MASK);

	/* The offset value 2 is reserved, so it names no secondary channel. */
	if (parsed.secondary_offset == HT_OP_SECONDARY_RESERVED)
		parsed.secondary_offset = HT_OP_SECONDARY_NONE;

	/* Succeeded: hands over the parsed element. */
	*operation = parsed;
	return 0;
}

/*
 * Parses the access point's VHT Capabilities element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument or
 * an element whose length is not 12.  The output is written only on
 * success.
 */
int
wlan_ht_peer_vht_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_vht *peer)
{
	struct wlan_ht_peer_vht parsed;
	const uint8_t *body;
	int error;

	/* Refuses an element that is missing, absent or the wrong length. */
	error = ht_element_check(element, peer, WLAN_HT_VHT_CAPABILITIES_LENGTH, 1U);
	if (error != 0)
		return error;

	/* Reads the fields of the element; the highest rates have 13 bits. */
	body = element->body;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.capability_info = ht_get_le32(body + VHT_CAP_INFO_OFFSET);
	parsed.rx_mcs_map = ht_get_le16(body + VHT_CAP_RX_MAP_OFFSET);
	parsed.rx_highest_mbps = (uint16_t)(ht_get_le16(body + VHT_CAP_RX_HIGHEST_OFFSET) & VHT_CAP_HIGHEST_MASK);
	parsed.tx_mcs_map = ht_get_le16(body + VHT_CAP_TX_MAP_OFFSET);
	parsed.tx_highest_mbps = (uint16_t)(ht_get_le16(body + VHT_CAP_TX_HIGHEST_OFFSET) & VHT_CAP_HIGHEST_MASK);

	/* Succeeded: hands over the parsed element. */
	*peer = parsed;
	return 0;
}

/*
 * Parses the access point's VHT Operation element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument or
 * an element whose length is not 5.  The output is written only on
 * success.
 */
int
wlan_ht_vht_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_vht_operation *operation)
{
	struct wlan_ht_vht_operation parsed;
	const uint8_t *body;
	int error;

	/* Refuses an element that is missing, absent or the wrong length. */
	error = ht_element_check(element, operation, WLAN_HT_VHT_OPERATION_LENGTH, 1U);
	if (error != 0)
		return error;

	/* Reads the channel width, the two centre segments and the basic MCS map. */
	body = element->body;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.channel_width = body[VHT_OP_WIDTH_OFFSET];
	parsed.center_segment_0 = body[VHT_OP_SEGMENT_0_OFFSET];
	parsed.center_segment_1 = body[VHT_OP_SEGMENT_1_OFFSET];
	parsed.basic_mcs_map = ht_get_le16(body + VHT_OP_MAP_OFFSET);

	/* Succeeded: hands over the parsed element. */
	*operation = parsed;
	return 0;
}

/*
 * Parses the access point's HE Capabilities element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument,
 * an element that is not an HE Capabilities extension element, or one
 * shorter than the HE-MCS maps its PHY capabilities announce.  The maps are
 * stored in order: receive and transmit up to 80 MHz, then 160 MHz and
 * 80+80 MHz when announced.  PPE thresholds are not read.  The output is
 * written only on success.
 */
int
wlan_ht_peer_he_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_peer_he *peer)
{
	struct wlan_ht_peer_he parsed;
	const uint8_t *body;
	unsigned pairs;
	unsigned required;
	unsigned index;
	int error;

	/* Refuses an element that is missing, absent or too short for its fixed part. */
	error = ht_element_check(element, peer, WLAN_HT_HE_CAPABILITIES_MIN_LENGTH, 0U);
	if (error != 0)
		return error;

	/* Refuses an element whose extension identifier is not HE Capabilities. */
	body = element->body;
	if (body[HE_CAP_EXTENSION_OFFSET] != WLAN_HT_EXTENSION_HE_CAPABILITIES)
		return EINVAL;

	/* Refuses an element too short for the maps its PHY capabilities announce. */
	pairs = ht_he_map_pairs(body + HE_CAP_PHY_OFFSET);
	required = WLAN_HT_HE_CAPABILITIES_MIN_LENGTH + (pairs - 1U) * HE_CAP_MAP_PAIR_LENGTH;
	if (element->length < required)
		return EINVAL;

	/* Reads the MAC and PHY capabilities. */
	kern_memset(&parsed, 0, sizeof(parsed));
	kern_memcpy(parsed.mac, body + HE_CAP_MAC_OFFSET, HE_CAP_MAC_LENGTH);
	kern_memcpy(parsed.phy, body + HE_CAP_PHY_OFFSET, HE_CAP_PHY_LENGTH);

	/* Reads the HE-MCS maps that are present. */
	parsed.mcs_count = (uint8_t)(pairs * 2U);
	for (index = 0U; index < pairs * 2U; index++)
		parsed.mcs[index] = ht_get_le16(body + HE_CAP_MAPS_OFFSET + index * 2U);

	/* Succeeded: hands over the parsed element. */
	*peer = parsed;
	return 0;
}

/*
 * Parses the access point's HE Operation element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument,
 * an element that is not an HE Operation extension element, or one shorter
 * than the optional fields its parameters announce.  The optional fields
 * themselves are not read.  The output is written only on success.
 */
int
wlan_ht_he_operation_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_he_operation *operation)
{
	struct wlan_ht_he_operation parsed;
	const uint8_t *body;
	uint32_t parameters;
	unsigned color_info;
	unsigned required;
	int error;

	/* Refuses an element that is missing, absent or too short for its fixed part. */
	error = ht_element_check(element, operation, WLAN_HT_HE_OPERATION_MIN_LENGTH, 0U);
	if (error != 0)
		return error;

	/* Refuses an element whose extension identifier is not HE Operation. */
	body = element->body;
	if (body[HE_OP_EXTENSION_OFFSET] != WLAN_HT_EXTENSION_HE_OPERATION)
		return EINVAL;

	/* Reads the 24-bit parameters, which say which optional fields follow. */
	parameters = (uint32_t)body[HE_OP_PARAMETERS_OFFSET];
	parameters |= (uint32_t)body[HE_OP_PARAMETERS_OFFSET + 1U] << 8;
	parameters |= (uint32_t)body[HE_OP_PARAMETERS_OFFSET + 2U] << 16;

	/* Refuses an element too short for the optional fields the parameters announce. */
	required = HE_OP_FIXED_LENGTH;
	if ((parameters & HE_OP_PARAMETERS_VHT_INFO) != 0U)
		required += HE_OP_VHT_INFO_LENGTH;
	if ((parameters & HE_OP_PARAMETERS_CO_HOSTED) != 0U)
		required += HE_OP_CO_HOSTED_LENGTH;
	if ((parameters & HE_OP_PARAMETERS_6GHZ_INFO) != 0U)
		required += HE_OP_6GHZ_INFO_LENGTH;
	if (element->length < required)
		return EINVAL;

	/* Reads the BSS colour, its disabled flag and the basic HE-MCS map. */
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.parameters = parameters;
	color_info = body[HE_OP_COLOR_OFFSET];
	parsed.bss_color = (uint8_t)(color_info & HE_OP_COLOR_MASK);
	if ((color_info & HE_OP_COLOR_DISABLED) != 0U)
		parsed.color_disabled = 1U;
	parsed.basic_mcs_map = ht_get_le16(body + HE_OP_MAP_OFFSET);

	/* Succeeded: hands over the parsed element. */
	*operation = parsed;
	return 0;
}

/*
 * Parses the access point's WMM Parameter element.
 *
 * Reports ENOENT for an absent element and EINVAL for a missing argument, an
 * element that is not a 24-byte WMM Parameter element, or a category given
 * twice.  The access category index has two bits, so every record names one
 * of the four categories and none is unknown.  Records may come in any
 * order; each is stored by its category.  The output is written only on
 * success.
 */
int
wlan_ht_wmm_parameter_parse(
	const struct wlan_ht_element *element,
	struct wlan_ht_wmm_parameter *parameter)
{
	struct wlan_ht_wmm_parameter parsed;
	const uint8_t *body;
	const uint8_t *record;
	unsigned index;
	unsigned category;
	unsigned seen;
	int error;

	/* Refuses an element that is missing, absent or the wrong length. */
	error = ht_element_check(element, parameter, WLAN_HT_WMM_PARAMETER_LENGTH, 1U);
	if (error != 0)
		return error;

	/* Refuses a vendor element that is not a WMM Parameter element. */
	body = element->body;
	error = ht_wmm_prefix_check(body, WLAN_HT_WMM_SUBTYPE_PARAMETER);
	if (error != 0)
		return error;

	/* Reads the QoS Info. */
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.qos_info = body[WMM_QOS_INFO_OFFSET];

	/* Reads the four records, each into the slot of its access category. */
	seen = 0U;
	for (index = 0U; index < WMM_RECORD_COUNT; index++) {
		record = body + WMM_RECORDS_OFFSET + index * WMM_RECORD_LENGTH;
		category = (record[0] >> WMM_RECORD_ACI_SHIFT) & WMM_RECORD_ACI_MASK;

		/* Refuses a category that an earlier record already described. */
		if ((seen & (1U << category)) != 0U)
			return EINVAL;
		seen |= 1U << category;

		/* Reads the channel access parameters of the category. */
		parsed.edca[category].aifsn = (uint8_t)(record[0] & WMM_RECORD_AIFSN_MASK);
		parsed.edca[category].ecw_min = (uint8_t)(record[1] & WMM_RECORD_ECW_MASK);
		parsed.edca[category].ecw_max = (uint8_t)(record[1] >> WMM_RECORD_ECW_MAX_SHIFT);
		parsed.edca[category].txop_32us = ht_get_le16(record + WMM_RECORD_TXOP_OFFSET);
	}

	/* Succeeded: hands over the parsed element. */
	*parameter = parsed;
	return 0;
}

/*
 * Agrees the capabilities of one link with an access point.
 *
 * channel is the primary channel the association uses.  Always produces a
 * usable link: without WMM on both ends the mode is LEGACY with only the
 * legacy rates filled in.  An amendment whose element pair did not parse is
 * left out, and an amendment that would leave this station no stream to
 * send on gives way to the next lower one.  The output is written only on
 * success; the errors are EINVAL for a missing argument or a band index out
 * of range.
 */
int
wlan_ht_link_negotiate(
	const struct wlan_radio_capabilities *radio,
	unsigned band,
	const struct wlan_ht_elements *access_point,
	uint8_t channel,
	struct wlan_link_capabilities *link)
{
	struct wlan_link_capabilities built;
	struct wlan_link_capabilities attempt;
	struct ht_negotiation peers;
	const struct wlan_radio_band_capabilities *caps;
	unsigned mode;
	int error;

	/* Refuses missing arguments and a band index out of range. */
	if (radio == NULL || access_point == NULL || link == NULL)
		return EINVAL;
	if (band >= WLAN_BAND_COUNT)
		return EINVAL;

	/* Starts from the legacy link every association can use. */
	caps = &radio->band[band];
	ht_link_legacy_fill(band, access_point, channel, &built);

	/* A link without QoS stays legacy: an HT station is a QoS station. */
	error = ht_link_qos_fill(radio, access_point, &built);
	if (error != 0) {
		*link = built;
		return 0;
	}

	/* Parses the amendments both ends support. */
	ht_peers_parse(caps, band, access_point, &peers);

	/* Takes the highest amendment that leaves this station a stream to send on. */
	for (mode = WLAN_LINK_HE; mode >= WLAN_LINK_HT; mode--) {
		if (mode == WLAN_LINK_HE && peers.have_he == 0U)
			continue;
		if (mode == WLAN_LINK_VHT && peers.have_vht == 0U)
			continue;
		if (mode == WLAN_LINK_HT && peers.have_ht == 0U)
			continue;

		/* Fills the amendment into a copy, which replaces the link if it is usable. */
		attempt = built;
		ht_link_amendment_fill(caps, band, &peers, mode, channel, &attempt);
		if (attempt.tx_nss != 0U) {
			built = attempt;
			break;
		}
	}

	/* Succeeded: hands over the negotiated link. */
	*link = built;
	return 0;
}

/*
 * Finds the channel switch announcement in a list of elements.
 *
 * The Extended Channel Switch Announcement wins over the Channel Switch
 * Announcement whichever comes first; the first valid element of each kind
 * counts, and an element too short for its kind is skipped.  Reports 0 when
 * an announcement was found (a list that is cut off after it still counts),
 * ENOENT when there is none, and EINVAL for a missing argument or a list
 * that is cut off before any announcement.  The output is written only on
 * success.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/spectmgmt.c
 * (ieee80211_parse_ch_switch_ie: the extended announcement is read first).
 */
int
wlan_ht_channel_switch_find(
	const uint8_t *elements,
	size_t length,
	struct wlan_channel_switch *result)
{
	struct wlan_channel_switch plain;
	struct wlan_channel_switch extended;
	const uint8_t *body;
	size_t offset;
	size_t element_length;
	unsigned id;
	int have_plain;
	int have_extended;

	/* Refuses a missing output and a missing list that claims bytes. */
	if (result == NULL)
		return EINVAL;
	if (elements == NULL && length != 0U)
		return EINVAL;

	/* Walks the elements, keeping the first valid announcement of each kind. */
	have_plain = 0;
	have_extended = 0;
	kern_memset(&plain, 0, sizeof(plain));
	kern_memset(&extended, 0, sizeof(extended));
	offset = 0U;
	while (length - offset >= HT_ELEMENT_HEADER_LENGTH) {
		id = elements[offset + HT_ELEMENT_ID_OFFSET];
		element_length = elements[offset + HT_ELEMENT_LENGTH_OFFSET];

		/* Stops at an element that runs past the end of the list. */
		if (element_length > length - offset - HT_ELEMENT_HEADER_LENGTH)
			break;
		body = elements + offset + HT_ELEMENT_HEADER_LENGTH;

		/* Takes the first Channel Switch Announcement that is long enough. */
		if (id == CSA_ELEMENT_ID && !have_plain &&
		    element_length >= CSA_ELEMENT_LENGTH) {
			plain.mode = body[CSA_MODE_OFFSET];
			plain.new_channel = body[CSA_CHANNEL_OFFSET];
			plain.count = body[CSA_COUNT_OFFSET];
			have_plain = 1;
		}

		/* Takes the first Extended Channel Switch Announcement that is long enough. */
		if (id == ECSA_ELEMENT_ID && !have_extended &&
		    element_length >= ECSA_ELEMENT_LENGTH) {
			extended.mode = body[ECSA_MODE_OFFSET];
			extended.operating_class = body[ECSA_CLASS_OFFSET];
			extended.has_operating_class = 1U;
			extended.new_channel = body[ECSA_CHANNEL_OFFSET];
			extended.count = body[ECSA_COUNT_OFFSET];
			have_extended = 1;
		}

		/* Moves on to the next element. */
		offset += HT_ELEMENT_HEADER_LENGTH + element_length;
	}

	/* Hands over the extended announcement, else the plain one. */
	if (have_extended) {
		*result = extended;
		return 0;
	}
	if (have_plain) {
		*result = plain;
		return 0;
	}

	/* A list cut off before any announcement is malformed, not empty. */
	if (offset != length)
		return EINVAL;

	/* The list holds no announcement. */
	return ENOENT;
}

/*
 * Parses a channel switch announcement action frame.
 *
 * frame is the whole management frame, header included.  A Spectrum
 * Management action 4 carries element 37 or 60 after its two action bytes;
 * a Public action 4 carries the four bytes of the extended announcement.
 * Reports 0 for an announcement, ENOENT for any other frame or one that
 * holds no announcement, and EINVAL for a missing argument or a cut-off
 * Public action.  The output is written only on success.
 */
int
wlan_ht_channel_switch_action_parse(
	const uint8_t *frame,
	size_t length,
	struct wlan_channel_switch *result)
{
	struct wlan_channel_switch parsed;
	const uint8_t *body;
	unsigned category;
	unsigned action;
	int error;

	/* Refuses missing arguments. */
	if (frame == NULL || result == NULL)
		return EINVAL;

	/* A frame without both action bytes is not an announcement. */
	if (length < ACTION_BODY_OFFSET)
		return ENOENT;
	category = frame[ACTION_CATEGORY_OFFSET];
	action = frame[ACTION_CODE_OFFSET];

	/* The Spectrum Management announcement carries elements. */
	if (category == ACTION_CATEGORY_SPECTRUM &&
	    action == ACTION_SPECTRUM_CHANNEL_SWITCH) {
		error = wlan_ht_channel_switch_find(frame + ACTION_BODY_OFFSET,
		    length - ACTION_BODY_OFFSET, &parsed);
		if (error == EINVAL)
			return ENOENT;
		if (error != 0)
			return error;
		*result = parsed;
		return 0;
	}

	/* Any other category and action is not an announcement. */
	if (category != ACTION_CATEGORY_PUBLIC ||
	    action != ACTION_PUBLIC_EXTENDED_CHANNEL_SWITCH)
		return ENOENT;

	/* The Public announcement is four bytes without an element header. */
	if (length - ACTION_BODY_OFFSET < ECSA_ELEMENT_LENGTH)
		return EINVAL;
	body = frame + ACTION_BODY_OFFSET;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.mode = body[ECSA_MODE_OFFSET];
	parsed.operating_class = body[ECSA_CLASS_OFFSET];
	parsed.has_operating_class = 1U;
	parsed.new_channel = body[ECSA_CHANNEL_OFFSET];
	parsed.count = body[ECSA_COUNT_OFFSET];

	/* Succeeded: hands over the announcement. */
	*result = parsed;
	return 0;
}

/*
 * Says which band an operating class belongs to.
 *
 * Sets band to WLAN_BAND_2GHZ or WLAN_BAND_5GHZ for the classes of those
 * bands, and to WLAN_BAND_COUNT for a class of a band the station does not
 * use (6 GHz and 60 GHz).  Reports ENOENT, leaving band alone, for a class
 * that is not known, and EINVAL for a missing output.
 *
 * Values referenced: IEEE Std 802.11-2020, Annex E (the global operating
 * classes table; section number unverified); Linux 7.2 net/wireless/util.c
 * (ieee80211_operating_class_to_band) gives the same grouping.
 */
int
wlan_ht_operating_class_band(
	uint8_t operating_class,
	unsigned *band)
{
	/* Refuses a missing output. */
	if (band == NULL)
		return EINVAL;

	/* The 2.4 GHz classes. */
	if (operating_class >= 81U && operating_class <= 84U) {
		*band = WLAN_BAND_2GHZ;
		return 0;
	}

	/* The 5 GHz classes. */
	if (operating_class == 112U ||
	    (operating_class >= 115U && operating_class <= 130U)) {
		*band = WLAN_BAND_5GHZ;
		return 0;
	}

	/* The 6 GHz and 60 GHz classes belong to bands this station does not use. */
	if ((operating_class >= 131U && operating_class <= 135U) ||
	    operating_class == 137U || operating_class == 180U) {
		*band = WLAN_BAND_COUNT;
		return 0;
	}

	/* The class is not known. */
	return ENOENT;
}

/*
 * Parses a Notify Channel Width or Operating Mode Notification action frame.
 *
 * frame is the whole management frame, header included.  Reports 0 and the
 * widest channel the frame allows, ENOENT for any other frame, and EINVAL
 * for a missing argument, a cut-off frame or a Notify Channel Width value
 * other than 0 and 1.  The output is written only on success.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/vht.c
 * (ieee80211_vht_handle_opmode: width 2 with the 160 MHz indicator is
 * 160 MHz) and net/mac80211/rx.c (ieee80211_rx_h_action: the two actions).
 */
int
wlan_ht_width_notice_parse(
	const uint8_t *frame,
	size_t length,
	struct wlan_ht_width_notice *notice)
{
	struct wlan_ht_width_notice parsed;
	unsigned category;
	unsigned action;
	unsigned field;
	unsigned width;

	/* Refuses missing arguments. */
	if (frame == NULL || notice == NULL)
		return EINVAL;

	/* A frame without both action bytes is not a width notice. */
	if (length < ACTION_BODY_OFFSET)
		return ENOENT;
	category = frame[ACTION_CATEGORY_OFFSET];
	action = frame[ACTION_CODE_OFFSET];
	kern_memset(&parsed, 0, sizeof(parsed));

	/* Reads a Notify Channel Width: 0 is 20 MHz only, 1 any width. */
	if (category == ACTION_CATEGORY_HT &&
	    action == ACTION_HT_NOTIFY_CHANNEL_WIDTH) {
		if (length < ACTION_BODY_OFFSET + 1U)
			return EINVAL;
		field = frame[ACTION_BODY_OFFSET];
		if (field != NOTIFY_WIDTH_20_ONLY && field != NOTIFY_WIDTH_ANY)
			return EINVAL;
		parsed.kind = (uint8_t)WLAN_HT_NOTICE_NOTIFY_CHANNEL_WIDTH;
		parsed.width_code = WLAN_LINK_WIDTH_20;
		if (field == NOTIFY_WIDTH_ANY)
			parsed.width_code = WLAN_LINK_WIDTH_160;
		*notice = parsed;
		return 0;
	}

	/* Anything else but an Operating Mode Notification is not a width notice. */
	if (category != ACTION_CATEGORY_VHT ||
	    action != ACTION_VHT_OPERATING_MODE)
		return ENOENT;

	/* Reads the Operating Mode field. */
	if (length < ACTION_BODY_OFFSET + 1U)
		return EINVAL;
	field = frame[ACTION_BODY_OFFSET];
	width = field & OPMODE_WIDTH_MASK;
	parsed.kind = (uint8_t)WLAN_HT_NOTICE_OPERATING_MODE;

	/* Maps the channel width: 80 MHz with the indicator is 160 MHz. */
	parsed.width_code = (uint8_t)width;
	if (width == OPMODE_WIDTH_80 &&
	    (field & OPMODE_BW_160_INDICATOR) != 0U)
		parsed.width_code = WLAN_LINK_WIDTH_160;
	if (width == OPMODE_WIDTH_160)
		parsed.width_code = WLAN_LINK_WIDTH_160;

	/* Reads the receive stream count unless it counts beamformed streams only. */
	if ((field & OPMODE_RX_NSS_TYPE_BF) == 0U) {
		parsed.has_nss = 1U;
		parsed.rx_nss = (uint8_t)(((field & OPMODE_RX_NSS_MASK) >>
		    OPMODE_RX_NSS_SHIFT) + 1U);
	}

	/* Succeeded: hands over the notice. */
	*notice = parsed;
	return 0;
}

/*
 * Compares the access point's present operation with the link it agreed.
 *
 * The access point's channel is read from the HT Operation and, for a link of
 * VHT or HE mode, the VHT Operation element the way the negotiation reads
 * them.  The verdict is NARROWED when that channel is narrower than the
 * link, and CENTER when it is as wide but is centred elsewhere at the link's
 * width; a wider channel is no change because the link stays inside it.  A
 * legacy link, a missing HT Operation, and a missing VHT Operation on a link
 * wider than 40 MHz are not judged: the access point's elements say too
 * little.  Reports 0, or EINVAL for a missing link or output.
 */
int
wlan_ht_operation_compare(
	const struct wlan_link_capabilities *link,
	const struct wlan_ht_operation *ht_operation,
	const struct wlan_ht_vht_operation *vht_operation,
	struct wlan_ht_operation_change *change)
{
	struct ht_negotiation peers;
	unsigned use_vht;
	unsigned old_form;
	unsigned link_width;
	unsigned ap_width;
	unsigned center;

	/* Refuses missing arguments. */
	if (link == NULL || change == NULL)
		return EINVAL;
	kern_memset(change, 0, sizeof(*change));

	/* A legacy link has no width to narrow, and no operation element says nothing. */
	if (link->mode < WLAN_LINK_HT || ht_operation == NULL)
		return 0;

	/* A VHT-class link is read with the VHT Operation element when there is one. */
	link_width = ht_width_mhz(link->width_code);
	use_vht = 0U;
	if (vht_operation != NULL && link->mode >= WLAN_LINK_VHT)
		use_vht = 1U;

	/* A link wider than 40 MHz cannot be judged without the VHT Operation element. */
	if (use_vht == 0U && link->mode >= WLAN_LINK_VHT &&
	    link_width > WIDTH_MHZ_40)
		return 0;

	/* Gathers the operation elements the way the negotiation does. */
	kern_memset(&peers, 0, sizeof(peers));
	peers.ht_operation = *ht_operation;
	if (use_vht != 0U) {
		peers.vht_operation = *vht_operation;

		/* The capability gate on 160 MHz is the negotiation's; here it must not narrow. */
		peers.vht.capability_info = 1UL << VHT_CAP_INFO_WIDTH_SHIFT;
	}

	/* Reads the access point's widest channel and its centre at the link's width. */
	ap_width = ht_width_peer_limit(&peers, use_vht, &old_form);
	center = ht_width_center(&peers, link->primary_channel, link_width, old_form);
	change->ap_width_code = ht_width_code(ap_width);
	change->ap_center_channel = (uint8_t)center;

	/* A channel narrower than the link is the first verdict. */
	if (ap_width < link_width) {
		change->reason = (uint8_t)WLAN_HT_CHANGE_NARROWED;
		return 0;
	}

	/* A centre that differs at the link's width is the second. */
	if (center != 0U && center != link->center_channel) {
		change->reason = (uint8_t)WLAN_HT_CHANGE_CENTER;
		return 0;
	}

	/* Succeeded: the link still fits the access point's channel. */
	return 0;
}

/* Turns a link's width code into megahertz. */
static unsigned
ht_width_mhz(
	uint8_t width_code)
{
	/* Names the width of each code; an unknown code is 20 MHz. */
	if (width_code == WLAN_LINK_WIDTH_40)
		return WIDTH_MHZ_40;
	if (width_code == WLAN_LINK_WIDTH_80)
		return WIDTH_MHZ_80;
	if (width_code == WLAN_LINK_WIDTH_160)
		return WIDTH_MHZ_160;

	/* 20 MHz. */
	return WIDTH_MHZ_20;
}

/* Reads a 16-bit little endian value. */
static uint16_t
ht_get_le16(
	const uint8_t *bytes)
{
	uint16_t value;

	/* Joins the low byte and the high byte. */
	value = (uint16_t)(bytes[0] | (bytes[1] << 8));

	/* Reports the joined value. */
	return value;
}

/* Reads a 32-bit little endian value. */
static uint32_t
ht_get_le32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* Joins the four bytes, lowest first. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the joined value. */
	return value;
}

/* Stores a 16-bit value as two little endian bytes. */
static void
ht_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* Splits the value, lowest byte first. */
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
}

/* Stores a 32-bit value as four little endian bytes. */
static void
ht_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	/* Splits the value, lowest byte first. */
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
	bytes[2] = (uint8_t)((value >> 16) & 0xffU);
	bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}

/*
 * Says which kind of element a collected element is.
 *
 * The payload is read only after the length says it has the bytes: an
 * extension element needs one byte and a vendor element the six of the WMM
 * prefix.  Reports HT_KIND_NONE for an element the negotiation does not
 * use, including a vendor element that is not a WMM Parameter element.
 */
static unsigned
ht_element_kind(
	unsigned id,
	const uint8_t *payload,
	unsigned length)
{
	int prefix;

	/* Names the elements whose identifier alone says what they are. */
	if (id == WLAN_HT_ELEMENT_SUPPORTED_RATES)
		return HT_KIND_RATES;
	if (id == WLAN_HT_ELEMENT_EXTENDED_RATES)
		return HT_KIND_EXTENDED_RATES;
	if (id == WLAN_HT_ELEMENT_HT_CAPABILITIES)
		return HT_KIND_HT_CAPABILITIES;
	if (id == WLAN_HT_ELEMENT_HT_OPERATION)
		return HT_KIND_HT_OPERATION;
	if (id == WLAN_HT_ELEMENT_VHT_CAPABILITIES)
		return HT_KIND_VHT_CAPABILITIES;
	if (id == WLAN_HT_ELEMENT_VHT_OPERATION)
		return HT_KIND_VHT_OPERATION;

	/* An extension element names its kind in its first byte; an empty one has none. */
	if (id == WLAN_HT_ELEMENT_EXTENSION) {
		if (length == 0U)
			return HT_KIND_NONE;
		if (payload[HE_CAP_EXTENSION_OFFSET] == WLAN_HT_EXTENSION_HE_CAPABILITIES)
			return HT_KIND_HE_CAPABILITIES;
		if (payload[HE_CAP_EXTENSION_OFFSET] == WLAN_HT_EXTENSION_HE_OPERATION)
			return HT_KIND_HE_OPERATION;

		/* Another extension is not used. */
		return HT_KIND_NONE;
	}

	/* A vendor element is the WMM Parameter element only if its prefix says so. */
	if (id == WLAN_HT_ELEMENT_VENDOR) {
		if (length < WMM_PREFIX_LENGTH)
			return HT_KIND_NONE;
		prefix = ht_wmm_prefix_check(payload, WLAN_HT_WMM_SUBTYPE_PARAMETER);
		if (prefix != 0)
			return HT_KIND_NONE;

		/* The prefix names the WMM Parameter element. */
		return HT_KIND_WMM_PARAMETER;
	}

	/* Any other element is not used. */
	return HT_KIND_NONE;
}

/*
 * Says whether the length of an element fits its kind.
 *
 * Reports 1 when it fits and 0 when it does not.
 */
static unsigned
ht_kind_length_valid(
	unsigned kind,
	unsigned length)
{
	/* Checks the length against the kind's rule: exact for most, a minimum for the open ones. */
	switch (kind) {
	case HT_KIND_RATES:
	case HT_KIND_EXTENDED_RATES:
		if (length >= 1U)
			return 1U;
		break;
	case HT_KIND_HT_CAPABILITIES:
		if (length == WLAN_HT_HT_CAPABILITIES_LENGTH)
			return 1U;
		break;
	case HT_KIND_HT_OPERATION:
		if (length == WLAN_HT_HT_OPERATION_LENGTH)
			return 1U;
		break;
	case HT_KIND_VHT_CAPABILITIES:
		if (length == WLAN_HT_VHT_CAPABILITIES_LENGTH)
			return 1U;
		break;
	case HT_KIND_VHT_OPERATION:
		if (length == WLAN_HT_VHT_OPERATION_LENGTH)
			return 1U;
		break;
	case HT_KIND_HE_CAPABILITIES:
		if (length >= WLAN_HT_HE_CAPABILITIES_MIN_LENGTH)
			return 1U;
		break;
	case HT_KIND_HE_OPERATION:
		if (length >= WLAN_HT_HE_OPERATION_MIN_LENGTH)
			return 1U;
		break;
	case HT_KIND_WMM_PARAMETER:
		if (length == WLAN_HT_WMM_PARAMETER_LENGTH)
			return 1U;
		break;
	default:
		break;
	}

	/* The length does not fit the kind. */
	return 0U;
}

/* Finds the slot of the collection that holds one kind of element. */
static struct wlan_ht_element *
ht_kind_slot(
	struct wlan_ht_elements *elements,
	unsigned kind)
{
	/* Picks the slot of the kind; the WMM Parameter slot is the one left over. */
	switch (kind) {
	case HT_KIND_RATES:
		return &elements->supported_rates;
	case HT_KIND_EXTENDED_RATES:
		return &elements->extended_rates;
	case HT_KIND_HT_CAPABILITIES:
		return &elements->ht_capabilities;
	case HT_KIND_HT_OPERATION:
		return &elements->ht_operation;
	case HT_KIND_VHT_CAPABILITIES:
		return &elements->vht_capabilities;
	case HT_KIND_VHT_OPERATION:
		return &elements->vht_operation;
	case HT_KIND_HE_CAPABILITIES:
		return &elements->he_capabilities;
	case HT_KIND_HE_OPERATION:
		return &elements->he_operation;
	default:
		break;
	}

	/* The WMM Parameter slot, the only kind left. */
	return &elements->wmm_parameter;
}

/*
 * Checks the arguments and the length of an element about to be parsed.
 *
 * length is the exact length when exact is nonzero and the least length
 * otherwise.  Reports EINVAL for a missing argument or a wrong length and
 * ENOENT for an element that is not present.
 */
static int
ht_element_check(
	const struct wlan_ht_element *element,
	const void *output,
	unsigned length,
	unsigned exact)
{
	/* Refuses a missing element or a missing place to put the result. */
	if (element == NULL || output == NULL)
		return EINVAL;

	/* Reports an element the frame did not carry. */
	if (element->present == 0U)
		return ENOENT;

	/* Refuses a present element without a body, which only a hand-made one lacks. */
	if (element->body == NULL)
		return EINVAL;

	/* Refuses a length that does not match the kind's rule. */
	if (exact != 0U && element->length != length)
		return EINVAL;
	if (exact == 0U && element->length < length)
		return EINVAL;

	/* Succeeded: the element can be read to the length checked. */
	return 0;
}

/*
 * Counts the pairs of HE-MCS maps an HE PHY capabilities field carries.
 *
 * The pair for channels up to 80 MHz is always there; the PHY capabilities
 * add one for 160 MHz and one for 80+80 MHz when they announce them.
 */
static unsigned
ht_he_map_pairs(
	const uint8_t *phy)
{
	unsigned pairs;

	/* Counts the pair up to 80 MHz and each wider pair the PHY announces. */
	pairs = 1U;
	if ((phy[0] & HE_PHY_0_WIDTH_160) != 0U)
		pairs++;
	if ((phy[0] & HE_PHY_0_WIDTH_80_80) != 0U)
		pairs++;

	/* Reports the number of pairs. */
	return pairs;
}

/*
 * Checks the first six bytes of a vendor element body as a WMM element.
 *
 * subtype is the WMM subtype wanted.  Reports 0 for a WMM element of that
 * subtype, type 2 and version 1, and EINVAL for any other.  The caller
 * makes sure six bytes are there.
 */
static int
ht_wmm_prefix_check(
	const uint8_t *body,
	unsigned subtype)
{
	/* Refuses any OUI but the Wi-Fi Alliance's. */
	if (body[WMM_OUI_OFFSET] != WLAN_HT_WMM_OUI_0)
		return EINVAL;
	if (body[WMM_OUI_OFFSET + 1U] != WLAN_HT_WMM_OUI_1)
		return EINVAL;
	if (body[WMM_OUI_OFFSET + 2U] != WLAN_HT_WMM_OUI_2)
		return EINVAL;

	/* Refuses another OUI type, another subtype and another version. */
	if (body[WMM_TYPE_OFFSET] != WLAN_HT_WMM_TYPE)
		return EINVAL;
	if (body[WMM_SUBTYPE_OFFSET] != subtype)
		return EINVAL;
	if (body[WMM_VERSION_OFFSET] != WLAN_HT_WMM_VERSION)
		return EINVAL;

	/* Succeeded: the prefix names a WMM element of the wanted subtype. */
	return 0;
}

/*
 * Collects the legacy rates of one rate element into the link's rate set.
 *
 * Each byte is a rate code with the basic-rate flag in bit 7; the flag is
 * dropped.  A code that is not one of the twelve rates (a BSS membership
 * selector, for one) adds nothing.  An absent element adds nothing.
 */
static uint16_t
ht_legacy_rates_from(
	const struct wlan_ht_element *element)
{
	uint16_t rates;
	unsigned index;
	unsigned slot;
	unsigned code;

	/* An element that is not there has no rates. */
	rates = 0U;
	if (element->present == 0U)
		return rates;
	if (element->body == NULL)
		return rates;

	/* Looks each rate code up in the table of the twelve rates. */
	for (index = 0U; index < element->length; index++) {
		code = element->body[index] & 0x7fU;
		for (slot = 0U; slot < LEGACY_RATE_COUNT; slot++) {
			if (ht_legacy_rate_codes[slot] == code)
				rates = (uint16_t)(rates | (1U << slot));
		}
	}

	/* Reports the rates found. */
	return rates;
}

/*
 * Intersects two two-bit-per-stream MCS maps.
 *
 * For each of the eight streams, a stream that either map marks not
 * supported is not supported in the result, and otherwise the result is the
 * lower of the two codes, which is the smaller MCS range.
 */
static uint16_t
ht_mcs_map_intersect(
	uint16_t ours,
	uint16_t theirs)
{
	uint16_t result;
	unsigned stream;
	unsigned our_code;
	unsigned their_code;
	unsigned code;

	/* Combines the streams one at a time. */
	result = 0U;
	for (stream = 0U; stream < MCS_MAP_STREAMS; stream++) {
		our_code = (ours >> (stream * 2U)) & MCS_MAP_NONE;
		their_code = (theirs >> (stream * 2U)) & MCS_MAP_NONE;

		/* A stream either side lacks is unavailable. */
		if (our_code == MCS_MAP_NONE) {
			code = MCS_MAP_NONE;
		} else if (their_code == MCS_MAP_NONE) {
			code = MCS_MAP_NONE;
		} else if (our_code < their_code) {
			code = our_code;
		} else {
			code = their_code;
		}
		result = (uint16_t)(result | (code << (stream * 2U)));
	}

	/* Reports the intersected map. */
	return result;
}

/* Counts the streams of a two-bit-per-stream MCS map that are supported. */
static unsigned
ht_mcs_map_streams(
	uint16_t map)
{
	unsigned count;
	unsigned stream;
	unsigned code;

	/* Counts every stream whose code is not "not supported". */
	count = 0U;
	for (stream = 0U; stream < MCS_MAP_STREAMS; stream++) {
		code = (map >> (stream * 2U)) & MCS_MAP_NONE;
		if (code != MCS_MAP_NONE)
			count++;
	}

	/* Reports the number of supported streams. */
	return count;
}

/*
 * Says whether a link of the given mode reads the VHT fields.
 *
 * A VHT link does.  An HE link does when the access point's VHT elements
 * parsed (on 5 GHz, with a radio that has VHT); otherwise it falls back to
 * the HT fields for what VHT would give.  Reports 1 or 0.
 */
static unsigned
ht_link_uses_vht(
	const struct ht_negotiation *peers,
	unsigned mode)
{
	/* A VHT link reads the VHT fields. */
	if (mode == WLAN_LINK_VHT)
		return 1U;

	/* An HE link reads them when it has them. */
	if (mode == WLAN_LINK_HE && peers->have_vht != 0U)
		return 1U;

	/* Every other link reads the HT fields. */
	return 0U;
}

/*
 * Parses the access point's elements for the amendments the band supports.
 *
 * VHT needs the 5 GHz band and HE needs both HT elements, so a band that
 * lacks an amendment never selects it however the access point announces
 * it.  An element that does not parse leaves its amendment out.
 */
static void
ht_peers_parse(
	const struct wlan_radio_band_capabilities *caps,
	unsigned band,
	const struct wlan_ht_elements *access_point,
	struct ht_negotiation *peers)
{
	int error;

	/* Starts with no amendment found. */
	kern_memset(peers, 0, sizeof(*peers));

	/* Without HT on the band there is no amendment at all. */
	if ((caps->flags & WLAN_BAND_CAP_HT) == 0U)
		return;

	/* Both HT elements must parse. */
	error = wlan_ht_peer_ht_parse(&access_point->ht_capabilities, &peers->ht);
	if (error != 0)
		return;
	error = wlan_ht_operation_parse(&access_point->ht_operation, &peers->ht_operation);
	if (error != 0)
		return;

	/* The access point's HT is usable, so the amendments above it are looked for. */
	peers->have_ht = 1U;
	ht_peers_parse_vht(caps, band, access_point, peers);
	ht_peers_parse_he(caps, access_point, peers);
}

/* Parses the access point's VHT elements, for a 5 GHz band that supports VHT. */
static void
ht_peers_parse_vht(
	const struct wlan_radio_band_capabilities *caps,
	unsigned band,
	const struct wlan_ht_elements *access_point,
	struct ht_negotiation *peers)
{
	int error;

	/* VHT is a 5 GHz amendment, and the band must support it. */
	if (band != WLAN_BAND_5GHZ)
		return;
	if ((caps->flags & WLAN_BAND_CAP_VHT) == 0U)
		return;

	/* Both VHT elements must parse. */
	error = wlan_ht_peer_vht_parse(&access_point->vht_capabilities, &peers->vht);
	if (error != 0)
		return;
	error = wlan_ht_vht_operation_parse(&access_point->vht_operation, &peers->vht_operation);
	if (error != 0)
		return;

	/* The access point's VHT is usable. */
	peers->have_vht = 1U;
}

/* Parses the access point's HE elements, for a band that supports HE. */
static void
ht_peers_parse_he(
	const struct wlan_radio_band_capabilities *caps,
	const struct wlan_ht_elements *access_point,
	struct ht_negotiation *peers)
{
	int error;

	/* The band must support HE. */
	if ((caps->flags & WLAN_BAND_CAP_HE) == 0U)
		return;

	/* Both HE elements must parse. */
	error = wlan_ht_peer_he_parse(&access_point->he_capabilities, &peers->he);
	if (error != 0)
		return;
	error = wlan_ht_he_operation_parse(&access_point->he_operation, &peers->he_operation);
	if (error != 0)
		return;

	/* The access point's HE is usable. */
	peers->have_he = 1U;
}

/*
 * Fills the legacy part of a link: the rates, the channel and "nothing
 * else".
 *
 * Every field of the link is cleared first; the MCS maps then say that no
 * stream is supported, and the width is 20 MHz on the primary channel.
 */
static void
ht_link_legacy_fill(
	unsigned band,
	const struct wlan_ht_elements *access_point,
	uint8_t channel,
	struct wlan_link_capabilities *link)
{
	uint16_t rates;

	/* Starts from a link with every field zero. */
	kern_memset(link, 0, sizeof(*link));

	/* Collects the access point's legacy rates; the 5 GHz band has no CCK. */
	rates = ht_legacy_rates_from(&access_point->supported_rates);
	rates = (uint16_t)(rates | ht_legacy_rates_from(&access_point->extended_rates));
	if (band == WLAN_BAND_5GHZ)
		rates = (uint16_t)(rates & ~LEGACY_RATES_CCK);
	link->legacy_rates = rates;

	/* Places the link on the primary channel at 20 MHz, in legacy mode. */
	link->mode = WLAN_LINK_LEGACY;
	link->width_code = WLAN_LINK_WIDTH_20;
	link->primary_channel = channel;
	link->center_channel = channel;
	link->tx_nss = 1U;

	/* Says that no MCS is available to send with yet. */
	link->vht_tx_mcs_map = MCS_MAP_ALL_NONE;
	link->he_tx_mcs_map_80 = MCS_MAP_ALL_NONE;
	link->he_tx_mcs_map_160 = MCS_MAP_ALL_NONE;
}

/*
 * Takes the access point's QoS parameters into the link.
 *
 * Reports 0 and sets the QoS flag and the four EDCA records when the radio
 * has WMM and the access point's WMM Parameter element parsed, and otherwise
 * an error and leaves the link alone.
 */
static int
ht_link_qos_fill(
	const struct wlan_radio_capabilities *radio,
	const struct wlan_ht_elements *access_point,
	struct wlan_link_capabilities *link)
{
	struct wlan_ht_wmm_parameter parameter;
	unsigned category;
	int error;

	/* A radio without WMM cannot send QoS data. */
	if ((radio->flags & WLAN_RADIO_CAP_WMM) == 0U)
		return ENOENT;

	/* Reads the access point's channel access parameters. */
	error = wlan_ht_wmm_parameter_parse(&access_point->wmm_parameter, &parameter);
	if (error != 0)
		return error;

	/* Copies the parameters of the four access categories. */
	for (category = 0U; category < WLAN_LINK_AC_COUNT; category++)
		link->edca[category] = parameter.edca[category];
	link->flags |= WLAN_LINK_QOS;

	/* Succeeded: the link is a QoS link. */
	return 0;
}

/*
 * Fills the fields an amendment adds to a link: mode, width, coding, MCS and
 * aggregation.
 *
 * mode is HT, VHT or HE, and the peers' flag for it is set.  The link
 * arrives with its legacy fill and QoS; its transmit stream count becomes 0
 * when the intersection leaves this station nothing to send with.
 */
static void
ht_link_amendment_fill(
	const struct wlan_radio_band_capabilities *caps,
	unsigned band,
	const struct ht_negotiation *peers,
	unsigned mode,
	uint8_t channel,
	struct wlan_link_capabilities *link)
{
	/* Names the amendment. */
	link->mode = (uint8_t)mode;

	/* Works out the channel, the coding, the MCS and the aggregation. */
	ht_link_width_fill(caps, band, peers, mode, channel, link);
	ht_link_coding_fill(caps, peers, mode, link);
	ht_link_mcs_fill(caps, peers, mode, link);
	ht_link_aggregation_fill(peers, mode, link);
}

/*
 * Finds the widest channel this station's radio can use, in megahertz.
 *
 * An HT radio uses 40 MHz when its capabilities say so; a radio read for VHT
 * uses 80 MHz, or 160 MHz when its supported channel width set says so.
 */
static unsigned
ht_width_radio_limit(
	const struct wlan_radio_band_capabilities *caps,
	unsigned use_vht)
{
	unsigned width;
	unsigned width_set;

	/* Starts at 20 MHz and adds 40 MHz for an HT radio that supports it. */
	width = WIDTH_MHZ_20;
	if ((caps->ht_capability_info & HT_CAP_INFO_WIDTH_40) != 0U)
		width = WIDTH_MHZ_40;

	/* A VHT radio is at least 80 MHz; the width sets 1 and 2 add 160 MHz. */
	if (use_vht != 0U) {
		width = WIDTH_MHZ_80;
		width_set = (caps->vht_capability_info >> VHT_CAP_INFO_WIDTH_SHIFT) & VHT_CAP_INFO_WIDTH_MASK;
		if (width_set == 1U || width_set == 2U)
			width = WIDTH_MHZ_160;
	}

	/* Reports the radio's widest channel. */
	return width;
}

/*
 * Finds the widest channel the access point operates, in megahertz.
 *
 * old_form is set to 1 when the access point described a 160 MHz channel
 * the older way, with the whole channel's centre in segment 0.  An 80+80 MHz
 * channel counts as 80 MHz.  An access point that says it cannot do 160 MHz
 * in its VHT capabilities is held to 80 MHz however its operation element
 * reads.
 */
static unsigned
ht_width_peer_limit(
	const struct ht_negotiation *peers,
	unsigned use_vht,
	unsigned *old_form)
{
	unsigned width;
	unsigned width_set;
	unsigned gap;
	unsigned segment_0;
	unsigned segment_1;

	/* The HT operation element gives 40 MHz when it names a secondary channel and allows it. */
	*old_form = 0U;
	width = WIDTH_MHZ_20;
	if (peers->ht_operation.wide_allowed != 0U &&
	    (peers->ht_operation.secondary_offset == HT_OP_SECONDARY_ABOVE ||
	     peers->ht_operation.secondary_offset == HT_OP_SECONDARY_BELOW)) {
		width = WIDTH_MHZ_40;
	}

	/* An HT link goes no further. */
	if (use_vht == 0U)
		return width;

	/* The VHT operation element gives a wider channel when its width says so. */
	segment_0 = peers->vht_operation.center_segment_0;
	segment_1 = peers->vht_operation.center_segment_1;
	if (peers->vht_operation.channel_width == VHT_OP_WIDTH_80) {
		/* An 80 MHz channel, or two segments that make it 160 or 80+80. */
		width = WIDTH_MHZ_80;
		if (segment_1 != 0U) {
			if (segment_1 > segment_0)
				gap = segment_1 - segment_0;
			else
				gap = segment_0 - segment_1;
			if (gap == VHT_OP_SEGMENT_GAP_160)
				width = WIDTH_MHZ_160;
		}
	} else if (peers->vht_operation.channel_width == VHT_OP_WIDTH_160_OLD) {
		/* The older form of a 160 MHz channel. */
		width = WIDTH_MHZ_160;
		*old_form = 1U;
	} else if (peers->vht_operation.channel_width == VHT_OP_WIDTH_80_80_OLD) {
		/* The older form of an 80+80 MHz channel, used as 80 MHz. */
		width = WIDTH_MHZ_80;
	}

	/* An access point without 160 MHz capability is held to 80 MHz. */
	width_set = (peers->vht.capability_info >> VHT_CAP_INFO_WIDTH_SHIFT) & VHT_CAP_INFO_WIDTH_MASK;
	if (width == WIDTH_MHZ_160 && width_set == 0U)
		width = WIDTH_MHZ_80;

	/* Reports the access point's widest channel. */
	return width;
}

/*
 * Finds the centre channel of a link of the given width, or 0 when the
 * access point's elements do not give one.
 *
 * A 20 MHz channel is centred on the primary channel, a 40 MHz one two
 * channel numbers above or below it as the secondary channel lies, an 80 MHz
 * one on segment 0 and a 160 MHz one on segment 1, or on segment 0 in the
 * older form.  An 80 MHz link inside an older-form 160 MHz channel is
 * centred on the half of it that holds the primary channel.
 */
static unsigned
ht_width_center(
	const struct ht_negotiation *peers,
	uint8_t channel,
	unsigned width,
	unsigned old_form)
{
	unsigned segment_0;
	unsigned segment_1;
	unsigned offset;

	/* Takes the centre segments and the secondary channel offset the access point announced. */
	segment_0 = peers->vht_operation.center_segment_0;
	segment_1 = peers->vht_operation.center_segment_1;
	offset = peers->ht_operation.secondary_offset;

	/* Centres a 40 MHz channel two channel numbers from the primary, if there is room. */
	if (width == WIDTH_MHZ_40) {
		if (offset == HT_OP_SECONDARY_ABOVE && channel <= 253U)
			return (unsigned)channel + 2U;
		if (offset == HT_OP_SECONDARY_BELOW && channel >= 3U)
			return (unsigned)channel - 2U;

		/* The secondary channel does not fit the channel numbers. */
		return 0U;
	}

	/* Centres an 80 MHz channel on segment 0, or on the half of an older-form 160 MHz channel. */
	if (width == WIDTH_MHZ_80) {
		if (old_form == 0U)
			return segment_0;
		if (segment_0 < VHT_SEGMENT_HALF_OFFSET)
			return 0U;
		if ((unsigned)channel < segment_0)
			return segment_0 - VHT_SEGMENT_HALF_OFFSET;
		return segment_0 + VHT_SEGMENT_HALF_OFFSET;
	}

	/* Centres a 160 MHz channel on its own centre: segment 0 in the older form, else segment 1. */
	if (width == WIDTH_MHZ_160) {
		if (old_form != 0U)
			return segment_0;
		return segment_1;
	}

	/* Centres a 20 MHz channel on the primary channel. */
	return channel;
}

/* Gives the next narrower channel width in megahertz. */
static unsigned
ht_width_narrower(
	unsigned width)
{
	/* Steps down one width; 20 MHz is the narrowest. */
	if (width == WIDTH_MHZ_160)
		return WIDTH_MHZ_80;
	if (width == WIDTH_MHZ_80)
		return WIDTH_MHZ_40;

	/* 40 MHz steps down to 20 MHz, and 20 MHz stays. */
	return WIDTH_MHZ_20;
}

/* Turns a width in megahertz into the link's width code. */
static uint8_t
ht_width_code(
	unsigned width)
{
	/* Names the code of each width; anything else is 20 MHz. */
	if (width == WIDTH_MHZ_40)
		return WLAN_LINK_WIDTH_40;
	if (width == WIDTH_MHZ_80)
		return WLAN_LINK_WIDTH_80;
	if (width == WIDTH_MHZ_160)
		return WLAN_LINK_WIDTH_160;

	/* 20 MHz. */
	return WLAN_LINK_WIDTH_20;
}

/*
 * Fills the width and the centre channel of a link.
 *
 * The width is the narrower of what the radio and the access point allow,
 * 20 MHz in the 2.4 GHz band whatever either says.  A width whose centre
 * channel the access point's elements do not give falls back to the next
 * narrower one.
 */
static void
ht_link_width_fill(
	const struct wlan_radio_band_capabilities *caps,
	unsigned band,
	const struct ht_negotiation *peers,
	unsigned mode,
	uint8_t channel,
	struct wlan_link_capabilities *link)
{
	unsigned use_vht;
	unsigned radio_limit;
	unsigned peer_limit;
	unsigned old_form;
	unsigned width;
	unsigned center;

	/* The 2.4 GHz band stays at 20 MHz so the 20/40 MHz coexistence rules never apply. */
	width = WIDTH_MHZ_20;
	center = channel;

	/* The 5 GHz band takes the narrower of the two ends' widest channels. */
	if (band == WLAN_BAND_5GHZ) {
		use_vht = ht_link_uses_vht(peers, mode);
		radio_limit = ht_width_radio_limit(caps, use_vht);
		peer_limit = ht_width_peer_limit(peers, use_vht, &old_form);
		width = radio_limit;
		if (peer_limit < width)
			width = peer_limit;

		/* Steps down while the centre of the width is unknown. */
		center = ht_width_center(peers, channel, width, old_form);
		while (width > WIDTH_MHZ_20 && center == 0U) {
			width = ht_width_narrower(width);
			center = ht_width_center(peers, channel, width, old_form);
		}
	}

	/* Records the width and its centre on the link. */
	link->width_code = ht_width_code(width);
	link->center_channel = (uint8_t)center;
}

/*
 * Fills the coding flags of a link: LDPC, STBC and the short guard
 * intervals both ends support.
 *
 * An HT link reads the HT capability bits.  A VHT link, and an HE link whose
 * access point has VHT elements, reads the VHT bits for LDPC, STBC and the
 * 80 and 160 MHz guard intervals, and the HT bits for the 20 and 40 MHz
 * ones.  A guard interval counts only at a width the link reaches.
 */
static void
ht_link_coding_fill(
	const struct wlan_radio_band_capabilities *caps,
	const struct ht_negotiation *peers,
	unsigned mode,
	struct wlan_link_capabilities *link)
{
	unsigned use_vht;
	unsigned our_info;
	unsigned their_info;

	/* Decides which capability fields this link reads. */
	use_vht = ht_link_uses_vht(peers, mode);

	/* Takes LDPC and STBC from the VHT fields when the link has them, from the HT fields otherwise. */
	if (use_vht != 0U)
		ht_link_vht_coding_fill(caps, peers, link);
	else
		ht_link_ht_coding_fill(caps, peers, link);

	/* Reads both ends' HT capabilities, which give the guard intervals up to 40 MHz. */
	our_info = caps->ht_capability_info;
	their_info = peers->ht.capability_info;

	/* The short guard interval at 20 MHz needs both ends. */
	if ((our_info & HT_CAP_INFO_SGI_20) != 0U && (their_info & HT_CAP_INFO_SGI_20) != 0U)
		link->flags |= WLAN_LINK_SGI_20;

	/* The short guard interval at 40 MHz needs both ends and a link that is 40 MHz wide. */
	if (link->width_code >= WLAN_LINK_WIDTH_40 &&
	    (our_info & HT_CAP_INFO_SGI_40) != 0U &&
	    (their_info & HT_CAP_INFO_SGI_40) != 0U) {
		link->flags |= WLAN_LINK_SGI_40;
	}

	/* The short guard interval at 80 MHz comes from the VHT fields of a link that has them. */
	if (use_vht != 0U &&
	    link->width_code >= WLAN_LINK_WIDTH_80 &&
	    (caps->vht_capability_info & VHT_CAP_INFO_SGI_80) != 0U &&
	    (peers->vht.capability_info & VHT_CAP_INFO_SGI_80) != 0U) {
		link->flags |= WLAN_LINK_SGI_80;
	}

	/* The short guard interval at 160 MHz likewise. */
	if (use_vht != 0U &&
	    link->width_code >= WLAN_LINK_WIDTH_160 &&
	    (caps->vht_capability_info & VHT_CAP_INFO_SGI_160) != 0U &&
	    (peers->vht.capability_info & VHT_CAP_INFO_SGI_160) != 0U) {
		link->flags |= WLAN_LINK_SGI_160;
	}
}

/* Sets the LDPC and STBC flags of a link from the HT capability fields of both ends. */
static void
ht_link_ht_coding_fill(
	const struct wlan_radio_band_capabilities *caps,
	const struct ht_negotiation *peers,
	struct wlan_link_capabilities *link)
{
	unsigned our_info;
	unsigned their_info;
	unsigned our_rx_stbc;
	unsigned their_rx_stbc;

	/* Reads both ends' HT capabilities and how many STBC streams each end receives. */
	our_info = caps->ht_capability_info;
	their_info = peers->ht.capability_info;
	our_rx_stbc = (our_info & HT_CAP_INFO_RX_STBC_MASK) >> HT_CAP_INFO_RX_STBC_SHIFT;
	their_rx_stbc = (their_info & HT_CAP_INFO_RX_STBC_MASK) >> HT_CAP_INFO_RX_STBC_SHIFT;

	/* LDPC needs both ends to support it. */
	if ((our_info & HT_CAP_INFO_LDPC) != 0U && (their_info & HT_CAP_INFO_LDPC) != 0U)
		link->flags |= WLAN_LINK_LDPC;

	/* This station sends STBC when it can transmit it and the access point receives it. */
	if ((our_info & HT_CAP_INFO_TX_STBC) != 0U && their_rx_stbc != 0U)
		link->flags |= WLAN_LINK_TX_STBC;

	/* This station receives STBC when it can receive it and the access point transmits it. */
	if ((their_info & HT_CAP_INFO_TX_STBC) != 0U && our_rx_stbc != 0U)
		link->flags |= WLAN_LINK_RX_STBC;
}

/* Sets the LDPC and STBC flags of a link from the VHT capability fields of both ends. */
static void
ht_link_vht_coding_fill(
	const struct wlan_radio_band_capabilities *caps,
	const struct ht_negotiation *peers,
	struct wlan_link_capabilities *link)
{
	unsigned long our_info;
	unsigned long their_info;
	unsigned our_rx_stbc;
	unsigned their_rx_stbc;

	/* Reads both ends' VHT capabilities and how many STBC streams each end receives. */
	our_info = caps->vht_capability_info;
	their_info = peers->vht.capability_info;
	our_rx_stbc = (unsigned)((our_info & VHT_CAP_INFO_RX_STBC_MASK) >> VHT_CAP_INFO_RX_STBC_SHIFT);
	their_rx_stbc = (unsigned)((their_info & VHT_CAP_INFO_RX_STBC_MASK) >> VHT_CAP_INFO_RX_STBC_SHIFT);

	/* LDPC needs both ends to support it. */
	if ((our_info & VHT_CAP_INFO_LDPC) != 0U && (their_info & VHT_CAP_INFO_LDPC) != 0U)
		link->flags |= WLAN_LINK_LDPC;

	/* This station sends STBC when it can transmit it and the access point receives it. */
	if ((our_info & VHT_CAP_INFO_TX_STBC) != 0U && their_rx_stbc != 0U)
		link->flags |= WLAN_LINK_TX_STBC;

	/* This station receives STBC when it can receive it and the access point transmits it. */
	if ((their_info & VHT_CAP_INFO_TX_STBC) != 0U && our_rx_stbc != 0U)
		link->flags |= WLAN_LINK_RX_STBC;
}

/*
 * Fills the MCS this station may send, and the stream count they give.
 *
 * What this station may send is what it can transmit and the access point
 * can receive.  HT intersects the MCS bitmask bytes, VHT and HE the
 * two-bit maps; the HE 160 MHz map is used only at 160 MHz, and only when
 * the access point's PHY capabilities announce 160 MHz maps.  The maps of
 * the amendments other than the link's mode stay "not supported", except the
 * HT bitmask, which every amendment link carries.  An HE link also keeps the
 * access point's HE MAC and PHY capability bytes as they arrived.
 */
static void
ht_link_mcs_fill(
	const struct wlan_radio_band_capabilities *caps,
	const struct ht_negotiation *peers,
	unsigned mode,
	struct wlan_link_capabilities *link)
{
	unsigned stream;
	unsigned streams;

	/* Intersects the HT MCS bitmask of the first two streams. */
	for (stream = 0U; stream < HT_MCS_STREAMS; stream++)
		link->ht_tx_mcs[stream] = (uint8_t)(caps->ht_rx_mcs_bitmask[stream] & peers->ht.rx_mcs_bitmask[stream]);

	/* Counts the streams of the HT bitmask: those with an MCS in common. */
	streams = 0U;
	for (stream = 0U; stream < HT_MCS_STREAMS; stream++) {
		if (link->ht_tx_mcs[stream] != 0U)
			streams++;
	}

	/* A VHT link sends with the VHT map both ends agree on. */
	if (mode == WLAN_LINK_VHT) {
		link->vht_tx_mcs_map = ht_mcs_map_intersect(caps->vht_tx_mcs_map, peers->vht.rx_mcs_map);
		streams = ht_mcs_map_streams(link->vht_tx_mcs_map);
	}

	/* An HE link sends with the HE maps both ends agree on. */
	if (mode == WLAN_LINK_HE) {
		/* Keeps the access point's HE capability bytes for the driver. */
		kern_memcpy(link->he_mac_capabilities, peers->he.mac, sizeof(link->he_mac_capabilities));
		kern_memcpy(link->he_phy_capabilities, peers->he.phy, sizeof(link->he_phy_capabilities));

		link->he_tx_mcs_map_80 = ht_mcs_map_intersect(caps->he_mcs[1], peers->he.mcs[0]);
		streams = ht_mcs_map_streams(link->he_tx_mcs_map_80);

		/* The 160 MHz maps count only at 160 MHz and when the access point announced them. */
		if (link->width_code == WLAN_LINK_WIDTH_160 &&
		    (peers->he.phy[0] & HE_PHY_0_WIDTH_160) != 0U &&
		    peers->he.mcs_count >= 4U) {
			link->he_tx_mcs_map_160 = ht_mcs_map_intersect(caps->he_mcs[3], peers->he.mcs[2]);
		}
	}

	/* Records the number of streams this station can send on. */
	link->tx_nss = (uint8_t)streams;
}

/*
 * Fills the aggregation limits and the operating information the access
 * point announced.
 *
 * The minimum spacing is the HT one.  The A-MPDU length exponent and the
 * largest MPDU come from the VHT capabilities for a link that reads them and
 * from the HT capabilities otherwise.  An HE link also takes the BSS colour
 * and its disabled flag.
 */
static void
ht_link_aggregation_fill(
	const struct ht_negotiation *peers,
	unsigned mode,
	struct wlan_link_capabilities *link)
{
	unsigned use_vht;
	unsigned code;
	unsigned exponent;

	/* Decides which capability fields this link reads. */
	use_vht = ht_link_uses_vht(peers, mode);

	/* Takes the minimum MPDU start spacing and the HT protection from the HT elements. */
	link->mpdu_density_code = (uint8_t)((peers->ht.ampdu_parameters >> HT_CAP_AMPDU_DENSITY_SHIFT) & HT_CAP_AMPDU_DENSITY_MASK);
	link->ht_protection = peers->ht_operation.protection;

	/* Takes the exponent and the largest MPDU from the VHT capabilities, or from HT. */
	if (use_vht != 0U) {
		exponent = (peers->vht.capability_info >> VHT_CAP_INFO_EXPONENT_SHIFT) & VHT_CAP_INFO_EXPONENT_MASK;
		link->ampdu_exponent = (uint8_t)exponent;
		code = (unsigned)(peers->vht.capability_info & VHT_CAP_INFO_MPDU_MASK);
		if (code == 1U)
			link->max_mpdu_length = VHT_MPDU_LENGTH_MEDIUM;
		else if (code == 2U)
			link->max_mpdu_length = VHT_MPDU_LENGTH_LARGE;
		else
			link->max_mpdu_length = VHT_MPDU_LENGTH_SMALL;
	} else {
		link->ampdu_exponent = (uint8_t)(peers->ht.ampdu_parameters & HT_CAP_AMPDU_EXPONENT_MASK);
		if ((peers->ht.capability_info & HT_CAP_INFO_MAX_AMSDU) != 0U)
			link->max_mpdu_length = HT_MPDU_LENGTH_AMSDU_LARGE;
		else
			link->max_mpdu_length = HT_MPDU_LENGTH_AMSDU_SMALL;
	}

	/* An HE link records the access point's BSS colour and whether it is switched off. */
	if (mode == WLAN_LINK_HE) {
		link->he_bss_color = peers->he_operation.bss_color;
		if (peers->he_operation.color_disabled != 0U)
			link->he_flags |= WLAN_LINK_HE_COLOR_DISABLED;
	}
}
