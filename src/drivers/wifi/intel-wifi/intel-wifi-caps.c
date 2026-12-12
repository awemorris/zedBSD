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
 * Beamformee is not announced.  HE is not described: the driver does not set
 * up an HE link.
 *
 * The radio flags follow the firmware: WMM and receive block-ack always;
 * host-started transmit sessions when the host chooses rates, the
 * firmware's reorder word when the firmware reorders, and transmit
 * completion when the driver reports every frame.
 */

#include "intel-wifi-caps.h"
#include <kern/kcrt.h>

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

/* The largest reorder window this driver accepts in a receive session. */
#define CAPS_RX_BA_WINDOW 64U

/* The most spatial streams this driver describes. */
#define CAPS_STREAMS_MAX 2U

static unsigned caps_stream_count(uint8_t chain_mask, uint8_t mimo_disabled);
static void caps_band_ht(struct wlan_radio_band_capabilities *band, unsigned band_index, unsigned rx_streams, unsigned tx_streams);
static void caps_band_vht(struct wlan_radio_band_capabilities *band, uint16_t max_width_mhz, unsigned rx_streams, unsigned tx_streams);
static uint16_t caps_vht_map(unsigned streams);

/*
 * Builds the description of a radio for the common WLAN layer.
 *
 * Reports INVALID for a missing argument or NVM, a width other than 80 or
 * 160 MHz, a module without a chain, or a firmware that both starts its own
 * transmit sessions and leaves them to the host; UNSUPPORTED when the NVM
 * enables no band.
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

	/* Succeeded: publishes the description. */
	*capabilities = built;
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
