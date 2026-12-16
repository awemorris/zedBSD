/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a Wi-Fi radio can do beyond the legacy rates, and what one
 * association agreed with its access point.
 *
 * A driver that supports the high-throughput amendments (WMM, HT, VHT, HE)
 * and block acknowledgement describes its radio once, in the 802.11 field
 * formats, before the station opens.  The common WLAN layer intersects that
 * description with the access point's elements at every association and
 * hands the result back to the driver, which turns it into firmware
 * commands.  A driver that describes nothing keeps the legacy behaviour:
 * every feature here is opt-in.
 *
 * These are plain data types; no function lives here.  The station entry
 * points that carry them are declared in <kern/net/wlan.h>.
 */

#ifndef KERN_KERN_NET_WLAN_LINK_H
#define KERN_KERN_NET_WLAN_LINK_H

#include <stdint.h>

/* The bands a radio describes, as indexes of its band table. */
#define WLAN_BAND_2GHZ 0U
#define WLAN_BAND_5GHZ 1U
#define WLAN_BAND_COUNT 2U

/* The traffic identifiers a QoS data frame can carry for user data. */
#define WLAN_TID_DATA_COUNT 8U

/* The traffic identifier a frame that is not QoS data is given. */
#define WLAN_TID_NONE 0xffU

/*
 * The amendments one band of a radio supports.
 *
 * VHT is meaningful only on the 5 GHz band.  HE on a band requires HT on the
 * same band, and VHT requires HT.
 */
#define WLAN_BAND_CAP_HT 0x00000001U
#define WLAN_BAND_CAP_VHT 0x00000002U
#define WLAN_BAND_CAP_HE 0x00000004U

/*
 * The features of a radio as a whole.
 *
 * WMM: the radio can send and receive QoS data.
 * TX_BA_HOST: the common layer, not the firmware, starts the block-ack
 * session of the frames this station sends (it sends the ADDBA request).
 * RX_BA: the radio can receive aggregated frames inside a block-ack session
 * the access point starts.
 * REORDER_FIRMWARE: the firmware tells, with every received frame, how far
 * the reorder window may be released; the common layer keeps no timer.
 * TX_DONE: the driver reports the completion of every data frame it
 * accepted exactly once, so the common layer may hold the packet until then.
 * BEACON_FILTER: the firmware watches the beacons of the access point this
 * station is joined to and reports their loss with a link-loss event, so the
 * common layer does not time the beacons out itself.  The radio then need not
 * hand the host every beacon of the joined access point.
 */
#define WLAN_RADIO_CAP_WMM 0x00000001U
#define WLAN_RADIO_CAP_TX_BA_HOST 0x00000002U
#define WLAN_RADIO_CAP_RX_BA 0x00000004U
#define WLAN_RADIO_CAP_REORDER_FIRMWARE 0x00000008U
#define WLAN_RADIO_CAP_TX_DONE 0x00000010U
#define WLAN_RADIO_CAP_BEACON_FILTER 0x00000020U

/*
 * What one band of a radio supports, in the field formats the 802.11
 * capability elements carry.
 *
 * The common layer copies these fields into the HT, VHT and HE Capabilities
 * elements of its association request unchanged, so a driver states exactly
 * what it wants advertised.  he_mcs holds, in order, the receive and the
 * transmit HE-MCS maps of channels up to 80 MHz and then of 160 MHz
 * channels; the 160 MHz pair is zero when the band has no 160 MHz support.
 * An instance is a value: the driver fills it, the common layer copies it.
 */
struct wlan_radio_band_capabilities {
	uint32_t flags;
	uint16_t ht_capability_info;
	uint8_t ht_ampdu_parameters;
	uint8_t ht_tx_mcs_parameters;
	uint8_t ht_rx_mcs_bitmask[10];
	uint16_t ht_rx_highest_mbps;
	uint32_t vht_capability_info;
	uint16_t vht_rx_mcs_map;
	uint16_t vht_tx_mcs_map;
	uint8_t he_mac[6];
	uint8_t he_phy[11];
	uint8_t reserved;
	uint16_t he_mcs[4];
};

/*
 * What a radio can do, given once while its station is down.
 *
 * flags holds WLAN_RADIO_CAP_* and rx_ba_window_max the largest reorder
 * window the radio accepts in a block-ack session it receives.  band is
 * indexed by WLAN_BAND_*.  The common layer copies the whole value, so the
 * driver's own copy may be released as soon as the call returns.
 */
struct wlan_radio_capabilities {
	uint32_t flags;
	uint16_t rx_ba_window_max;
	uint16_t reserved;
	struct wlan_radio_band_capabilities band[WLAN_BAND_COUNT];
};

/* The highest amendment one association uses. */
enum wlan_link_mode {
	WLAN_LINK_LEGACY = 1,
	WLAN_LINK_HT = 2,
	WLAN_LINK_VHT = 3,
	WLAN_LINK_HE = 4
};

/* The channel width of a link, as the code width_code holds. */
#define WLAN_LINK_WIDTH_20 0U
#define WLAN_LINK_WIDTH_40 1U
#define WLAN_LINK_WIDTH_80 2U
#define WLAN_LINK_WIDTH_160 3U

/*
 * The features both ends of one association support.
 *
 * QOS: the access point sent a WMM Parameter element, so data is QoS data.
 * LDPC, TX_STBC and RX_STBC: the coding both ends support.  SGI_*: short
 * guard interval at that width.
 */
#define WLAN_LINK_QOS 0x00000001U
#define WLAN_LINK_LDPC 0x00000002U
#define WLAN_LINK_TX_STBC 0x00000004U
#ifndef KERN_HEADER_DRIVER_ONLY
/* Receive STBC flag; kernel only. */
#define WLAN_LINK_RX_STBC 0x00000008U
#endif
#define WLAN_LINK_SGI_20 0x00000010U
#define WLAN_LINK_SGI_40 0x00000020U
#define WLAN_LINK_SGI_80 0x00000040U
#define WLAN_LINK_SGI_160 0x00000080U

/*
 * The HE features of a link (he_flags).
 *
 * COLOR_DISABLED: the access point's HE Operation marks its BSS colour as
 * disabled, so frames are not told apart by it.
 */
#define WLAN_LINK_HE_COLOR_DISABLED 0x01U

/* The access categories of the EDCA records, in the order the link holds them. */
#define WLAN_LINK_AC_BE 0U
#define WLAN_LINK_AC_BK 1U
#define WLAN_LINK_AC_VI 2U
#define WLAN_LINK_AC_VO 3U
#define WLAN_LINK_AC_COUNT 4U

/*
 * The channel access parameters of one access category, as the access
 * point's WMM Parameter element announced them.
 *
 * ecw_min and ecw_max are the exponents of the contention window (the window
 * is 2^ecw - 1 slots); txop_32us is the transmit opportunity limit in units
 * of 32 microseconds, zero meaning one frame.
 */
struct wlan_link_edca {
	uint8_t aifsn;
	uint8_t ecw_min;
	uint8_t ecw_max;
	uint8_t reserved;
	uint16_t txop_32us;
};

/*
 * What one association agreed with the access point.
 *
 * The common layer builds it from the radio's capabilities and the access
 * point's elements when the association succeeds, and the driver copies it
 * into its connection before the association is set up in firmware.  The
 * width and the primary and centre channels describe the channel the access
 * point operates; the driver may narrow it further for regulatory reasons.
 * The transmit MCS fields are what this station may send: the intersection of
 * its own transmit support and the access point's receive support.
 * legacy_rates holds the access point's legacy rates as bits 0-11 in the
 * order 1, 2, 5.5, 11, 6, 9, 12, 18, 24, 36, 48 and 54 Mbit/s.
 * ampdu_exponent and mpdu_density_code are the access point's receive limits:
 * the exponent in the encoding of the VHT Capabilities Information field
 * when the link reads the access point's VHT capabilities (a VHT link, and
 * an HE link of an access point that sent them), else of the HT A-MPDU
 * Parameters field, and the minimum spacing always of the HT field.
 * he_bss_color is the BSS colour of the access point's HE Operation (0-63)
 * and he_flags holds WLAN_LINK_HE_* bits.  he_mac_capabilities and
 * he_phy_capabilities are the access point's HE MAC and PHY Capabilities
 * Information fields exactly as its HE Capabilities element carried them
 * (zero unless mode is WLAN_LINK_HE); a driver whose firmware keeps a peer
 * record (LDPC, DCM, STBC, packet extension, A-MPDU length) gives them to
 * it.  An instance is a value owned by the connection that produced it.
 */
struct wlan_link_capabilities {
	uint32_t flags;
	uint8_t mode;
	uint8_t width_code;
	uint8_t primary_channel;
	uint8_t center_channel;
	uint8_t tx_nss;
	uint8_t ampdu_exponent;
	uint8_t mpdu_density_code;
	uint8_t ht_protection;
	uint16_t legacy_rates;
	uint16_t max_mpdu_length;
	uint8_t ht_tx_mcs[2];
	uint16_t vht_tx_mcs_map;
	uint16_t he_tx_mcs_map_80;
	uint16_t he_tx_mcs_map_160;
	uint8_t he_bss_color;
	uint8_t he_flags;
	uint8_t he_mac_capabilities[6];
	uint8_t he_phy_capabilities[11];
	uint8_t reserved_he;
	struct wlan_link_edca edca[WLAN_LINK_AC_COUNT];
};

/*
 * The outcomes a driver reports for a block-ack request of the common layer.
 *
 * PREPARED: the driver has stopped and emptied the queue of the traffic
 * identifier and reports the sequence number the session starts at.
 * OPERATIONAL: the firmware now aggregates the traffic identifier.
 * STOPPED: the session is torn down in firmware.
 * FAILED: the request could not be carried out; the error says why.
 */
enum wlan_ba_report {
	WLAN_BA_PREPARED = 1,
	WLAN_BA_OPERATIONAL = 2,
	WLAN_BA_STOPPED = 3,
	WLAN_BA_FAILED = 4
};

#endif
