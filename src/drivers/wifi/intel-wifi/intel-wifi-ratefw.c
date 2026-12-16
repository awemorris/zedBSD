/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware rate control: the configuration and the rate-change
 * notification of the images that choose rates themselves.
 *
 * The configuration is built in two ways.  Before the link's capabilities
 * are known, or for a link without HT, it offers only the access point's
 * legacy rates at 20 MHz.  From the link's capabilities it offers the
 * link's mode, the MCS each stream may use, short guard interval where both
 * ends allow it, and LDPC and STBC where both ends support them.  An HE
 * link offers no short guard interval (the firmware picks the guard
 * interval and LTF size) and takes STBC and LDPC also from the access
 * point's HE PHY capabilities.  Until the link is authorized the width
 * stays 20 MHz; the driver sends the configuration again with the link's
 * width once it is.  A-MSDU is never offered (the maximum MPDU length
 * stays 0).
 *
 * For VHT and HE the MCS set of a stream is every MCS up to the highest the
 * link's map allows; for HT it is the bitmap of the link's MCS set.
 *
 * The notification carries the rate as a word of the newer format; the
 * decoder turns it into the common rate description, which the driver logs.
 */

#include "intel-wifi-ratefw.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/net/wlan-link.h>

#include <stdint.h>

/*
 * The layout of the configuration command (28 bytes).
 *
 * Byte 0 is the station, 1-3 are reserved (0), 4 is the largest channel
 * width code, 5 the mode, 6 the transmit chains, 7 the bitmap of widths
 * that allow the short guard interval (bit n for width code n), 8-9 the
 * flags, 10-11 the allowed legacy rates (bit 0-11), 12-23 the MCS sets as
 * six 16-bit values (stream 1 for the three width groups, then stream 2),
 * 24-25 the largest MPDU length for A-MSDU and 26-27 the TXOP limit.  Every
 * multi-byte field is little endian.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (struct iwl_tlc_config_cmd_v4, enum iwl_tlc_mng_cfg_flags).
 */
#define RATEFW_CONFIG_STATION_OFFSET 0U
#define RATEFW_CONFIG_WIDTH_OFFSET 4U
#define RATEFW_CONFIG_MODE_OFFSET 5U
#define RATEFW_CONFIG_CHAINS_OFFSET 6U
#define RATEFW_CONFIG_SHORT_GI_OFFSET 7U
#define RATEFW_CONFIG_FLAGS_OFFSET 8U
#define RATEFW_CONFIG_LEGACY_OFFSET 10U
#define RATEFW_CONFIG_MCS_OFFSET 12U
#define RATEFW_CONFIG_MPDU_OFFSET 24U
#define RATEFW_CONFIG_TXOP_OFFSET 26U
#define RATEFW_CONFIG_FLAGS_MASK 0x001fU
#define RATEFW_CONFIG_LEGACY_MASK 0x0fffU
#define RATEFW_CONFIG_CHAINS_MASK 0x03U

/*
 * The layout of the configuration command of the core 107 images (44 bytes).
 *
 * Bytes 0-3 are the station mask (bit n for station n), 4-7 the PHY context
 * id, byte 8 is the largest channel width code, 9 the mode, 10 the transmit
 * chains, 11 the bitmap of widths that allow the short guard interval, 12-13
 * the flags, 14-15 the allowed legacy rates, 16-39 the MCS sets as six
 * 32-bit values (stream 1 for the three width groups, then stream 2),
 * 40-41 the largest MPDU length for A-MSDU and 42-43 the TXOP limit.  Every
 * multi-byte field is little endian.
 *
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (struct iwl_tlc_config_cmd, version 6).
 */
#define RATEFW_CONFIG_V6_STATION_MASK_OFFSET 0U
#define RATEFW_CONFIG_V6_PHY_OFFSET 4U
#define RATEFW_CONFIG_V6_WIDTH_OFFSET 8U
#define RATEFW_CONFIG_V6_MODE_OFFSET 9U
#define RATEFW_CONFIG_V6_CHAINS_OFFSET 10U
#define RATEFW_CONFIG_V6_SHORT_GI_OFFSET 11U
#define RATEFW_CONFIG_V6_FLAGS_OFFSET 12U
#define RATEFW_CONFIG_V6_LEGACY_OFFSET 14U
#define RATEFW_CONFIG_V6_MCS_OFFSET 16U
#define RATEFW_CONFIG_V6_MPDU_OFFSET 40U
#define RATEFW_CONFIG_V6_TXOP_OFFSET 42U
#define RATEFW_CONFIG_V6_STATION_MAX 31U

/*
 * The layout of the rate-change notification (20 bytes).
 *
 * Byte 0 is the station, 1-3 are reserved, 4-7 the flags, 8-11 the rate
 * word, 12-15 the largest A-MSDU size and 16-19 the bitmap of TIDs that
 * allow A-MSDU.  Every field is little endian.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (struct iwl_tlc_update_notif).
 */
#define RATEFW_NOTICE_STATION_OFFSET 0U
#define RATEFW_NOTICE_FLAGS_OFFSET 4U
#define RATEFW_NOTICE_RATE_OFFSET 8U
#define RATEFW_NOTICE_AMSDU_SIZE_OFFSET 12U
#define RATEFW_NOTICE_AMSDU_ENABLED_OFFSET 16U

/*
 * The MCS bitmaps the link's maps allow.
 *
 * A VHT map gives two bits per stream (0: MCS 0-7, 1: MCS 0-8, 2: MCS 0-9,
 * 3: none) and an HE map two bits per stream (0: MCS 0-7, 1: MCS 0-9,
 * 2: MCS 0-11, 3: none).  The sets here are those MCS ranges as bitmaps with
 * every bit up to the highest MCS set.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * rs-fw.c (rs_fw_vht_highest_rx_mcs_index, rs_fw_he_ieee80211_mcs_to_rs_mcs)
 * give the same ranges for the map codes; IEEE Std 802.11-2020 (VHT-MCS Map
 * and HE-MCS Map subfields; section number unverified).
 */
#define RATEFW_MCS_0_TO_7 0x00ffU
#define RATEFW_MCS_0_TO_8 0x01ffU
#define RATEFW_MCS_0_TO_9 0x03ffU
#define RATEFW_MCS_0_TO_11 0x0fffU
#define RATEFW_MAP_NONE 3U

/*
 * The layout of the rate word of the newer format, version 2.
 *
 * Bits 8-10 name the modulation (0 CCK, 1 OFDM, 2 HT, 3 VHT, 4 HE).  For
 * CCK and OFDM bits 0-2 are the rate index; for HT bits 0-2 are the MCS,
 * for VHT and HE bits 0-3, and bit 4 says two streams.  Bits 11-13 are the
 * channel width, 14-15 the antennas, bit 16 LDPC, bit 17 STBC, bits 20-22
 * the guard interval (and, for HE, the LTF size) and bits 23-24 the HE
 * frame type.
 *
 * For HT and VHT bit 20 alone selects the guard interval (0: 800 ns,
 * 1: 400 ns).  For HE the code in bits 20-22 depends on the frame type:
 * single-user (type 0) and extended single-user (type 1) use 0: 1xLTF+0.8,
 * 1: 2xLTF+0.8, 2: 2xLTF+1.6, 3: 4xLTF+3.2, 4: 4xLTF+0.8 (microseconds);
 * multi-user (type 2) 0: 4xLTF+0.8, 1: 2xLTF+0.8, 2: 2xLTF+1.6,
 * 3: 4xLTF+3.2; trigger-based (type 3) 0: 1xLTF+1.6, 1: 2xLTF+1.6,
 * 2: 4xLTF+3.2.  The two single-user codes 3 and 4 are separate codes of
 * this format version: the short guard interval of the single-user 4xLTF
 * is code 4, not a flag in bit 13 as in the older format.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * rs.h (RATE_MCS_MOD_TYPE_*, RATE_LEGACY_RATE_MSK, RATE_HT_MCS_CODE_MSK,
 * RATE_MCS_NSS_MSK_V2, RATE_MCS_CHAN_WIDTH_*, RATE_MCS_ANT_*,
 * RATE_MCS_LDPC_*, RATE_MCS_STBC_*, RATE_MCS_HE_GI_LTF_MSK,
 * RATE_MCS_SGI_*, RATE_MCS_HE_TYPE_*, RATE_MCS_HE_SU_4_LTF,
 * RATE_MCS_HE_SU_4_LTF_08_GI).
 */
#define RATEWORD_MODULATION_SHIFT 8U
#define RATEWORD_MODULATION_MASK 0x7U
#define RATEWORD_MODULATION_CCK 0U
#define RATEWORD_MODULATION_OFDM 1U
#define RATEWORD_MODULATION_HT 2U
#define RATEWORD_MODULATION_VHT 3U
#define RATEWORD_MODULATION_HE 4U
#define RATEWORD_LEGACY_MASK 0x07UL
#define RATEWORD_HT_MCS_MASK 0x07UL
#define RATEWORD_MCS_MASK 0x0fUL
#define RATEWORD_TWO_STREAMS 0x10UL
#define RATEWORD_WIDTH_SHIFT 11U
#define RATEWORD_WIDTH_MASK 0x7U
#define RATEWORD_WIDTH_MAX 3U
#define RATEWORD_ANTENNA_SHIFT 14U
#define RATEWORD_ANTENNA_MASK 0x3U
#define RATEWORD_LDPC 0x00010000UL
#define RATEWORD_STBC 0x00020000UL
#define RATEWORD_GUARD_SHIFT 20U
#define RATEWORD_GUARD_MASK 0x7U
#define RATEWORD_HE_TYPE_SHIFT 23U
#define RATEWORD_HE_TYPE_MASK 0x3U
#define RATEWORD_VHT_MCS_MAX 9U
#define RATEWORD_HE_MCS_MAX 11U

/* Takes the MCS bitmap of one stream from a two-bit-per-stream map. */
static uint16_t ratefw_map_vht(uint16_t map, unsigned stream);

/* Takes the HE MCS bitmap of one stream from a two-bit-per-stream map. */
static uint16_t ratefw_map_he(uint16_t map, unsigned stream);

/* Reads the guard interval and LTF size of an HE rate word; reports a result. */
static int ratefw_decode_he_guard(uint32_t word, struct intel_wifi_rate *rate);

/* Works out the flags of an HE link: STBC and LDPC, never DCM or STBC at 160 MHz. */
static uint16_t ratefw_he_flags(const struct wlan_link_capabilities *link, uint8_t chains);

/* Stores a 16-bit little endian value. */
static void ratefw_put_le16(uint8_t *bytes, uint16_t value);

/* Stores a 32-bit little endian value. */
static void ratefw_put_le32(uint8_t *bytes, uint32_t value);

/* Writes the configuration in the 44-byte layout of version 6. */
static void ratefw_encode_v6(const struct intel_wifi_ratefw_config *config, uint8_t *payload);

/* Reads a 32-bit little endian value. */
static uint32_t ratefw_get_le32(const uint8_t *bytes);

/*
 * Checks that an image speaks the firmware rate control this module
 * encodes.
 *
 * Reports UNSUPPORTED when the image leaves rate control to the host or
 * lists another layout of the command (4 or 6) or the notification (3 or 4).
 */
int
drv_intel_wifi_ratefw_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing description. */
	if (api == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses an image that does not leave the rate to the firmware. */
	if (api->rate_control != INTEL_WIFI_RATE_CONTROL_FIRMWARE)
		return INTEL_WIFI_RATEFW_UNSUPPORTED;

	/* Refuses another layout of the configuration command. */
	if (api->ratefw_config_layout != INTEL_WIFI_RATEFW_CONFIG_LAYOUT &&
	    api->ratefw_config_layout != INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT) {
		return INTEL_WIFI_RATEFW_UNSUPPORTED;
	}

	/* Refuses another layout of the rate-change notification. */
	if (api->ratefw_notice_layout != INTEL_WIFI_RATEFW_NOTICE_LAYOUT &&
	    api->ratefw_notice_layout != INTEL_WIFI_RATEFW_NOTICE_V4_LAYOUT) {
		return INTEL_WIFI_RATEFW_UNSUPPORTED;
	}

	/* Succeeded: the image speaks the layouts this module encodes. */
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Builds a configuration that offers only legacy rates at 20 MHz.
 *
 * Reports INVALID when no legacy rate is given or the chains are empty.
 */
int
drv_intel_wifi_ratefw_config_legacy(
	uint8_t station,
	uint16_t legacy_rates,
	uint8_t chains,
	struct intel_wifi_ratefw_config *config)
{
	/* Refuses a missing destination. */
	if (config == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses a rate set that is empty or names a rate beyond the twelve. */
	if ((legacy_rates & RATEFW_CONFIG_LEGACY_MASK) == 0U)
		return INTEL_WIFI_RATEFW_INVALID;
	if ((legacy_rates & ~RATEFW_CONFIG_LEGACY_MASK) != 0U)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses transmit chains that are empty or name a third chain. */
	if (chains == 0U || (chains & ~RATEFW_CONFIG_CHAINS_MASK) != 0U)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Fills the configuration: legacy mode at 20 MHz and nothing else. */
	kern_memset(config, 0, sizeof(*config));
	config->station = station;
	config->max_width = INTEL_WIFI_RATEFW_WIDTH_20;
	config->mode = INTEL_WIFI_RATEFW_MODE_LEGACY;
	config->chains = chains;
	config->legacy_rates = legacy_rates;

	/* Succeeded: the configuration offers the legacy rates only. */
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Builds the configuration of one link.
 *
 * authorized selects the link's own width; before authorization the width
 * is 20 MHz.  A single chain limits the MCS sets to one stream.  Reports
 * INVALID for a link mode or width code out of range.
 */
int
drv_intel_wifi_ratefw_config_from_link(
	const struct wlan_link_capabilities *link,
	uint8_t station,
	uint8_t chains,
	uint8_t authorized,
	struct intel_wifi_ratefw_config *config)
{
	struct intel_wifi_ratefw_config built;
	unsigned chain_count;
	unsigned streams;
	unsigned stream;
	unsigned width;
	unsigned wide_groups;
	uint16_t mask;
	int result;

	/* Refuses missing arguments. */
	if (link == NULL || config == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* A link without HT is configured as legacy rates only. */
	if (link->mode == WLAN_LINK_LEGACY) {
		result = drv_intel_wifi_ratefw_config_legacy(station,
							     link->legacy_rates,
							     chains,
							     config);
		if (result != INTEL_WIFI_RATEFW_OK)
			return result;

		/* Succeeded: the legacy configuration. */
		return INTEL_WIFI_RATEFW_OK;
	}

	/* Refuses a mode no amendment has and a width code beyond 160 MHz. */
	if (link->mode != WLAN_LINK_HT &&
	    link->mode != WLAN_LINK_VHT &&
	    link->mode != WLAN_LINK_HE) {
		return INTEL_WIFI_RATEFW_INVALID;
	}
	if (link->width_code > INTEL_WIFI_RATEFW_WIDTH_160)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses transmit chains that are empty or name a third chain. */
	if (chains == 0U || (chains & ~RATEFW_CONFIG_CHAINS_MASK) != 0U)
		return INTEL_WIFI_RATEFW_INVALID;

	/*
	 * Works out the number of streams: the most the link sends, the most
	 * the chains can carry, and the two the command has room for.
	 */
	chain_count = 0U;
	if ((chains & INTEL_WIFI_RATEFW_CHAIN_A) != 0U)
		chain_count++;
	if ((chains & INTEL_WIFI_RATEFW_CHAIN_B) != 0U)
		chain_count++;
	streams = link->tx_nss;
	if (streams > chain_count)
		streams = chain_count;
	if (streams > INTEL_WIFI_RATEFW_STREAMS)
		streams = INTEL_WIFI_RATEFW_STREAMS;

	/* Refuses a link that sends no stream, which would offer no MCS. */
	if (streams == 0U)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Starts from an empty configuration and fills the fixed fields. */
	kern_memset(&built, 0, sizeof(built));
	built.station = station;
	built.chains = chains;
	built.legacy_rates = link->legacy_rates;

	/* Chooses the width: 20 MHz until the link is authorized. */
	width = INTEL_WIFI_RATEFW_WIDTH_20;
	if (authorized != 0U)
		width = link->width_code;
	built.max_width = (uint8_t)width;

	/* Names the amendment. */
	if (link->mode == WLAN_LINK_HT)
		built.mode = INTEL_WIFI_RATEFW_MODE_HT;
	else if (link->mode == WLAN_LINK_VHT)
		built.mode = INTEL_WIFI_RATEFW_MODE_VHT;
	else
		built.mode = INTEL_WIFI_RATEFW_MODE_HE;

	/*
	 * Offers the coding both ends support.  An HE link leaves the guard
	 * interval and LTF size to the firmware, so it offers no short guard
	 * interval bit.
	 */
	if (link->mode == WLAN_LINK_HE) {
		built.flags = ratefw_he_flags(link, chains);
		built.short_gi_widths = 0U;
	} else {
		if ((link->flags & WLAN_LINK_TX_STBC) != 0U)
			built.flags |= INTEL_WIFI_RATEFW_FLAG_STBC;
		if ((link->flags & WLAN_LINK_LDPC) != 0U)
			built.flags |= INTEL_WIFI_RATEFW_FLAG_LDPC;

		/*
		 * Offers the short guard interval at the widths the link
		 * allows, never at a width above the configured one.
		 */
		if ((link->flags & WLAN_LINK_SGI_20) != 0U)
			built.short_gi_widths |= 0x01U;
		if ((link->flags & WLAN_LINK_SGI_40) != 0U)
			built.short_gi_widths |= 0x02U;
		if ((link->flags & WLAN_LINK_SGI_80) != 0U)
			built.short_gi_widths |= 0x04U;
		if ((link->flags & WLAN_LINK_SGI_160) != 0U)
			built.short_gi_widths |= 0x08U;
		mask = (uint16_t)((1U << (width + 1U)) - 1U);
		built.short_gi_widths = (uint8_t)(built.short_gi_widths & mask);
	}

	/*
	 * Fills the MCS sets of the streams in use.  The 160 MHz group is
	 * only offered when the configured width is 160 MHz.
	 */
	wide_groups = 0U;
	if (width == INTEL_WIFI_RATEFW_WIDTH_160)
		wide_groups = 1U;
	for (stream = 0U; stream < streams; stream++) {
		if (link->mode == WLAN_LINK_HT) {
			built.mcs_rates[stream][0] = link->ht_tx_mcs[stream];
		} else if (link->mode == WLAN_LINK_VHT) {
			built.mcs_rates[stream][0] = ratefw_map_vht(link->vht_tx_mcs_map, stream);
			if (wide_groups != 0U)
				built.mcs_rates[stream][1] = built.mcs_rates[stream][0];
		} else {
			built.mcs_rates[stream][0] = ratefw_map_he(link->he_tx_mcs_map_80, stream);
			if (wide_groups != 0U)
				built.mcs_rates[stream][1] = ratefw_map_he(link->he_tx_mcs_map_160, stream);
		}
	}

	/* Succeeded: the configuration of the link. */
	*config = built;
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Names the layout of the image to a built configuration: the layout the
 * image lists, and under layout 6 the PHY context of the station's link.
 */
int
drv_intel_wifi_ratefw_config_layout_set(
	const struct intel_wifi_fw_api *api,
	uint8_t phy_id,
	struct intel_wifi_ratefw_config *config)
{
	uint8_t layout;

	/* Refuses missing arguments. */
	if (api == NULL || config == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Names the layout; 0 is layout 4. */
	layout = api->ratefw_config_layout;
	if (layout == 0U)
		layout = INTEL_WIFI_RATEFW_CONFIG_LAYOUT;
	if (layout != INTEL_WIFI_RATEFW_CONFIG_LAYOUT &&
	    layout != INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT) {
		return INTEL_WIFI_RATEFW_UNSUPPORTED;
	}

	/* Succeeded: only layout 6 carries the PHY context. */
	config->layout = layout;
	config->phy_id = 0U;
	if (layout == INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT)
		config->phy_id = phy_id;
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Encodes a configuration into a command payload.
 *
 * The layout is the configuration's layout (0 is read as layout 4): layout 4
 * is 28 bytes, layout 6 is 44 bytes with the station mask and the PHY id.
 * Reports TRUNCATED when capacity is below the layout's size and INVALID for
 * a layout this module does not encode, a code out of range, or, in layout
 * 6, a station above 31 that no mask bit names.
 */
int
drv_intel_wifi_ratefw_config_encode(
	const struct intel_wifi_ratefw_config *config,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	unsigned stream;
	unsigned group;
	unsigned offset;
	size_t size;
	uint8_t layout;

	/* Refuses missing arguments. */
	if (config == NULL || payload == NULL || length == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Names the layout (0 is layout 4) and refuses one not encoded here. */
	layout = config->layout;
	if (layout == 0U)
		layout = INTEL_WIFI_RATEFW_CONFIG_LAYOUT;
	if (layout == INTEL_WIFI_RATEFW_CONFIG_LAYOUT)
		size = INTEL_WIFI_RATEFW_CONFIG_SIZE;
	else if (layout == INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT)
		size = INTEL_WIFI_RATEFW_CONFIG_V6_SIZE;
	else
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses a buffer too small, writing nothing. */
	if (capacity < size)
		return INTEL_WIFI_RATEFW_TRUNCATED;

	/* Refuses codes the command does not define. */
	if (config->max_width > INTEL_WIFI_RATEFW_WIDTH_160)
		return INTEL_WIFI_RATEFW_INVALID;
	if (config->mode > INTEL_WIFI_RATEFW_MODE_HE)
		return INTEL_WIFI_RATEFW_INVALID;
	if (config->chains == 0U || config->chains > 3U)
		return INTEL_WIFI_RATEFW_INVALID;
	if ((config->flags & ~RATEFW_CONFIG_FLAGS_MASK) != 0U)
		return INTEL_WIFI_RATEFW_INVALID;
	if ((config->legacy_rates & ~RATEFW_CONFIG_LEGACY_MASK) != 0U)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses a station the 32-bit mask of layout 6 cannot name. */
	if (layout == INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT &&
	    config->station > RATEFW_CONFIG_V6_STATION_MAX) {
		return INTEL_WIFI_RATEFW_INVALID;
	}

	/* Writes the 44 bytes of layout 6. */
	if (layout == INTEL_WIFI_RATEFW_CONFIG_V6_LAYOUT) {
		ratefw_encode_v6(config, payload);

		/* Succeeded: the command is 44 bytes long. */
		*length = INTEL_WIFI_RATEFW_CONFIG_V6_SIZE;
		return INTEL_WIFI_RATEFW_OK;
	}

	/* Clears the payload so the reserved bytes are zero. */
	kern_memset(payload, 0, INTEL_WIFI_RATEFW_CONFIG_SIZE);

	/* Writes the single-byte fields. */
	payload[RATEFW_CONFIG_STATION_OFFSET] = config->station;
	payload[RATEFW_CONFIG_WIDTH_OFFSET] = config->max_width;
	payload[RATEFW_CONFIG_MODE_OFFSET] = config->mode;
	payload[RATEFW_CONFIG_CHAINS_OFFSET] = config->chains;
	payload[RATEFW_CONFIG_SHORT_GI_OFFSET] = config->short_gi_widths;

	/* Writes the flags and the legacy rates. */
	ratefw_put_le16(payload + RATEFW_CONFIG_FLAGS_OFFSET, config->flags);
	ratefw_put_le16(payload + RATEFW_CONFIG_LEGACY_OFFSET, config->legacy_rates);

	/* Writes the MCS sets, stream by stream and width group by width group. */
	offset = RATEFW_CONFIG_MCS_OFFSET;
	for (stream = 0U; stream < INTEL_WIFI_RATEFW_STREAMS; stream++) {
		for (group = 0U; group < INTEL_WIFI_RATEFW_WIDTH_GROUPS; group++) {
			ratefw_put_le16(payload + offset, config->mcs_rates[stream][group]);
			offset += 2U;
		}
	}

	/* Writes the A-MSDU and TXOP limits. */
	ratefw_put_le16(payload + RATEFW_CONFIG_MPDU_OFFSET, config->max_mpdu_length);
	ratefw_put_le16(payload + RATEFW_CONFIG_TXOP_OFFSET, config->max_txop);

	/* Succeeded: the command is 28 bytes long. */
	*length = INTEL_WIFI_RATEFW_CONFIG_SIZE;
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Decodes a rate-change notification.
 *
 * Reports INVALID for a message of another group or opcode and TRUNCATED
 * for a payload shorter than INTEL_WIFI_RATEFW_NOTICE_SIZE.  A rate word the
 * decoder does not know leaves rate_valid clear rather than failing.  When
 * the message's version is INTEL_WIFI_RATEFW_NOTICE_V4_LAYOUT the rate word
 * is converted from format 3 to format 2 and rate_word holds the converted
 * word; any other version decodes the word as it is.
 */
int
drv_intel_wifi_ratefw_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_ratefw_notice *notice)
{
	struct intel_wifi_ratefw_notice decoded;
	int result;

	/* Refuses missing arguments. */
	if (message == NULL || notice == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses a message that is not the rate-change notification. */
	if (message->group != INTEL_WIFI_RATEFW_GROUP)
		return INTEL_WIFI_RATEFW_INVALID;
	if (message->opcode != INTEL_WIFI_RATEFW_NOTICE_OPCODE)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Refuses a missing or short payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_RATEFW_INVALID;
	if (message->payload_length < INTEL_WIFI_RATEFW_NOTICE_SIZE)
		return INTEL_WIFI_RATEFW_TRUNCATED;

	/* Reads the fields of the notification. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.station = message->payload[RATEFW_NOTICE_STATION_OFFSET];
	decoded.flags = ratefw_get_le32(message->payload + RATEFW_NOTICE_FLAGS_OFFSET);
	decoded.rate_word = ratefw_get_le32(message->payload + RATEFW_NOTICE_RATE_OFFSET);

	/*
	 * Version 4 carries the rate in format 3; the decoder reads format 2,
	 * so the word is converted first and the converted word is kept.  Any
	 * other version is read as it is.
	 */
	if (message->version == INTEL_WIFI_RATEFW_NOTICE_V4_LAYOUT) {
		decoded.rate_word = drv_intel_wifi_rate_to_v2(decoded.rate_word,
							      INTEL_WIFI_RATE_WORD_FORMAT_V3);
	}
	decoded.amsdu_size = ratefw_get_le32(message->payload + RATEFW_NOTICE_AMSDU_SIZE_OFFSET);
	decoded.amsdu_enabled = ratefw_get_le32(message->payload + RATEFW_NOTICE_AMSDU_ENABLED_OFFSET);

	/*
	 * Decodes the rate.  A word the decoder does not know is not a failure
	 * of the notification: the raw word stays for the log.
	 */
	result = drv_intel_wifi_ratefw_rate_decode(decoded.rate_word, &decoded.rate);
	if (result == INTEL_WIFI_RATEFW_OK) {
		decoded.rate_valid = 1U;
	} else {
		kern_memset(&decoded.rate, 0, sizeof(decoded.rate));
		decoded.rate_valid = 0U;
	}

	/* Succeeded: the notification. */
	*notice = decoded;
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * Decodes a rate word of the newer format, version 2.
 *
 * Reports MALFORMED for an unknown modulation or an MCS out of range.
 */
int
drv_intel_wifi_ratefw_rate_decode(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	struct intel_wifi_rate decoded;
	unsigned modulation;
	unsigned index;
	unsigned width;
	int result;

	/* Refuses a missing destination. */
	if (rate == NULL)
		return INTEL_WIFI_RATEFW_INVALID;

	/* Takes the modulation and refuses one this module does not know. */
	modulation = (unsigned)((word >> RATEWORD_MODULATION_SHIFT) & RATEWORD_MODULATION_MASK);
	if (modulation > RATEWORD_MODULATION_HE)
		return INTEL_WIFI_RATEFW_MALFORMED;

	/* Starts with the fields every modulation has. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.antennas = (uint8_t)((word >> RATEWORD_ANTENNA_SHIFT) & RATEWORD_ANTENNA_MASK);
	decoded.guard_ns = 800U;

	/* Decodes a CCK or OFDM rate by its index. */
	if (modulation == RATEWORD_MODULATION_CCK) {
		index = (unsigned)(word & RATEWORD_LEGACY_MASK);
		if (index >= INTEL_WIFI_RATE_LEGACY_FIRST_OFDM)
			return INTEL_WIFI_RATEFW_MALFORMED;
		decoded.kind = INTEL_WIFI_RATE_CCK;
		decoded.legacy_index = (uint8_t)index;

		/* Succeeded: a CCK rate. */
		*rate = decoded;
		return INTEL_WIFI_RATEFW_OK;
	}
	if (modulation == RATEWORD_MODULATION_OFDM) {
		index = (unsigned)(word & RATEWORD_LEGACY_MASK);
		decoded.kind = INTEL_WIFI_RATE_OFDM;
		decoded.legacy_index = (uint8_t)(INTEL_WIFI_RATE_LEGACY_FIRST_OFDM + index);

		/* Succeeded: an OFDM rate. */
		*rate = decoded;
		return INTEL_WIFI_RATEFW_OK;
	}

	/* Takes the channel width and refuses 320 MHz and the codes above it. */
	width = (unsigned)((word >> RATEWORD_WIDTH_SHIFT) & RATEWORD_WIDTH_MASK);
	if (width > RATEWORD_WIDTH_MAX)
		return INTEL_WIFI_RATEFW_MALFORMED;
	decoded.width = (uint8_t)width;

	/* Takes the stream count and the coding. */
	decoded.nss = 1U;
	if ((word & RATEWORD_TWO_STREAMS) != 0U)
		decoded.nss = 2U;
	if ((word & RATEWORD_LDPC) != 0U)
		decoded.ldpc = 1U;
	if ((word & RATEWORD_STBC) != 0U)
		decoded.stbc = 1U;

	/* Takes the MCS and the guard interval of the modulation. */
	if (modulation == RATEWORD_MODULATION_HT) {
		decoded.kind = INTEL_WIFI_RATE_HT;
		decoded.mcs = (uint8_t)(word & RATEWORD_HT_MCS_MASK);
		if (((word >> RATEWORD_GUARD_SHIFT) & 1U) != 0U)
			decoded.guard_ns = 400U;
	} else if (modulation == RATEWORD_MODULATION_VHT) {
		decoded.kind = INTEL_WIFI_RATE_VHT;
		decoded.mcs = (uint8_t)(word & RATEWORD_MCS_MASK);
		if (decoded.mcs > RATEWORD_VHT_MCS_MAX)
			return INTEL_WIFI_RATEFW_MALFORMED;
		if (((word >> RATEWORD_GUARD_SHIFT) & 1U) != 0U)
			decoded.guard_ns = 400U;
	} else {
		decoded.kind = INTEL_WIFI_RATE_HE;
		decoded.mcs = (uint8_t)(word & RATEWORD_MCS_MASK);
		if (decoded.mcs > RATEWORD_HE_MCS_MAX)
			return INTEL_WIFI_RATEFW_MALFORMED;
		result = ratefw_decode_he_guard(word, &decoded);
		if (result != INTEL_WIFI_RATEFW_OK)
			return result;
	}

	/* Succeeded: an HT, VHT or HE rate. */
	*rate = decoded;
	return INTEL_WIFI_RATEFW_OK;
}

/* Takes the MCS bitmap of one stream from a two-bit-per-stream map. */
static uint16_t
ratefw_map_vht(
	uint16_t map,
	unsigned stream)
{
	unsigned code;

	/* Reads the stream's two bits and names the MCS range they allow. */
	code = (unsigned)((map >> (2U * stream)) & 3U);
	if (code == 0U)
		return RATEFW_MCS_0_TO_7;
	if (code == 1U)
		return RATEFW_MCS_0_TO_8;
	if (code == 2U)
		return RATEFW_MCS_0_TO_9;

	/* Reports that the stream carries no VHT rate. */
	return 0U;
}

/* Takes the HE MCS bitmap of one stream from a two-bit-per-stream map. */
static uint16_t
ratefw_map_he(
	uint16_t map,
	unsigned stream)
{
	unsigned code;

	/* Reads the stream's two bits and names the MCS range they allow. */
	code = (unsigned)((map >> (2U * stream)) & 3U);
	if (code == 0U)
		return RATEFW_MCS_0_TO_7;
	if (code == 1U)
		return RATEFW_MCS_0_TO_9;
	if (code == 2U)
		return RATEFW_MCS_0_TO_11;

	/* Reports that the stream carries no HE rate. */
	return 0U;
}

/* Reads the guard interval and LTF size of an HE rate word; reports a result. */
static int
ratefw_decode_he_guard(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	unsigned code;
	unsigned type;
	unsigned ltf;
	unsigned guard;

	/* Takes the guard and LTF code and the frame type that gives it meaning. */
	code = (unsigned)((word >> RATEWORD_GUARD_SHIFT) & RATEWORD_GUARD_MASK);
	type = (unsigned)((word >> RATEWORD_HE_TYPE_SHIFT) & RATEWORD_HE_TYPE_MASK);

	/* Looks the code up for the frame type. */
	ltf = 0U;
	guard = 0U;
	if (type == 0U || type == 1U) {
		/* Single-user and extended single-user frames. */
		if (code == 0U) {
			ltf = 1U;
			guard = 800U;
		} else if (code == 1U) {
			ltf = 2U;
			guard = 800U;
		} else if (code == 2U) {
			ltf = 2U;
			guard = 1600U;
		} else if (code == 3U) {
			ltf = 4U;
			guard = 3200U;
		} else if (code == 4U) {
			ltf = 4U;
			guard = 800U;
		}
	} else if (type == 2U) {
		/* Multi-user frames. */
		if (code == 0U) {
			ltf = 4U;
			guard = 800U;
		} else if (code == 1U) {
			ltf = 2U;
			guard = 800U;
		} else if (code == 2U) {
			ltf = 2U;
			guard = 1600U;
		} else if (code == 3U) {
			ltf = 4U;
			guard = 3200U;
		}
	} else {
		/* Trigger-based frames. */
		if (code == 0U) {
			ltf = 1U;
			guard = 1600U;
		} else if (code == 1U) {
			ltf = 2U;
			guard = 1600U;
		} else if (code == 2U) {
			ltf = 4U;
			guard = 3200U;
		}
	}

	/* Refuses a code the frame type does not define. */
	if (guard == 0U)
		return INTEL_WIFI_RATEFW_MALFORMED;

	/* Succeeded: the guard interval and the LTF size. */
	rate->guard_ns = (uint16_t)guard;
	rate->he_ltf = (uint8_t)ltf;
	return INTEL_WIFI_RATEFW_OK;
}

/*
 * The bits of the access point's HE PHY Capabilities the flags read.
 *
 * Values referenced: Linux 7.2 include/linux/ieee80211-he.h
 * (IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD,
 * IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ).
 */
#define RATEFW_HE_PHY_LDPC_BYTE 1U
#define RATEFW_HE_PHY_LDPC_BIT 0x20U
#define RATEFW_HE_PHY_STBC_BYTE 2U
#define RATEFW_HE_PHY_STBC_BIT 0x08U

/*
 * Works out the flags of an HE link.
 *
 * STBC needs both chains and either the common HT/VHT STBC of the link or
 * the access point's HE STBC reception at 80 MHz and below.  LDPC is
 * offered when the link has it or the access point's HE PHY decodes it.
 * STBC at 160 MHz and DCM are never offered: the radio does not claim them.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * rs-fw.c (rs_fw_get_config_flags: STBC needs two chains, LDPC from the
 * HT, VHT and HE capabilities; rs_fw_sgi_cw_support gives an HE station no
 * short guard interval).
 */
static uint16_t
ratefw_he_flags(
	const struct wlan_link_capabilities *link,
	uint8_t chains)
{
	uint16_t flags;

	flags = 0U;

	/* STBC: two chains, and the link or the access point's HE reception. */
	if ((chains & INTEL_WIFI_RATEFW_CHAIN_A) != 0U &&
	    (chains & INTEL_WIFI_RATEFW_CHAIN_B) != 0U &&
	    ((link->flags & WLAN_LINK_TX_STBC) != 0U ||
	     (link->he_phy_capabilities[RATEFW_HE_PHY_STBC_BYTE] & RATEFW_HE_PHY_STBC_BIT) != 0U)) {
		flags |= INTEL_WIFI_RATEFW_FLAG_STBC;
	}

	/* LDPC: the link or the access point's HE PHY. */
	if ((link->flags & WLAN_LINK_LDPC) != 0U ||
	    (link->he_phy_capabilities[RATEFW_HE_PHY_LDPC_BYTE] & RATEFW_HE_PHY_LDPC_BIT) != 0U) {
		flags |= INTEL_WIFI_RATEFW_FLAG_LDPC;
	}

	/* Succeeded: the flags of the HE link. */
	return flags;
}

/* Stores a 16-bit little endian value. */
static void
ratefw_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
}

/* Stores a 32-bit little endian value. */
static void
ratefw_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)((value >> 8) & 0xffU);
	bytes[2] = (uint8_t)((value >> 16) & 0xffU);
	bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}

/*
 * Writes the configuration in the 44-byte layout of version 6.
 *
 * The station mask is 1 << station (the caller has checked the station is
 * at most 31); the MCS sets are the 16-bit sets widened to 32 bits.
 */
static void
ratefw_encode_v6(
	const struct intel_wifi_ratefw_config *config,
	uint8_t *payload)
{
	unsigned stream;
	unsigned group;
	unsigned offset;

	/* Clears the payload so the reserved bytes are zero. */
	kern_memset(payload, 0, INTEL_WIFI_RATEFW_CONFIG_V6_SIZE);

	/* Writes the station mask and the PHY id. */
	ratefw_put_le32(payload + RATEFW_CONFIG_V6_STATION_MASK_OFFSET,
			(uint32_t)1U << config->station);
	ratefw_put_le32(payload + RATEFW_CONFIG_V6_PHY_OFFSET, (uint32_t)config->phy_id);

	/* Writes the single-byte fields. */
	payload[RATEFW_CONFIG_V6_WIDTH_OFFSET] = config->max_width;
	payload[RATEFW_CONFIG_V6_MODE_OFFSET] = config->mode;
	payload[RATEFW_CONFIG_V6_CHAINS_OFFSET] = config->chains;
	payload[RATEFW_CONFIG_V6_SHORT_GI_OFFSET] = config->short_gi_widths;

	/* Writes the flags and the legacy rates. */
	ratefw_put_le16(payload + RATEFW_CONFIG_V6_FLAGS_OFFSET, config->flags);
	ratefw_put_le16(payload + RATEFW_CONFIG_V6_LEGACY_OFFSET, config->legacy_rates);

	/* Writes the MCS sets as 32-bit words, stream by stream. */
	offset = RATEFW_CONFIG_V6_MCS_OFFSET;
	for (stream = 0U; stream < INTEL_WIFI_RATEFW_STREAMS; stream++) {
		for (group = 0U; group < INTEL_WIFI_RATEFW_WIDTH_GROUPS; group++) {
			ratefw_put_le32(payload + offset, (uint32_t)config->mcs_rates[stream][group]);
			offset += 4U;
		}
	}

	/* Writes the A-MSDU and TXOP limits. */
	ratefw_put_le16(payload + RATEFW_CONFIG_V6_MPDU_OFFSET, config->max_mpdu_length);
	ratefw_put_le16(payload + RATEFW_CONFIG_V6_TXOP_OFFSET, config->max_txop);
}

/* Reads a 32-bit little endian value. */
static uint32_t
ratefw_get_le32(
	const uint8_t *bytes)
{
	uint32_t value;

	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the assembled value. */
	return value;
}
