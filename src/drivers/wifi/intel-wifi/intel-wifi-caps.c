/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi radio capabilities.
 *
 * Every band the NVM enables gets HT when the module allows 802.11n, and the
 * 5 GHz band gets VHT when it also allows 802.11ac.  The MCS sets cover one
 * or two streams as the chains and the MIMO setting allow.  The 2.4 GHz band
 * announces 20 MHz only, so the 20/40 MHz coexistence rules never apply.
 * VHT announces 160 MHz only when the adapter supports it.  Receive A-MSDU
 * stays at the smallest size, because a receive buffer holds 4 KiB.
 * Beamformee is not announced.  HE is described only when the driver asks
 * for it and the NVM allows 802.11ax: on each band that has HT, with the
 * channel width the band allows, LDPC, STBC and MCS 0-11 for the streams
 * the chains allow, and none of beamforming, dual carrier modulation, the
 * optional OFDMA features or the HE control field.
 *
 * The radio flags follow the firmware: WMM and receive block-ack always;
 * host-started transmit sessions when the host chooses rates, the
 * firmware's reorder word when the firmware reorders, and transmit
 * completion when the driver reports every frame.
 */

#include "intel-wifi-caps.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/net/wlan-link.h>

#include <stdint.h>

/*
 * The fields of the HT Capabilities element this driver announces.
 *
 * HT Capabilities Information: LDPC coding (bit 0), the 20/40 MHz channel
 * width set (bit 1), SM power save in bits 2-3 (3: disabled, both chains
 * always receive), short guard interval at 20 MHz (bit 5) and at 40 MHz
 * (bit 6), transmit STBC (bit 7), and receive STBC in bits 8-9 (1: one
 * spatial stream).  Bit 11 stays clear: the largest A-MSDU received is
 * 3839 bytes.
 *
 * A-MPDU Parameters: the maximum A-MPDU length exponent in bits 0-1
 * (3: 65535 bytes) and the minimum MPDU start spacing in bits 2-4 (5:
 * 4 microseconds).
 *
 * Supported MCS Set: bit 0 of the transmit parameters says the transmit
 * MCS set is defined, and bit 1 that it differs from the receive set, with
 * the number of transmit streams minus one in bits 2-3.  The highest
 * receive rate is 72 Mbit/s per stream at 20 MHz and 150 Mbit/s per stream
 * at 40 MHz (MCS 7 with the short guard interval).
 *
 * Values referenced: IEEE Std 802.11-2020 (section numbers unverified)
 * (HT Capabilities element: HT Capabilities Information, A-MPDU Parameters
 * and Supported MCS Set fields).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-utils.c
 * (iwl_init_ht_hw_capab: the coding, STBC, A-MPDU length and spacing and
 * the highest rates per stream).
 */
#define CAPS_HT_LDPC 0x0001U
#define CAPS_HT_WIDTH_40 0x0002U
#define CAPS_HT_SM_POWER_SAVE_DISABLED 0x000cU
#define CAPS_HT_SHORT_GI_20 0x0020U
#define CAPS_HT_SHORT_GI_40 0x0040U
#define CAPS_HT_TX_STBC 0x0080U
#define CAPS_HT_RX_STBC_ONE 0x0100U
#define CAPS_HT_AMPDU_PARAMETERS 0x17U
#define CAPS_HT_TX_MCS_DEFINED 0x01U
#define CAPS_HT_TX_MCS_DIFFERENT 0x02U
#define CAPS_HT_TX_STREAMS_SHIFT 2U
#define CAPS_HT_HIGHEST_MBPS_20 72U
#define CAPS_HT_HIGHEST_MBPS_40 150U

/*
 * The fields of the VHT Capabilities element this driver announces.
 *
 * VHT Capabilities Information: the maximum MPDU length in bits 0-1 stays 0
 * (3895 bytes), the supported channel width set in bits 2-3 is 1 for
 * 160 MHz, receive LDPC (bit 4), short guard interval at 80 MHz (bit 5) and
 * at 160 MHz (bit 6), transmit STBC (bit 7), receive STBC in bits 8-10
 * (1: one spatial stream), the maximum A-MPDU length exponent in bits 23-25
 * (7: 1048575 bytes), and the receive and transmit antenna pattern
 * consistency in bits 28 and 29.
 *
 * VHT MCS map: two bits per number of spatial streams, from one stream in
 * bits 0-1: 2 for MCS 0-9 and 3 for not supported.
 *
 * Values referenced: IEEE Std 802.11-2020 (section numbers unverified)
 * (VHT Capabilities element: VHT Capabilities Information and Supported
 * VHT-MCS and NSS Set fields).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c
 * (iwl_init_vht_hw_capab: the guard intervals, STBC, LDPC, the A-MPDU
 * length exponent, the MCS map and when the antenna pattern bits are set).
 */
#define CAPS_VHT_WIDTH_160 0x00000004U
#define CAPS_VHT_RX_LDPC 0x00000010U
#define CAPS_VHT_SHORT_GI_80 0x00000020U
#define CAPS_VHT_SHORT_GI_160 0x00000040U
#define CAPS_VHT_TX_STBC 0x00000080U
#define CAPS_VHT_RX_STBC_ONE 0x00000100U
#define CAPS_VHT_AMPDU_EXPONENT_MAX 0x03800000U
#define CAPS_VHT_RX_ANTENNA_PATTERN 0x10000000U
#define CAPS_VHT_TX_ANTENNA_PATTERN 0x20000000U
#define CAPS_VHT_MCS_0_9 2U
#define CAPS_VHT_MCS_NONE 3U

/*
 * The fields of the HE Capabilities element this driver announces.
 *
 * HE MAC Capabilities: the trigger frame MAC padding duration in bits 2-3
 * of byte 1 (2: 16 microseconds).  Every other MAC capability stays clear,
 * so the HE control field, the OFDMA features and the A-MSDU in A-MPDU are
 * not announced.
 *
 * HE PHY Capabilities byte 0 (channel width set): bit 2 for 40 and 80 MHz
 * in the 5 GHz band and bit 3 for 160 MHz.  The 2.4 GHz band announces no
 * width bit (20 MHz only).  Byte 1: device class A (bit 4) and LDPC coding
 * in the payload (bit 5).  Byte 2: NDP with 4x HE-LTF and 3.2 microsecond
 * guard interval (bit 1), transmit STBC at 80 MHz or less (bit 2) and
 * receive STBC at 80 MHz or less (bit 3).  Byte 9: the nominal packet
 * padding in bits 6-7 (2: 16 microseconds).  Bytes 3 to 8 and 10 stay
 * clear: no beamforming, dual carrier modulation or PPE thresholds.
 *
 * HE-MCS map: two bits per number of spatial streams, from one stream in
 * bits 0-1: 2 for MCS 0-11 and 3 for not supported.
 *
 * Values referenced: IEEE Std 802.11ax-2021 (section numbers unverified)
 * (HE Capabilities element: HE MAC Capabilities Information, HE PHY
 * Capabilities Information and Supported HE-MCS And NSS Set fields).
 * Values referenced: Linux 7.2 include/linux/ieee80211-he.h
 * (IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_16US,
 * IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G and _160MHZ_IN_5G,
 * IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A and _LDPC_CODING_IN_PAYLOAD,
 * IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US, _STBC_TX_UNDER_80MHZ and
 * _STBC_RX_UNDER_80MHZ, IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US).
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (iwl_iftype_cap for
 * the station and iwl_nvm_fixup_sband_iftd: the width bits of each band and
 * the transmit STBC of a two stream radio).
 */
#define CAPS_HE_MAC1_TF_PADDING_16US 0x08U
#define CAPS_HE_PHY0_WIDTH_80_5G 0x04U
#define CAPS_HE_PHY0_WIDTH_160_5G 0x08U
#define CAPS_HE_PHY1_DEVICE_CLASS_A 0x10U
#define CAPS_HE_PHY1_LDPC 0x20U
#define CAPS_HE_PHY2_NDP_4X_LTF 0x02U
#define CAPS_HE_PHY2_TX_STBC_80 0x04U
#define CAPS_HE_PHY2_RX_STBC_80 0x08U
#define CAPS_HE_PHY9_PADDING_16US 0x80U
#define CAPS_HE_MCS_0_11 2U
#define CAPS_HE_MCS_NONE 3U

/* The largest reorder window this driver accepts in a receive session. */
#define CAPS_RX_BA_WINDOW 64U

/* The most spatial streams this driver describes. */
#define CAPS_STREAMS_MAX 2U

/*
 * The bits of a 5 GHz channel word of the NVM or of the country answer that
 * decide the widths a link may run at: the channel may be used at all
 * (bit 0), active scanning is allowed (bit 3, else the channel is passive),
 * radar detection is required (bit 4), indoor use only (bit 5), and the
 * channel may be part of a 40, 80 or 160 MHz channel (bits 9, 10, 11).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.h (enum
 * iwl_nvm_channel_flags: the valid, active, radar, indoor-only and
 * 40, 80 and 160 MHz flags).
 */
#define CAPS_CHANNEL_USABLE 0x00000001U
#define CAPS_CHANNEL_ACTIVE 0x00000008U
#define CAPS_CHANNEL_RADAR 0x00000010U
#define CAPS_CHANNEL_INDOOR 0x00000020U
#define CAPS_CHANNEL_WIDTH_40 0x00000200U
#define CAPS_CHANNEL_WIDTH_80 0x00000400U
#define CAPS_CHANNEL_WIDTH_160 0x00000800U

/*
 * The bits of the country answer's capability word that allow a width in
 * the whole regulatory domain, in the layout of answer version 6 (the
 * version this driver accepts): 160 MHz (bit 3), 80 MHz (bit 4) and
 * 40 MHz (bit 8).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (enum
 * iwl_reg_capa_flags_v2 and iwl_get_reg_capa for versions 6 and 7).
 */
#define CAPS_DOMAIN_WIDTH_160 0x0008U
#define CAPS_DOMAIN_WIDTH_80 0x0010U
#define CAPS_DOMAIN_WIDTH_40 0x0100U

/* The channel numbers of two neighbouring 20 MHz channels differ by four. */
#define CAPS_CHANNEL_STEP 4

static unsigned caps_stream_count(uint8_t chain_mask, uint8_t mimo_disabled);
static int caps_regulatory_block_allowed(const struct intel_wifi_caps_regulatory_input *input, unsigned width_code, int center, uint8_t *limit_channel, uint8_t *limit_reason);
static void caps_band_ht(struct wlan_radio_band_capabilities *band, unsigned band_index, unsigned rx_streams, unsigned tx_streams);
static void caps_band_vht(struct wlan_radio_band_capabilities *band, uint16_t max_width_mhz, unsigned rx_streams, unsigned tx_streams);
static uint16_t caps_vht_map(unsigned streams);
static void caps_band_he(struct wlan_radio_band_capabilities *band, unsigned band_index, uint16_t max_width_mhz, unsigned rx_streams, unsigned tx_streams);
static uint16_t caps_he_map(unsigned streams);

/*
 * Builds the description of a radio for the common WLAN layer.
 *
 * Reports INVALID for a missing argument or NVM, a width other than 80 or
 * 160 MHz, a module without a chain, a request for HE that is neither 0 nor
 * 1, or a firmware that both starts its own transmit sessions and leaves
 * them to the host; UNSUPPORTED when the NVM enables no band.
 */
int
drv_intel_wifi_caps_build(
	const struct intel_wifi_caps_input *input,
	struct wlan_radio_capabilities *capabilities)
{
	const struct intel_wifi_protocol_nvm *nvm;
	struct wlan_radio_capabilities built;
	unsigned rx_streams;
	unsigned tx_streams;

	/* Refuses missing arguments. */
	if (input == NULL || capabilities == NULL || input->nvm == NULL)
		return INTEL_WIFI_CAPS_INVALID;
	nvm = input->nvm;

	/* Refuses a width this driver does not describe. */
	if (input->max_width_mhz != 80U && input->max_width_mhz != 160U)
		return INTEL_WIFI_CAPS_INVALID;

	/* Refuses transmit sessions owned by both the firmware and the host. */
	if (input->firmware_rate_control != 0U && input->host_tx_blockack != 0U)
		return INTEL_WIFI_CAPS_INVALID;

	/* Refuses an HE request that is neither yes nor no. */
	if (input->describe_he > 1U)
		return INTEL_WIFI_CAPS_INVALID;

	/* Refuses a module that enables no band. */
	if (nvm->band_24_enabled == 0U && nvm->band_52_enabled == 0U)
		return INTEL_WIFI_CAPS_UNSUPPORTED;

	/* Counts the streams each direction can carry. */
	rx_streams = caps_stream_count(nvm->rx_chain_mask, nvm->mimo_disabled);
	tx_streams = caps_stream_count(nvm->tx_chain_mask, nvm->mimo_disabled);

	/* Refuses a module without a receive or a transmit chain. */
	if (rx_streams == 0U || tx_streams == 0U)
		return INTEL_WIFI_CAPS_INVALID;

	/*
	 * WMM and receive block-ack sessions are always offered; the other
	 * flags follow the firmware and the driver.
	 */
	kern_memset(&built, 0, sizeof(built));
	built.flags = WLAN_RADIO_CAP_WMM | WLAN_RADIO_CAP_RX_BA;
	built.rx_ba_window_max = CAPS_RX_BA_WINDOW;
	if (input->host_tx_blockack != 0U)
		built.flags |= WLAN_RADIO_CAP_TX_BA_HOST;
	if (input->firmware_reorder != 0U)
		built.flags |= WLAN_RADIO_CAP_REORDER_FIRMWARE;
	if (input->tx_done != 0U)
		built.flags |= WLAN_RADIO_CAP_TX_DONE;

	/* Describes HT on the 2.4 GHz band when the module allows 802.11n. */
	if (nvm->band_24_enabled != 0U && nvm->standard_11n != 0U) {
		caps_band_ht(&built.band[WLAN_BAND_2GHZ], WLAN_BAND_2GHZ,
			     rx_streams, tx_streams);
	}

	/*
	 * Describes HT on the 5 GHz band, and VHT on top of it when the module
	 * also allows 802.11ac.
	 */
	if (nvm->band_52_enabled != 0U && nvm->standard_11n != 0U) {
		caps_band_ht(&built.band[WLAN_BAND_5GHZ], WLAN_BAND_5GHZ,
			     rx_streams, tx_streams);
		if (nvm->standard_11ac != 0U) {
			caps_band_vht(&built.band[WLAN_BAND_5GHZ],
				      input->max_width_mhz, rx_streams,
				      tx_streams);
		}
	}

	/*
	 * Describes HE on every band that has HT when the driver asks and the
	 * module allows 802.11ax.
	 */
	if (input->describe_he != 0U && nvm->standard_11ax != 0U) {
		if ((built.band[WLAN_BAND_2GHZ].flags & WLAN_BAND_CAP_HT) != 0U) {
			caps_band_he(&built.band[WLAN_BAND_2GHZ], WLAN_BAND_2GHZ,
				     input->max_width_mhz, rx_streams,
				     tx_streams);
		}
		if ((built.band[WLAN_BAND_5GHZ].flags & WLAN_BAND_CAP_HT) != 0U) {
			caps_band_he(&built.band[WLAN_BAND_5GHZ], WLAN_BAND_5GHZ,
				     input->max_width_mhz, rx_streams,
				     tx_streams);
		}
	}

	/* Succeeded: publishes the description. */
	*capabilities = built;
	return INTEL_WIFI_CAPS_OK;
}

/*
 * Decides the widest width a link may run at from the regulatory words.
 *
 * Every 20 MHz sub-channel the link covers must be in the table, usable,
 * carry the bit of the width asked, and the regulatory domain must allow
 * that width at all.  A width that is not allowed halves the channel to the
 * half that holds the primary channel, down to 20 MHz, which is always
 * kept.  Reports INVALID for a missing argument, a width code out of range
 * or a table without its arrays.
 */
int
drv_intel_wifi_caps_regulatory_width(
	const struct intel_wifi_caps_regulatory_input *input,
	struct intel_wifi_caps_regulatory_output *output)
{
	struct intel_wifi_caps_regulatory_output decided;
	unsigned width_code;
	int center;
	int allowed;
	uint8_t limit_channel;
	uint8_t limit_reason;

	/* Refuses missing arguments and a table without its arrays. */
	if (input == NULL || output == NULL)
		return INTEL_WIFI_CAPS_INVALID;
	if (input->count != 0U && (input->channels == NULL || input->words == NULL))
		return INTEL_WIFI_CAPS_INVALID;

	/* Refuses a width code that names no width. */
	if (input->width_code > WLAN_LINK_WIDTH_160)
		return INTEL_WIFI_CAPS_INVALID;

	/* Starts from the link the association agreed. */
	kern_memset(&decided, 0, sizeof(decided));
	width_code = input->width_code;
	center = (int)input->center_channel;
	limit_channel = 0U;
	limit_reason = INTEL_WIFI_CAPS_REGULATORY_NONE;

	/*
	 * Halves the channel until every sub-channel it covers allows its
	 * width.  The first block that fails names the sub-channel the log
	 * reports.
	 */
	while (width_code > WLAN_LINK_WIDTH_20) {
		allowed = caps_regulatory_block_allowed(input, width_code, center,
							&limit_channel,
							&limit_reason);
		if (allowed != 0)
			break;

		/* Keeps the cause of the first refusal only. */
		if (decided.limit_reason == INTEL_WIFI_CAPS_REGULATORY_NONE) {
			decided.limit_channel = limit_channel;
			decided.limit_reason = limit_reason;
		}

		/*
		 * Moves the centre to the half that holds the primary channel:
		 * by a quarter of the old width, in channel numbers.
		 */
		if (width_code == WLAN_LINK_WIDTH_40) {
			center = (int)input->primary_channel;
		} else if (input->primary_channel < center) {
			center -= (int)(2U << (width_code - 1U));
		} else {
			center += (int)(2U << (width_code - 1U));
		}
		width_code--;
	}

	/* Publishes the width, its centre and what limited it. */
	decided.width_code = (uint8_t)width_code;
	decided.center_channel = (uint8_t)center;
	*output = decided;
	return INTEL_WIFI_CAPS_OK;
}

/*
 * Counts the usable 5 GHz channels by what the log reports about them.
 *
 * Reports INVALID for a missing argument.
 */
int
drv_intel_wifi_caps_regulatory_summarize(
	const uint32_t *words,
	size_t count,
	struct intel_wifi_caps_regulatory_summary *summary)
{
	struct intel_wifi_caps_regulatory_summary counted;
	size_t index;
	uint32_t word;

	/* Refuses missing arguments. */
	if (summary == NULL || (count != 0U && words == NULL))
		return INTEL_WIFI_CAPS_INVALID;

	/* Counts every usable channel by its flags. */
	kern_memset(&counted, 0, sizeof(counted));
	for (index = 0U; index < count; index++) {
		word = words[index];
		if ((word & CAPS_CHANNEL_USABLE) == 0U)
			continue;

		counted.usable++;
		if ((word & CAPS_CHANNEL_ACTIVE) != 0U) {
			counted.active++;
		} else {
			counted.passive++;
		}
		if ((word & CAPS_CHANNEL_RADAR) != 0U)
			counted.radar++;
		if ((word & CAPS_CHANNEL_INDOOR) != 0U)
			counted.indoor++;
	}

	/* Succeeded: publishes the counts. */
	*summary = counted;
	return INTEL_WIFI_CAPS_OK;
}

/*
 * Counts the spatial streams a chain mask carries: one per chain, at most
 * two, and one when the module disables MIMO.
 */
static unsigned
caps_stream_count(
	uint8_t chain_mask,
	uint8_t mimo_disabled)
{
	unsigned count;

	/* Counts the chains of the two this driver uses. */
	count = 0U;
	if ((chain_mask & 0x01U) != 0U)
		count++;
	if ((chain_mask & 0x02U) != 0U)
		count++;

	/* A module without a chain carries no stream. */
	if (count == 0U)
		return 0U;

	/* A module whose MIMO is disabled sends and receives one stream. */
	if (mimo_disabled != 0U)
		return 1U;

	/* Reports at most the streams this driver describes. */
	if (count > CAPS_STREAMS_MAX)
		return CAPS_STREAMS_MAX;

	/* Reports one stream per chain. */
	return count;
}

/* Fills the HT fields of one band. */
static void
caps_band_ht(
	struct wlan_radio_band_capabilities *band,
	unsigned band_index,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint16_t info;
	uint16_t highest_per_stream;

	/*
	 * Every band gets LDPC, SM power save disabled, the short guard
	 * interval at 20 MHz and receive STBC of one stream.
	 */
	info = CAPS_HT_LDPC |
	       CAPS_HT_SM_POWER_SAVE_DISABLED |
	       CAPS_HT_SHORT_GI_20 |
	       CAPS_HT_RX_STBC_ONE;
	highest_per_stream = CAPS_HT_HIGHEST_MBPS_20;

	/* Transmit STBC needs a second transmit chain. */
	if (tx_streams > 1U)
		info |= CAPS_HT_TX_STBC;

	/* Only the 5 GHz band offers 40 MHz and its short guard interval. */
	if (band_index == WLAN_BAND_5GHZ) {
		info |= CAPS_HT_WIDTH_40 | CAPS_HT_SHORT_GI_40;
		highest_per_stream = CAPS_HT_HIGHEST_MBPS_40;
	}

	/* Describes the coding, the aggregation limits and the receive MCS set. */
	band->flags |= WLAN_BAND_CAP_HT;
	band->ht_capability_info = info;
	band->ht_ampdu_parameters = CAPS_HT_AMPDU_PARAMETERS;
	band->ht_rx_mcs_bitmask[0] = 0xffU;
	if (rx_streams > 1U)
		band->ht_rx_mcs_bitmask[1] = 0xffU;
	band->ht_rx_highest_mbps = (uint16_t)(highest_per_stream * rx_streams);

	/* Describes the transmit MCS set, and its streams when they differ. */
	band->ht_tx_mcs_parameters = CAPS_HT_TX_MCS_DEFINED;
	if (tx_streams != rx_streams) {
		band->ht_tx_mcs_parameters |= CAPS_HT_TX_MCS_DIFFERENT;
		band->ht_tx_mcs_parameters |=
			(uint8_t)((tx_streams - 1U) << CAPS_HT_TX_STREAMS_SHIFT);
	}
}

/* Fills the VHT fields of the 5 GHz band. */
static void
caps_band_vht(
	struct wlan_radio_band_capabilities *band,
	uint16_t max_width_mhz,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint32_t info;

	/*
	 * Every VHT radio here gets receive LDPC, the short guard interval at
	 * 80 MHz, receive STBC of one stream and the largest A-MPDU.
	 */
	info = CAPS_VHT_RX_LDPC |
	       CAPS_VHT_SHORT_GI_80 |
	       CAPS_VHT_RX_STBC_ONE |
	       CAPS_VHT_AMPDU_EXPONENT_MAX;

	/* An adapter that supports 160 MHz announces it and its guard interval. */
	if (max_width_mhz == 160U)
		info |= CAPS_VHT_WIDTH_160 | CAPS_VHT_SHORT_GI_160;

	/*
	 * Transmit STBC needs a second transmit chain; without it the
	 * transmit antenna pattern does not change during an association.
	 */
	if (tx_streams > 1U) {
		info |= CAPS_VHT_TX_STBC;
	} else {
		info |= CAPS_VHT_TX_ANTENNA_PATTERN;
	}

	/* One receive chain keeps the receive antenna pattern as well. */
	if (rx_streams == 1U)
		info |= CAPS_VHT_RX_ANTENNA_PATTERN;

	/* Describes the capabilities and the MCS maps of both directions. */
	band->flags |= WLAN_BAND_CAP_VHT;
	band->vht_capability_info = info;
	band->vht_rx_mcs_map = caps_vht_map(rx_streams);
	band->vht_tx_mcs_map = caps_vht_map(tx_streams);
}

/*
 * Builds a VHT MCS map: MCS 0-9 for each of the streams, not supported for
 * the rest of the eight.
 */
static uint16_t
caps_vht_map(
	unsigned streams)
{
	uint16_t map;
	unsigned stream;

	/* Writes the two bits of each of the eight stream counts. */
	map = 0U;
	for (stream = 0U; stream < 8U; stream++) {
		if (stream < streams) {
			map |= (uint16_t)(CAPS_VHT_MCS_0_9 << (stream * 2U));
		} else {
			map |= (uint16_t)(CAPS_VHT_MCS_NONE << (stream * 2U));
		}
	}

	/* Reports the map. */
	return map;
}

/* Fills the HE fields of one band that already has HT. */
static void
caps_band_he(
	struct wlan_radio_band_capabilities *band,
	unsigned band_index,
	uint16_t max_width_mhz,
	unsigned rx_streams,
	unsigned tx_streams)
{
	uint8_t width;
	uint8_t stbc;

	/*
	 * The 5 GHz band announces 40 and 80 MHz, and 160 MHz when the adapter
	 * supports it; the 2.4 GHz band stays at 20 MHz and announces none.
	 */
	width = 0U;
	if (band_index == WLAN_BAND_5GHZ) {
		width = CAPS_HE_PHY0_WIDTH_80_5G;
		if (max_width_mhz == 160U)
			width |= CAPS_HE_PHY0_WIDTH_160_5G;
	}

	/* Receives STBC always; transmits it when both directions have two streams. */
	stbc = CAPS_HE_PHY2_NDP_4X_LTF | CAPS_HE_PHY2_RX_STBC_80;
	if (rx_streams > 1U && tx_streams > 1U)
		stbc |= CAPS_HE_PHY2_TX_STBC_80;

	/* Describes the padding, the width, the coding and the guard interval. */
	band->flags |= WLAN_BAND_CAP_HE;
	band->he_mac[1] = CAPS_HE_MAC1_TF_PADDING_16US;
	band->he_phy[0] = width;
	band->he_phy[1] = CAPS_HE_PHY1_DEVICE_CLASS_A | CAPS_HE_PHY1_LDPC;
	band->he_phy[2] = stbc;
	band->he_phy[9] = CAPS_HE_PHY9_PADDING_16US;

	/* Describes the MCS maps of 80 MHz and less, and of 160 MHz when announced. */
	band->he_mcs[0] = caps_he_map(rx_streams);
	band->he_mcs[1] = caps_he_map(tx_streams);
	if ((width & CAPS_HE_PHY0_WIDTH_160_5G) != 0U) {
		band->he_mcs[2] = band->he_mcs[0];
		band->he_mcs[3] = band->he_mcs[1];
	}
}

/*
 * Builds an HE-MCS map: MCS 0-11 for each of the streams, not supported for
 * the rest of the eight.
 */
static uint16_t
caps_he_map(
	unsigned streams)
{
	uint16_t map;
	unsigned stream;

	/* Writes the two bits of each of the eight stream counts. */
	map = 0U;
	for (stream = 0U; stream < 8U; stream++) {
		if (stream < streams) {
			map |= (uint16_t)(CAPS_HE_MCS_0_11 << (stream * 2U));
		} else {
			map |= (uint16_t)(CAPS_HE_MCS_NONE << (stream * 2U));
		}
	}

	/* Reports the map. */
	return map;
}

/*
 * Tells whether every 20 MHz sub-channel of a block allows the block's
 * width, and when one does not, which one and why.
 *
 * The block is width_code wide around center; its sub-channels are four
 * channel numbers apart.  The regulatory domain must also allow the width.
 * A channel the table does not list, or one that is not usable, refuses
 * every width above 20 MHz.
 */
static int
caps_regulatory_block_allowed(
	const struct intel_wifi_caps_regulatory_input *input,
	unsigned width_code,
	int center,
	uint8_t *limit_channel,
	uint8_t *limit_reason)
{
	unsigned subchannels;
	unsigned slot;
	size_t index;
	int number;
	int first;
	uint32_t width_bit;
	uint16_t domain_bit;
	int found;

	/* Picks the bit of the width in a channel word and in the domain word. */
	if (width_code == WLAN_LINK_WIDTH_160) {
		width_bit = CAPS_CHANNEL_WIDTH_160;
		domain_bit = CAPS_DOMAIN_WIDTH_160;
	} else if (width_code == WLAN_LINK_WIDTH_80) {
		width_bit = CAPS_CHANNEL_WIDTH_80;
		domain_bit = CAPS_DOMAIN_WIDTH_80;
	} else {
		width_bit = CAPS_CHANNEL_WIDTH_40;
		domain_bit = CAPS_DOMAIN_WIDTH_40;
	}

	/* The domain may forbid the width for every channel. */
	if (input->domain_valid != 0U &&
	    (input->domain_capability & domain_bit) == 0U) {
		*limit_channel = input->primary_channel;
		*limit_reason = INTEL_WIFI_CAPS_REGULATORY_DOMAIN;
		return 0;
	}

	/* Walks the sub-channels from the lowest, four channel numbers apart. */
	subchannels = 1U << width_code;
	first = center - (int)(subchannels - 1U) * (CAPS_CHANNEL_STEP / 2);
	for (slot = 0U; slot < subchannels; slot++) {
		number = first + (int)slot * CAPS_CHANNEL_STEP;

		/* Finds the sub-channel in the table. */
		found = 0;
		for (index = 0U; index < input->count; index++) {
			if ((int)input->channels[index].number == number) {
				found = 1;
				break;
			}
		}

		/* Refuses a sub-channel the table does not list. */
		if (found == 0) {
			*limit_channel = (uint8_t)number;
			*limit_reason = INTEL_WIFI_CAPS_REGULATORY_ABSENT;
			return 0;
		}

		/* Refuses a sub-channel that may not be used. */
		if ((input->words[index] & CAPS_CHANNEL_USABLE) == 0U) {
			*limit_channel = (uint8_t)number;
			*limit_reason = INTEL_WIFI_CAPS_REGULATORY_UNUSABLE;
			return 0;
		}

		/* Refuses a sub-channel that does not take the width. */
		if ((input->words[index] & width_bit) == 0U) {
			*limit_channel = (uint8_t)number;
			*limit_reason = INTEL_WIFI_CAPS_REGULATORY_WIDTH_BIT;
			return 0;
		}
	}

	/* Succeeded: every sub-channel allows the width. */
	return 1;
}
