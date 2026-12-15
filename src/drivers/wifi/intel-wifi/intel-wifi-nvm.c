/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi NVM of the two-image devices: the section reader and the
 * parser (see intel-wifi-nvm.h).
 */

#include "intel-wifi-nvm.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The status an answer carries when a section has no data at the asked
 * offset, which past offset 0 means the section ended on a 2 KiB boundary.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/nvm.c
 * (READ_NVM_CHUNK_NOT_VALID_ADDRESS).
 */
#define IWIFI_NVM_STATUS_NO_DATA	1U

/*
 * The word offsets the parser reads (16-bit words from the section start):
 * the version and the address count in the SW section, the radio
 * configuration and the SKU in the PHY_SKU section, the address in the
 * MAC-override section, and the location-aware-regulatory word in the
 * regulatory section, which moved with NVM version 0xe39.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-nvm-parse.c (enum ext_nvm_offsets, N_HW_ADDR_MASK and the version
 * check of iwl_parse_nvm_data).
 */
#define IWIFI_NVM_WORD_VERSION		0U
#define IWIFI_NVM_WORD_ADDRESS_COUNT	3U
#define IWIFI_NVM_WORD_RADIO_CONFIG	0U
#define IWIFI_NVM_WORD_SKU		2U
#define IWIFI_NVM_WORD_ADDRESS_OVERRIDE	1U
#define IWIFI_NVM_WORD_LAR_OLD		0x4c7U
#define IWIFI_NVM_WORD_LAR		0x507U
#define IWIFI_NVM_LAR_VERSION		0xe39U
#define IWIFI_NVM_LAR_ENABLED		0x7U
#define IWIFI_NVM_ADDRESS_COUNT_MASK	0xfU

/*
 * The fields of the radio configuration word (the antenna masks) and of the
 * SKU word (bands, 802.11n, 802.11ac, MIMO off).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-drv.h
 * (EXT_NVM_RF_CFG_TX_ANT_MSK, EXT_NVM_RF_CFG_RX_ANT_MSK) and iwl-nvm-parse.c
 * (enum nvm_sku_bits).
 */
#define IWIFI_NVM_RADIO_TX_SHIFT	24U
#define IWIFI_NVM_RADIO_RX_SHIFT	28U
#define IWIFI_NVM_ANTENNA_MASK		0xfU
#define IWIFI_NVM_SKU_BAND_24		0x01U
#define IWIFI_NVM_SKU_BAND_52		0x02U
#define IWIFI_NVM_SKU_11N		0x04U
#define IWIFI_NVM_SKU_11AC		0x08U
#define IWIFI_NVM_SKU_MIMO_DISABLED	0x20U

/*
 * The flags of one channel: usable on this module, and active scans
 * (transmitting) allowed.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * nvm-reg.h (NVM_CHANNEL_VALID, NVM_CHANNEL_ACTIVE).
 */
#define IWIFI_NVM_CHANNEL_VALID		0x0001U
#define IWIFI_NVM_CHANNEL_ACTIVE	0x0008U

/*
 * The order the reader asks for the sections in: the ones the parser reads
 * and the calibration and production sections the firmware keeps.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * nvm-reg.h (the section types).
 */
static const uint8_t iwifi_nvm_read_order[] = {
	INTEL_WIFI_NVM_SECTION_SW,
	INTEL_WIFI_NVM_SECTION_REGULATORY,
	INTEL_WIFI_NVM_SECTION_CALIBRATION,
	INTEL_WIFI_NVM_SECTION_PRODUCTION,
	INTEL_WIFI_NVM_SECTION_HW,
	INTEL_WIFI_NVM_SECTION_MAC_OVERRIDE,
	INTEL_WIFI_NVM_SECTION_PHY_SKU
};

/*
 * The channel numbers in the order the regulatory section lists their
 * flags: the 14 of 2.4 GHz, then the 37 of 5 GHz.
 *
 * Values referenced: IEEE Std 802.11-2020 Annex E (the channel numbers) and
 * Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (the order,
 * the first 51 entries of iwl_unii9_nvm_channels, IWL_NVM_NUM_CHANNELS_EXT).
 */
static const uint8_t iwifi_nvm_channel_number[INTEL_WIFI_NVM_CHANNELS] = {
	1U,   2U,   3U,   4U,   5U,   6U,   7U,   8U,   9U,   10U,
	11U,  12U,  13U,  14U,
	36U,  40U,  44U,  48U,  52U,  56U,  60U,  64U,
	68U,  72U,  76U,  80U,  84U,  88U,  92U,  96U,
	100U, 104U, 108U, 112U, 116U, 120U, 124U, 128U,
	132U, 136U, 140U, 144U, 149U, 153U, 157U, 161U,
	165U, 169U, 173U, 177U, 181U
};

/*
 * The address the NVM uses to say "no address of its own".
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-nvm-parse.c (reserved_mac of iwl_set_hw_address_family_8000).
 */
static const uint8_t iwifi_nvm_reserved_address[6] = {
	0x02U, 0xccU, 0xaaU, 0xffU, 0xeeU, 0x00U
};

static void iwifi_nvm_section_finish(struct intel_wifi_nvm_store *store, uint8_t type, int keep);
static const uint8_t *iwifi_nvm_section_bytes(const struct intel_wifi_nvm_store *store, uint8_t type, uint32_t minimum);
static int iwifi_nvm_parse_address(const struct intel_wifi_nvm_store *store, struct intel_wifi_nvm_parsed *parsed);
static void iwifi_nvm_parse_channels(const uint8_t *regulatory, struct intel_wifi_protocol_nvm *nvm);
static int iwifi_nvm_address_usable(const uint8_t address[6]);
static void iwifi_nvm_put_le16(uint8_t *bytes, uint16_t value);
static uint16_t iwifi_nvm_get_le16(const uint8_t *bytes);
static uint32_t iwifi_nvm_get_le32(const uint8_t *bytes);

/*
 * Empties the store and starts the read at its first section.
 */
void
drv_intel_wifi_nvm_store_reset(
	struct intel_wifi_nvm_store *store)
{
	/* Ignores a missing store. */
	if (store == NULL)
		return;

	/* Forgets every section and the request in flight. */
	kern_memset(store, 0, sizeof(*store));
}

/*
 * Builds the next read request.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * nvm.c (iwl_nvm_read_chunk, iwl_nvm_read_section: 2 KiB from the offset
 * read so far, refused when the store could overflow).
 */
int
drv_intel_wifi_nvm_next_request(
	struct intel_wifi_nvm_store *store,
	uint8_t payload[INTEL_WIFI_NVM_ACCESS_SIZE])
{
	uint8_t type;

	/* Refuses missing arguments. */
	if (store == NULL || payload == NULL)
		return INTEL_WIFI_NVM_INVALID;

	/* Refuses a second request before the answer to the first. */
	if (store->asked)
		return INTEL_WIFI_NVM_ORDER;

	/* Every section was read. */
	if (store->step >= sizeof(iwifi_nvm_read_order))
		return INTEL_WIFI_NVM_DONE;

	/* Refuses a request whose full answer could not be stored. */
	if ((uint64_t)store->used + store->chunk_offset +
		    INTEL_WIFI_NVM_CHUNK_SIZE >
	    INTEL_WIFI_NVM_STORE_SIZE) {
		return INTEL_WIFI_NVM_FULL;
	}

	/*
	 * Writes the request: read (0) from the cache (0), the section type,
	 * the offset and the length.
	 */
	type = iwifi_nvm_read_order[store->step];
	payload[0] = 0U;
	payload[1] = 0U;
	iwifi_nvm_put_le16(payload + 2U, type);
	iwifi_nvm_put_le16(payload + 4U, (uint16_t)store->chunk_offset);
	iwifi_nvm_put_le16(payload + 6U, (uint16_t)INTEL_WIFI_NVM_CHUNK_SIZE);

	/* Notes that an answer is owed. */
	store->asked = 1U;
	store->requests++;

	/* Succeeded: the request is built. */
	return INTEL_WIFI_NVM_OK;
}

/*
 * Takes the answer to the last request.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * nvm.c (iwl_nvm_read_chunk, iwl_nvm_read_section and iwl_nvm_init: the
 * status, offset and length checks, the end on a short answer, and a
 * section dropped on a failed read).
 */
int
drv_intel_wifi_nvm_answer(
	struct intel_wifi_nvm_store *store,
	const uint8_t *payload,
	size_t length)
{
	uint16_t answer_offset;
	uint16_t answer_length;
	uint16_t status;
	uint8_t type;

	/* Refuses missing arguments. */
	if (store == NULL || payload == NULL)
		return INTEL_WIFI_NVM_INVALID;

	/* Refuses an answer without a request. */
	if (!store->asked)
		return INTEL_WIFI_NVM_ORDER;

	/* Refuses an answer shorter than its header. */
	if (length < INTEL_WIFI_NVM_ANSWER_HEADER_SIZE)
		return INTEL_WIFI_NVM_MALFORMED;

	/* Reads the header: offset, length, type (not checked) and status. */
	answer_offset = iwifi_nvm_get_le16(payload);
	answer_length = iwifi_nvm_get_le16(payload + 2U);
	status = iwifi_nvm_get_le16(payload + 6U);
	type = iwifi_nvm_read_order[store->step];

	/*
	 * A failed read ends the section: past offset 0 "no data" means the
	 * section ended on a 2 KiB boundary and is kept; any other failure
	 * drops the section.
	 */
	if (status != 0U) {
		store->asked = 0U;
		if (store->chunk_offset != 0U && status == IWIFI_NVM_STATUS_NO_DATA)
			iwifi_nvm_section_finish(store, type, 1);
		else
			iwifi_nvm_section_finish(store, type, 0);
		return INTEL_WIFI_NVM_OK;
	}

	/* Refuses an answer at another offset, longer than asked or cut. */
	if (answer_offset != store->chunk_offset ||
	    answer_length > INTEL_WIFI_NVM_CHUNK_SIZE ||
	    length - INTEL_WIFI_NVM_ANSWER_HEADER_SIZE < answer_length) {
		return INTEL_WIFI_NVM_MALFORMED;
	}

	/* Stores the data after what the section holds so far. */
	kern_memcpy(store->bytes + store->used + store->chunk_offset,
		    payload + INTEL_WIFI_NVM_ANSWER_HEADER_SIZE,
		    answer_length);
	store->chunk_offset += answer_length;
	store->asked = 0U;

	/* A short answer ends the section. */
	if (answer_length < INTEL_WIFI_NVM_CHUNK_SIZE)
		iwifi_nvm_section_finish(store, type, 1);

	/* Succeeded: the answer is taken. */
	return INTEL_WIFI_NVM_OK;
}

/*
 * Parses the stored sections of a family 8000 or 9000 NVM.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * nvm.c (iwl_parse_nvm_sections: the required sections of the extended
 * NVM) and iwl-nvm-parse.c (iwl_parse_nvm_data with the extended NVM: the
 * version, the radio configuration and its antennas masked by the
 * firmware's, the SKU, the address count and the regulatory flag).
 */
int
drv_intel_wifi_nvm_parse(
	const struct intel_wifi_nvm_store *store,
	const struct intel_wifi_nvm_parse_input *input,
	struct intel_wifi_nvm_parsed *parsed)
{
	struct intel_wifi_nvm_parsed decoded;
	const uint8_t *software;
	const uint8_t *phy_sku;
	const uint8_t *regulatory;
	uint32_t lar_word;
	uint16_t lar_config;
	uint32_t tx_chains;
	uint32_t rx_chains;
	uint32_t nvm_tx;
	uint32_t nvm_rx;
	int result;

	/* Refuses missing arguments. */
	if (store == NULL || input == NULL || parsed == NULL)
		return INTEL_WIFI_NVM_INVALID;

	/* Requires the SW and PHY_SKU sections long enough for their words. */
	software = iwifi_nvm_section_bytes(store, INTEL_WIFI_NVM_SECTION_SW,
					   (IWIFI_NVM_WORD_ADDRESS_COUNT + 2U) * 2U);
	phy_sku = iwifi_nvm_section_bytes(store, INTEL_WIFI_NVM_SECTION_PHY_SKU,
					  (IWIFI_NVM_WORD_SKU + 2U) * 2U);
	if (software == NULL || phy_sku == NULL)
		return INTEL_WIFI_NVM_MISSING;

	/* Reads the version, the radio configuration, the SKU and the count. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.version = iwifi_nvm_get_le32(software + IWIFI_NVM_WORD_VERSION * 2U);
	decoded.radio_config = iwifi_nvm_get_le32(phy_sku + IWIFI_NVM_WORD_RADIO_CONFIG * 2U);
	decoded.sku = iwifi_nvm_get_le32(phy_sku + IWIFI_NVM_WORD_SKU * 2U);
	decoded.nvm.nvm_revision = (uint16_t)decoded.version;
	decoded.nvm.hardware_address_count =
		(uint8_t)(iwifi_nvm_get_le32(software + IWIFI_NVM_WORD_ADDRESS_COUNT * 2U) &
			  IWIFI_NVM_ADDRESS_COUNT_MASK);

	/* Chooses the regulatory word by the version. */
	lar_word = IWIFI_NVM_WORD_LAR;
	if (decoded.version < IWIFI_NVM_LAR_VERSION)
		lar_word = IWIFI_NVM_WORD_LAR_OLD;

	/* Requires the regulatory section as far as its regulatory word. */
	regulatory = iwifi_nvm_section_bytes(store, INTEL_WIFI_NVM_SECTION_REGULATORY,
					     (lar_word + 1U) * 2U);
	if (regulatory == NULL)
		return INTEL_WIFI_NVM_MISSING;

	/* Notes whether the NVM asks for location-aware regulatory. */
	lar_config = iwifi_nvm_get_le16(regulatory + lar_word * 2U);
	if ((lar_config & IWIFI_NVM_LAR_ENABLED) != 0U)
		decoded.lar_enabled = 1U;

	/*
	 * The firmware owns the regulatory decisions only when both the NVM
	 * and the firmware use location-aware regulatory.
	 */
	if (decoded.lar_enabled && input->lar_supported)
		decoded.nvm.firmware_regulatory = 1U;

	/*
	 * Keeps the bands and amendments; 802.11ac needs 802.11n and the
	 * devices have no 802.11ax.
	 */
	decoded.nvm.standard_flags = decoded.sku &
				     (IWIFI_NVM_SKU_BAND_24 | IWIFI_NVM_SKU_BAND_52 |
				      IWIFI_NVM_SKU_11N | IWIFI_NVM_SKU_11AC |
				      IWIFI_NVM_SKU_MIMO_DISABLED);
	if ((decoded.sku & IWIFI_NVM_SKU_BAND_24) != 0U)
		decoded.nvm.band_24_enabled = 1U;
	if ((decoded.sku & IWIFI_NVM_SKU_BAND_52) != 0U)
		decoded.nvm.band_52_enabled = 1U;
	if ((decoded.sku & IWIFI_NVM_SKU_11N) != 0U)
		decoded.nvm.standard_11n = 1U;
	if (decoded.nvm.standard_11n && (decoded.sku & IWIFI_NVM_SKU_11AC) != 0U)
		decoded.nvm.standard_11ac = 1U;
	if ((decoded.sku & IWIFI_NVM_SKU_MIMO_DISABLED) != 0U)
		decoded.nvm.mimo_disabled = 1U;

	/*
	 * Takes the firmware's antennas, narrowed by the NVM's when it names
	 * any.
	 */
	tx_chains = input->firmware_tx_chains;
	rx_chains = input->firmware_rx_chains;
	nvm_tx = (decoded.radio_config >> IWIFI_NVM_RADIO_TX_SHIFT) & IWIFI_NVM_ANTENNA_MASK;
	nvm_rx = (decoded.radio_config >> IWIFI_NVM_RADIO_RX_SHIFT) & IWIFI_NVM_ANTENNA_MASK;
	if (nvm_tx != 0U)
		tx_chains &= nvm_tx;
	if (nvm_rx != 0U)
		rx_chains &= nvm_rx;

	/* Refuses a module without 2.4 GHz or without antennas. */
	if (!decoded.nvm.band_24_enabled || tx_chains == 0U || rx_chains == 0U)
		return INTEL_WIFI_NVM_MISSING;
	decoded.nvm.tx_chain_mask = (uint8_t)tx_chains;
	decoded.nvm.rx_chain_mask = (uint8_t)rx_chains;

	/* Reads the channel flags. */
	iwifi_nvm_parse_channels(regulatory, &decoded.nvm);

	/*
	 * Without location-aware regulatory the NVM's flags decide, so a
	 * module needs one usable 2.4 GHz channel.
	 */
	if (decoded.nvm.valid_24ghz_count == 0U && !decoded.nvm.firmware_regulatory)
		return INTEL_WIFI_NVM_MISSING;

	/* Finds the station address or where to read it. */
	result = iwifi_nvm_parse_address(store, &decoded);
	if (result != INTEL_WIFI_NVM_OK)
		return result;

	/* Succeeded: publishes the parsed NVM. */
	*parsed = decoded;
	return INTEL_WIFI_NVM_OK;
}

/*
 * Ends the current section, keeping it (its bytes stay in the store) or
 * dropping it, and moves to the next one.
 */
static void
iwifi_nvm_section_finish(
	struct intel_wifi_nvm_store *store,
	uint8_t type,
	int keep)
{
	struct intel_wifi_nvm_section *section;

	/* Records where a kept section lies and counts its bytes as used. */
	section = &store->section[type];
	if (keep) {
		section->offset = store->used;
		section->length = store->chunk_offset;
		section->present = 1U;
		store->used += store->chunk_offset;
	}

	/* Starts the next section at its offset 0. */
	store->chunk_offset = 0U;
	store->step++;
}

/*
 * Finds a read section of at least minimum bytes; NULL when it is absent or
 * shorter.
 */
static const uint8_t *
iwifi_nvm_section_bytes(
	const struct intel_wifi_nvm_store *store,
	uint8_t type,
	uint32_t minimum)
{
	const struct intel_wifi_nvm_section *section;

	/* An absent or short section is of no use. */
	section = &store->section[type];
	if (!section->present || section->length < minimum)
		return NULL;

	/* Succeeded: the section starts here. */
	return store->bytes + section->offset;
}

/*
 * Finds the station address: the MAC-override section's when usable and
 * not the reserved one, else the WFMP registers when the HW section exists.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-nvm-parse.c (iwl_set_hw_address_family_8000: the override bytes as
 * stored, the reserved address, the WFMP registers with the HW section).
 */
static int
iwifi_nvm_parse_address(
	const struct intel_wifi_nvm_store *store,
	struct intel_wifi_nvm_parsed *parsed)
{
	const uint8_t *override;
	const uint8_t *hardware;
	int usable;

	/* Takes the override when it holds a usable address of its own. */
	override = iwifi_nvm_section_bytes(store, INTEL_WIFI_NVM_SECTION_MAC_OVERRIDE,
					   (IWIFI_NVM_WORD_ADDRESS_OVERRIDE * 2U) + 6U);
	if (override != NULL) {
		/* Checks the six bytes after the first word. */
		override += IWIFI_NVM_WORD_ADDRESS_OVERRIDE * 2U;
		usable = iwifi_nvm_address_usable(override);
		if (usable &&
		    kern_memcmp(override, iwifi_nvm_reserved_address, 6U) != 0) {
			kern_memcpy(parsed->address, override, 6U);
			parsed->address_source = INTEL_WIFI_NVM_ADDRESS_OVERRIDE;
			return INTEL_WIFI_NVM_OK;
		}
	}

	/* With the HW section the caller reads the WFMP registers. */
	hardware = iwifi_nvm_section_bytes(store, INTEL_WIFI_NVM_SECTION_HW, 0U);
	if (hardware != NULL) {
		parsed->address_source = INTEL_WIFI_NVM_ADDRESS_WFMP;
		return INTEL_WIFI_NVM_OK;
	}

	/* The NVM has no address source. */
	return INTEL_WIFI_NVM_MISSING;
}

/*
 * Reads the flags of the 14 channels of 2.4 GHz and the 37 of 5 GHz; a 5 GHz
 * channel is usable only while the band is enabled.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-nvm-parse.c (iwl_init_channel_map: 16-bit flags from the start of the
 * regulatory section, 5 GHz skipped without the band).
 */
static void
iwifi_nvm_parse_channels(
	const uint8_t *regulatory,
	struct intel_wifi_protocol_nvm *nvm)
{
	struct intel_wifi_protocol_channel *channel;
	uint16_t flags;
	size_t index;

	/* Reads each listed channel into its band's table. */
	nvm->channel_total = INTEL_WIFI_NVM_CHANNELS;
	for (index = 0U; index < INTEL_WIFI_NVM_CHANNELS; index++) {
		flags = iwifi_nvm_get_le16(regulatory + index * 2U);

		/* Places the channel in its band. */
		if (index < INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT) {
			channel = &nvm->channel_24ghz[nvm->channel_24ghz_count];
			nvm->channel_24ghz_count++;
		} else {
			channel = &nvm->channel_5ghz[nvm->channel_5ghz_count];
			nvm->channel_5ghz_count++;
		}
		channel->number = iwifi_nvm_channel_number[index];
		channel->flags = flags;

		/* A 5 GHz channel is usable only while the band is enabled. */
		channel->valid = 0U;
		if ((flags & IWIFI_NVM_CHANNEL_VALID) != 0U &&
		    (index < INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT || nvm->band_52_enabled)) {
			channel->valid = 1U;
		}

		/* A usable channel that allows transmitting is scanned actively. */
		channel->active = 0U;
		if (channel->valid && (flags & IWIFI_NVM_CHANNEL_ACTIVE) != 0U)
			channel->active = 1U;

		/* Counts the usable channels of each band. */
		if (channel->valid && index < INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT)
			nvm->valid_24ghz_count++;
		else if (channel->valid)
			nvm->valid_5ghz_count++;
	}
}

/*
 * Tells whether an address can name a station: not all zero and not a group
 * address.
 */
static int
iwifi_nvm_address_usable(
	const uint8_t address[6])
{
	size_t index;

	/* A group address names no station. */
	if ((address[0] & 0x01U) != 0U)
		return 0;

	/* Any nonzero byte makes the address usable. */
	for (index = 0U; index < 6U; index++) {
		if (address[index] != 0U)
			return 1;
	}

	/* All zero is no address. */
	return 0;
}

/* Writes a little-endian 16-bit value. */
static void
iwifi_nvm_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* Stores the low byte first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Reads a little-endian 16-bit value. */
static uint16_t
iwifi_nvm_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, low byte first. */
	return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

/* Reads a little-endian 32-bit value. */
static uint32_t
iwifi_nvm_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the value from its four bytes, low byte first. */
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	       (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}
