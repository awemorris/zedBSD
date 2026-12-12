/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi association commands of the two-image (8000 and 9000)
 * images: the encoders of the older station interface's commands.
 *
 * Every encoder checks its arguments, writes the whole command into the
 * caller's buffer and returns its length; nothing is sent here.
 */

#include "intel-wifi-assoc-legacy.h"
#include <kern/kcrt.h>

/*
 * The fields of the channel context command.
 *
 * The command opens with the context word (the id in bits 7:0, the color
 * in bits 15:8) and the action, then the apply time and the transmit
 * parameter color (both 0: apply at once).  The channel record follows at
 * 16: band, channel, width and control position in the 4-byte record, or
 * the 32-bit channel then band, width and control position in the 8-byte
 * record.  The tail (transmit chains, receive chain word, acquisition data
 * and DSP flags, 32 bits each) follows the record.  The band is 1 for 2.4
 * GHz and 0 for 5 GHz; a 20 MHz channel has width 0 and control position
 * 0.  The receive chain word holds the valid chains from bit 1, the idle
 * count from bit 10 and the active count from bit 12.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * phy-ctxt.h (struct iwl_phy_context_cmd_v1, struct iwl_fw_channel_info_v1,
 * struct iwl_fw_channel_info, struct iwl_phy_context_cmd_tail, PHY_BAND_5,
 * PHY_BAND_24, IWL_PHY_CHANNEL_MODE20, PHY_RX_CHAIN_VALID_POS,
 * PHY_RX_CHAIN_CNT_POS, PHY_RX_CHAIN_MIMO_CNT_POS) and fw/api/context.h
 * (FW_CTXT_COLOR_POS).
 */
#define IWIFI_LEGACY_COLOR_SHIFT	8U
#define IWIFI_LEGACY_RECORD_OFFSET	16U
#define IWIFI_LEGACY_BAND_24GHZ		1U
#define IWIFI_LEGACY_BAND_5GHZ		0U
#define IWIFI_LEGACY_RX_VALID_SHIFT	1U
#define IWIFI_LEGACY_RX_IDLE_SHIFT	10U
#define IWIFI_LEGACY_RX_ACTIVE_SHIFT	12U

/*
 * The fields of the MAC context command and the values written there.
 *
 * The common part: the context word at 0, the action at 4, the MAC type at
 * 8 (5, a managed station), the time-sync function at 12, the station
 * address at 16, the BSSID at 24, the CCK and OFDM acknowledgment rate
 * bitmaps at 32 and 36, the protection flags at 40 (bit 3 CTS protection
 * of OFDM, bits 23 and 24 HT protection), the short preamble (bit 5) at 44,
 * the short slot (bit 4) at 48, the receive filter at 52 (bit 2 group
 * frames, bit 6 other networks' beacons), the QoS flags at 56 (bit 0 EDCA
 * update, bit 1 HT) and five 8-byte EDCA records from 60 in the firmware's
 * order (background, best effort, video, voice, and an unused fifth): the
 * minimum and maximum windows, AIFSN, the one-bit mask of the transmit
 * FIFO (background 0, best effort 1, video 2, voice 3) and the TXOP limit
 * in microseconds.  The station part from 100: associated, the DTIM time
 * (device clock) at 104, the DTIM TSF (64 bits) at 108, the beacon interval
 * at 116, the DTIM interval at 124, the data policy at 128 (bit 5
 * coexistence priority), the listen interval at 132, the association id at
 * 136 and the time the association's beacon arrived at 140.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * mac.h (struct iwl_mac_ctx_cmd, struct iwl_ac_qos, struct
 * iwl_mac_data_sta, enum iwl_mac_types, enum iwl_mac_protection_flags,
 * MAC_FLG_SHORT_SLOT, MAC_FLG_SHORT_PREAMBLE, enum iwl_mac_filter_flags,
 * enum iwl_mac_qos_flags, enum iwl_ac, COEX_HIGH_PRIORITY_ENABLE) and
 * fw/api/txq.h (enum iwl_mvm_tx_fifo).
 */
#define IWIFI_LEGACY_MAC_TYPE_STATION	5U
#define IWIFI_LEGACY_PROTECT_CTS	0x00000008U
#define IWIFI_LEGACY_PROTECT_HT		0x01800000U
#define IWIFI_LEGACY_SHORT_PREAMBLE	0x20U
#define IWIFI_LEGACY_SHORT_SLOT		0x10U
#define IWIFI_LEGACY_FILTER_GROUP	0x04U
#define IWIFI_LEGACY_FILTER_BEACON	0x40U
#define IWIFI_LEGACY_QOS_EDCA		0x01U
#define IWIFI_LEGACY_QOS_HT		0x02U
#define IWIFI_LEGACY_COEX_PRIORITY	0x20U
#define IWIFI_LEGACY_EDCA_OFFSET	60U
#define IWIFI_LEGACY_STATION_OFFSET	100U

static int iwifi_legacy_channel_valid(uint8_t channel);
static unsigned iwifi_legacy_bits(uint8_t mask);
static int iwifi_legacy_address_valid(const uint8_t address[6]);
static void iwifi_legacy_edca_encode(const struct intel_wifi_assoc_profile *profile, uint8_t *output);
static void iwifi_legacy_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_legacy_put_le32(uint8_t *bytes, uint32_t value);

/*
 * Encodes a channel context command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * phy-ctxt.c (iwl_mvm_phy_ctxt_apply, iwl_mvm_phy_ctxt_cmd_data_v1 and
 * iwl_mvm_phy_ctxt_set_rxchain: the command is shorter by 4 bytes with the
 * narrow channel record, the transmit chains are the valid ones, and a
 * one-stream active count becomes two chains for diversity when that is
 * allowed and two receive chains exist) and mvm/mvm.h
 * (iwl_mvm_set_chan_info).
 */
int
drv_intel_wifi_assoc_legacy_phy_encode(
	const struct intel_wifi_assoc_legacy_phy *phy,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint8_t *tail;
	uint32_t rx_word;
	uint8_t idle;
	uint8_t active;
	uint8_t band;
	size_t total;
	int valid;

	/* Refuses missing arguments and an unknown action. */
	if (phy == NULL || payload == NULL || length == NULL ||
	    phy->action < INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD ||
	    phy->action > INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Takes the length of the record layout. */
	if (phy->layout == INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_NARROW)
		total = INTEL_WIFI_ASSOC_LEGACY_PHY_SIZE_NARROW;
	else if (phy->layout == INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_WIDE)
		total = INTEL_WIFI_ASSOC_LEGACY_PHY_SIZE_WIDE;
	else
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a channel that is not a 20 MHz channel of 2.4 or 5 GHz. */
	valid = iwifi_legacy_channel_valid(phy->channel);
	if (!valid)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses missing chains and chain counts out of range. */
	if (phy->tx_chain_mask == 0U || phy->tx_chain_mask > 0xfU ||
	    phy->rx_chain_mask == 0U || phy->rx_chain_mask > 0x7U ||
	    phy->chains_static == 0U || phy->chains_static > 3U ||
	    phy->chains_dynamic == 0U || phy->chains_dynamic > 3U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < total)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the context word and the action; the apply time is 0. */
	kern_memset(payload, 0, total);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)phy->id |
			      (uint32_t)phy->color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, phy->action);

	/* Writes the channel record of the layout, 20 MHz wide. */
	band = IWIFI_LEGACY_BAND_5GHZ;
	if (phy->channel <= 14U)
		band = IWIFI_LEGACY_BAND_24GHZ;
	if (phy->layout == INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_NARROW) {
		/* Band, channel, width and control position, a byte each. */
		payload[IWIFI_LEGACY_RECORD_OFFSET] = band;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 1U] = phy->channel;
		tail = payload + IWIFI_LEGACY_RECORD_OFFSET + 4U;
	} else {
		/* The 32-bit channel, then band, width and control position. */
		iwifi_legacy_put_le32(payload + IWIFI_LEGACY_RECORD_OFFSET,
				      phy->channel);
		payload[IWIFI_LEGACY_RECORD_OFFSET + 4U] = band;
		tail = payload + IWIFI_LEGACY_RECORD_OFFSET + 8U;
	}

	/* Widens one active stream to two chains for diversity when allowed. */
	idle = phy->chains_static;
	active = phy->chains_dynamic;
	if (active == 1U && phy->rx_diversity &&
	    iwifi_legacy_bits(phy->rx_chain_mask) > 1U) {
		idle = 2U;
		active = 2U;
	}

	/* Writes the transmit chains and the receive chain word. */
	rx_word = (uint32_t)phy->rx_chain_mask << IWIFI_LEGACY_RX_VALID_SHIFT |
		  (uint32_t)idle << IWIFI_LEGACY_RX_IDLE_SHIFT |
		  (uint32_t)active << IWIFI_LEGACY_RX_ACTIVE_SHIFT;
	iwifi_legacy_put_le32(tail, phy->tx_chain_mask);
	iwifi_legacy_put_le32(tail + 4U, rx_word);

	/* Succeeded: publishes the length. */
	*length = total;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the add or modify MAC context command of a managed station.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac-ctxt.c (iwl_mvm_mac_ctxt_cmd_common, iwl_mvm_set_fw_qos_params,
 * iwl_mvm_set_fw_protection_flags, iwl_mvm_mac_ctxt_cmd_sta and
 * iwl_mvm_set_fw_dtim_tbtt: group frames are always received, other
 * networks' beacons until the station is associated with a known DTIM
 * period, and the DTIM TBTT is the association beacon's time plus the DTIM
 * count in beacon intervals of 1024 microseconds).
 */
int
drv_intel_wifi_assoc_legacy_mac_encode(
	const struct intel_wifi_assoc_legacy_mac *mac,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	const struct intel_wifi_assoc_profile *profile;
	const struct intel_wifi_assoc_update *update;
	uint8_t *station;
	uint64_t dtim_offset;
	uint32_t protection;
	uint32_t filter;
	uint32_t qos;
	uint8_t dtim_period;
	size_t index;
	int valid;

	/* Refuses missing arguments and an action other than add or modify. */
	if (mac == NULL || mac->profile == NULL || payload == NULL ||
	    length == NULL ||
	    (mac->action != INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD &&
	     mac->action != INTEL_WIFI_ASSOC_LEGACY_ACTION_MODIFY)) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses unusable addresses and missing acknowledgment rates. */
	profile = mac->profile;
	valid = iwifi_legacy_address_valid(profile->station_address);
	if (!valid || (profile->bssid[0] & 1U) != 0U ||
	    profile->cck_ack_rates > 0x0fU || profile->ofdm_ack_rates == 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses out-of-range EDCA parameters and a reversed window. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_EDCA_COUNT; index++) {
		/* The same bounds the newer images' session checks. */
		if (profile->edca[index].ecw_min > 15U ||
		    profile->edca[index].ecw_max > 15U ||
		    profile->edca[index].ecw_min > profile->edca[index].ecw_max ||
		    profile->edca[index].aifsn > 15U ||
		    profile->edca[index].txop_32us > 2047U) {
			return INTEL_WIFI_ASSOC_INVALID;
		}
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the context, the action, the type and the time-sync function. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)mac->id |
			      (uint32_t)mac->color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, mac->action);
	iwifi_legacy_put_le32(payload + 8U, IWIFI_LEGACY_MAC_TYPE_STATION);
	iwifi_legacy_put_le32(payload + 12U, mac->tsf_id);

	/* Writes the addresses and the acknowledgment rates. */
	kern_memcpy(payload + 16U, profile->station_address, 6U);
	kern_memcpy(payload + 24U, profile->bssid, 6U);
	iwifi_legacy_put_le32(payload + 32U, profile->cck_ack_rates);
	iwifi_legacy_put_le32(payload + 36U, profile->ofdm_ack_rates);

	/* Writes the protection, the preamble and the slot. */
	protection = 0U;
	if (mac->cts_protection)
		protection |= IWIFI_LEGACY_PROTECT_CTS;
	if (mac->ht_protection)
		protection |= IWIFI_LEGACY_PROTECT_HT;
	iwifi_legacy_put_le32(payload + 40U, protection);
	if (profile->short_preamble)
		iwifi_legacy_put_le32(payload + 44U, IWIFI_LEGACY_SHORT_PREAMBLE);
	if (profile->short_slot)
		iwifi_legacy_put_le32(payload + 48U, IWIFI_LEGACY_SHORT_SLOT);

	/* Writes the QoS flags and the EDCA records. */
	qos = 0U;
	if (profile->qos)
		qos |= IWIFI_LEGACY_QOS_EDCA;
	if (mac->ht)
		qos |= IWIFI_LEGACY_QOS_HT;
	iwifi_legacy_put_le32(payload + 56U, qos);
	iwifi_legacy_edca_encode(profile, payload + IWIFI_LEGACY_EDCA_OFFSET);

	/*
	 * Writes the station part: associated with the DTIM TBTT once the
	 * answer and a DTIM period are known, otherwise not associated and
	 * receiving other networks' beacons.
	 */
	station = payload + IWIFI_LEGACY_STATION_OFFSET;
	update = mac->update;
	filter = IWIFI_LEGACY_FILTER_GROUP;
	dtim_period = profile->dtim_period;
	if (update != NULL && update->dtim_period != 0U) {
		/* The DTIM TBTT, in TSF and in the device clock. */
		dtim_period = update->dtim_period;
		dtim_offset = (uint64_t)update->dtim_count *
			      profile->beacon_interval_tu * 1024U;
		iwifi_legacy_put_le32(station, 1U);
		iwifi_legacy_put_le32(station + 4U,
				      (uint32_t)(update->beacon_arrive_time + dtim_offset));
		iwifi_legacy_put_le32(station + 8U,
				      (uint32_t)(update->beacon_timestamp + dtim_offset));
		iwifi_legacy_put_le32(station + 12U,
				      (uint32_t)((update->beacon_timestamp + dtim_offset) >> 32));
		iwifi_legacy_put_le32(station + 36U, update->association_id);
		iwifi_legacy_put_le32(station + 40U, update->beacon_arrive_time);

		/* Asks for coexistence priority during the connection exchange. */
		if (mac->coex_high_priority)
			iwifi_legacy_put_le32(station + 28U, IWIFI_LEGACY_COEX_PRIORITY);
	} else {
		/* Not associated: other networks' beacons are received. */
		filter |= IWIFI_LEGACY_FILTER_BEACON;
	}
	iwifi_legacy_put_le32(payload + 52U, filter);
	iwifi_legacy_put_le32(station + 16U, profile->beacon_interval_tu);
	iwifi_legacy_put_le32(station + 24U,
			      (uint32_t)profile->beacon_interval_tu * dtim_period);
	iwifi_legacy_put_le32(station + 32U, mac->listen_interval);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the remove MAC context command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac-ctxt.c (iwl_mvm_mac_ctxt_remove: the full command, zero but for the
 * context word and the action).
 */
int
drv_intel_wifi_assoc_legacy_mac_remove_encode(
	uint8_t id,
	uint8_t color,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments. */
	if (payload == NULL || length == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the context word and the action. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)id | (uint32_t)color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_MAC_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Reports whether channel is a 20 MHz channel of 2.4 GHz (1 to 14) or 5 GHz
 * (36 to 144 and 149 to 181 in steps of 4): 1 when it is, 0 when not.
 */
static int
iwifi_legacy_channel_valid(
	uint8_t channel)
{
	/* The 2.4 GHz channels. */
	if (channel >= 1U && channel <= 14U)
		return 1;

	/* The lower and middle 5 GHz channels. */
	if (channel >= 36U && channel <= 144U && (channel - 36U) % 4U == 0U)
		return 1;

	/* The upper 5 GHz channels. */
	if (channel >= 149U && channel <= 181U && (channel - 149U) % 4U == 0U)
		return 1;

	/* Any other number. */
	return 0;
}

/* Counts the set bits of a chain mask. */
static unsigned
iwifi_legacy_bits(
	uint8_t mask)
{
	unsigned count;

	/* Clears the lowest set bit until none is left. */
	count = 0U;
	while (mask != 0U) {
		mask = (uint8_t)(mask & (mask - 1U));
		count++;
	}

	/* Reports the count. */
	return count;
}

/*
 * Reports whether an address can be a station's own: 1 when it is an
 * individual address that is not all zeros, 0 when not.
 */
static int
iwifi_legacy_address_valid(
	const uint8_t address[6])
{
	size_t index;

	/* Rejects a group address. */
	if ((address[0] & 1U) != 0U)
		return 0;

	/* Accepts any address with a nonzero byte. */
	for (index = 0U; index < 6U; index++) {
		/* A nonzero byte. */
		if (address[index] != 0U)
			return 1;
	}

	/* Rejects the zero address. */
	return 0;
}

/*
 * Writes the four EDCA records in the firmware's order.
 *
 * The profile lists the categories in the order of the WMM parameter
 * element (best effort, background, video, voice); record[] is where each
 * goes in the firmware's array (background, best effort, video, voice) and
 * fifo[] the transmit FIFO of the two-image images that serves it.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * mac.h (enum iwl_ac) and fw/api/txq.h (enum iwl_mvm_tx_fifo).
 */
static void
iwifi_legacy_edca_encode(
	const struct intel_wifi_assoc_profile *profile,
	uint8_t *output)
{
	static const uint8_t record[INTEL_WIFI_ASSOC_EDCA_COUNT] = {1U, 0U, 2U, 3U};
	static const uint8_t fifo[INTEL_WIFI_ASSOC_EDCA_COUNT] = {1U, 0U, 2U, 3U};
	const struct intel_wifi_assoc_edca *edca;
	uint8_t *entry;
	size_t index;

	/* Writes each category's windows, AIFSN, FIFO and TXOP limit. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_EDCA_COUNT; index++) {
		edca = &profile->edca[index];
		entry = output + (size_t)record[index] * 8U;
		iwifi_legacy_put_le16(entry, (uint16_t)((UINT32_C(1) << edca->ecw_min) - 1U));
		iwifi_legacy_put_le16(entry + 2U, (uint16_t)((UINT32_C(1) << edca->ecw_max) - 1U));
		entry[4U] = edca->aifsn;
		entry[5U] = (uint8_t)(UINT32_C(1) << fifo[index]);
		iwifi_legacy_put_le16(entry + 6U, (uint16_t)(edca->txop_32us * 32U));
	}
}

/* Writes a little-endian 16-bit word. */
static void
iwifi_legacy_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Writes a little-endian 32-bit word. */
static void
iwifi_legacy_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}
