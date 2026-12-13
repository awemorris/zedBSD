/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi association commands of the two-image (8000 and 9000)
 * images: the encoders of the older station interface's commands and the
 * decoders of their answers and notices.
 *
 * Every encoder checks its arguments, writes the whole command into the
 * caller's buffer and returns its length; every decoder checks the length
 * and reads the fields.  Nothing is sent or received here.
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
 * GHz and 0 for 5 GHz; the width is 0 (20 MHz) to 3 (160 MHz) and the
 * control position is the primary channel's distance from the centre in
 * 20 MHz channels less one (bits 1:0), with bit 2 set above the centre; a
 * 20 MHz channel has control position 0.  The receive chain word holds the
 * valid chains from bit 1, the idle count from bit 10 and the active count
 * from bit 12.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * phy-ctxt.h (struct iwl_phy_context_cmd_v1, struct iwl_fw_channel_info_v1,
 * struct iwl_fw_channel_info, struct iwl_phy_context_cmd_tail, PHY_BAND_5,
 * PHY_BAND_24, IWL_PHY_CHANNEL_MODE20 to IWL_PHY_CHANNEL_MODE160,
 * IWL_PHY_CTRL_POS_ABOVE, IWL_PHY_CTRL_POS_OFFS_MSK, PHY_RX_CHAIN_VALID_POS,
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
#define IWIFI_LEGACY_WIDTH_CODE_MAX	3U
#define IWIFI_LEGACY_LINK_WIDTH_CODE_MAX	2U
#define IWIFI_LEGACY_POSITION_MAX	7U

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

/*
 * The fields of the binding, time quota, station and time event commands
 * and the values written there.
 *
 * Binding: the channel context word at 0, the action at 4, three MAC
 * context words from 8 and the channel context word again at 20.  Time
 * quota: four 16-byte records (binding word, quota, longest uninterrupted
 * duration, low latency); an unused record holds the invalid word.  The
 * scheduler's session has 128 fragments.  Station: add (0) or modify (1)
 * at 0, the barred TIDs at 2, the MAC context word at 4, the address at 8,
 * the station number at 16, the modify mask at 17 (bit 1 the barred TIDs,
 * bit 2 the U-APSD categories, bit 3 a receive block-ack session to add,
 * bit 4 one to remove, bit 7 the queues), the station flags at 20 and their
 * mask at 24, the TID of the session to add at 28, that of the session to
 * remove at 29, the first sequence number of the session to add at 30, the
 * station type at 35, the association id at 36, the queue mask at 40, the
 * reorder window of the session to add at 44 and the service period length
 * at 46 (128: unlimited).  The flags hold the A-MPDU size exponent from bit
 * 19 (4 bits), the density from bit 23, the width from bit 26 (0: 20 MHz, 1:
 * 40, 2: 80, 3: 160) and the streams from bit 28 (0 one, 1 two, 2 three);
 * RTS protection of MIMO is bit 17.  Time event: the MAC context
 * word at 0, the action at 4, the event type (or, to remove, the unique id)
 * at 8, the apply time at 12, the longest delay at 16, the dependency at 20,
 * the interval at 24, the duration at 28, the repetitions at 32, the
 * fragments at 33 and the policy at 34 (bits 0 and 1 report the start and
 * the end, bit 11 starts at once).  There are 16 event types.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * binding.h (struct iwl_binding_cmd_v1, struct iwl_time_quota_data,
 * IWL_MVM_MAX_QUOTA), fw/api/context.h (FW_CTXT_INVALID), fw/api/mac.h
 * (NUM_MAC_INDEX_DRIVER), fw/api/sta.h (struct iwl_mvm_add_sta_cmd, enum
 * iwl_sta_flags, STA_FLG_MAX_AGG_SIZE_SHIFT, STA_FLG_FAT_EN_POS, enum
 * iwl_sta_modify_flag) and fw/api/time-event.h (struct
 * iwl_time_event_cmd, enum iwl_time_event_type, enum
 * iwl_time_event_policy, TE_V2_FRAG_NONE).
 */
#define IWIFI_LEGACY_CONTEXT_INVALID	0xffffffffU
#define IWIFI_LEGACY_MAC_CONTEXTS	4U
#define IWIFI_LEGACY_QUOTA_FRAGMENTS	128U
#define IWIFI_LEGACY_QUOTA_RECORD	16U
#define IWIFI_LEGACY_STA_MODIFY_TID_DISABLE	0x02U
#define IWIFI_LEGACY_STA_MODIFY_UAPSD	0x04U
#define IWIFI_LEGACY_STA_MODIFY_ADD_BA	0x08U
#define IWIFI_LEGACY_STA_MODIFY_REMOVE_BA	0x10U
#define IWIFI_LEGACY_STA_MODIFY_QUEUES	0x80U
#define IWIFI_LEGACY_STA_RTS_MIMO	0x00020000U
#define IWIFI_LEGACY_STA_AGG_SHIFT	19U
#define IWIFI_LEGACY_STA_AGG_MASK	0x00780000U
#define IWIFI_LEGACY_STA_DENSITY_SHIFT	23U
#define IWIFI_LEGACY_STA_DENSITY_MASK	0x03800000U
#define IWIFI_LEGACY_STA_WIDTH_SHIFT	26U
#define IWIFI_LEGACY_STA_WIDTH_MASK	0x0c000000U
#define IWIFI_LEGACY_STA_STREAMS_SHIFT	28U
#define IWIFI_LEGACY_STA_STREAMS_MASK	0x30000000U
#define IWIFI_LEGACY_STA_SP_UNLIMITED	128U
#define IWIFI_LEGACY_STA_AMPDU_EXPONENT_MAX	7U
#define IWIFI_LEGACY_STA_BA_TID_MAX	7U
#define IWIFI_LEGACY_STA_BA_SSN_MAX	4095U
#define IWIFI_LEGACY_STA_BA_WINDOW_MIN	1U
#define IWIFI_LEGACY_STA_BA_WINDOW_MAX	64U
#define IWIFI_LEGACY_EVENT_TYPES	16U
#define IWIFI_LEGACY_EVENT_POLICY	0x0803U

/*
 * The smart-FIFO command: the state at 0, the long-delay and full-on
 * watermarks at 4 and 8, then the long-delay timers and the full-on timers,
 * five traffic kinds (single unicast, aggregated unicast, multicast, block
 * acknowledgment, transmit retry) of one aging and one idle timer each.
 * With no bound interface the state is initial-off, the full-on watermark
 * that of two streams and the full-on timers the defaults; with a station
 * associated to an access point that is not HT the state is full-on, the
 * watermark that of legacy rates and the timers those of a managed
 * station.  The long-delay watermark is the scan's and its timers one
 * second.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * sf.h (enum iwl_sf_state, SF_W_MARK_*, SF_*_TIMER_DEF, SF_*_TIMER,
 * SF_LONG_DELAY_AGING_TIMER, SF_NUM_SCENARIO, struct iwl_sf_cfg_cmd).
 */
#define IWIFI_LEGACY_SF_FULL_ON		1U
#define IWIFI_LEGACY_SF_INIT_OFF	3U
#define IWIFI_LEGACY_SF_MARK_SCAN	4096U
#define IWIFI_LEGACY_SF_MARK_MIMO2	8192U
#define IWIFI_LEGACY_SF_MARK_LEGACY	4096U
#define IWIFI_LEGACY_SF_LONG_DELAY	1000000U
#define IWIFI_LEGACY_SF_AGING_DEFAULT	400U
#define IWIFI_LEGACY_SF_IDLE_DEFAULT	160U
#define IWIFI_LEGACY_SF_KINDS		5U

/*
 * The objects an older image's session has created, so that a rollback
 * removes exactly those in the reverse order, and two states of the
 * firmware the rollback undoes: the MAC context told it is associated,
 * the time quota that gives the binding air time and the smart FIFO in
 * full-on.  zedBSD's own bits, above those of the newer images' session.
 */
#define IWIFI_LEGACY_RESOURCE_MAC		0x00000100U
#define IWIFI_LEGACY_RESOURCE_PHY		0x00000200U
#define IWIFI_LEGACY_RESOURCE_BINDING		0x00000400U
#define IWIFI_LEGACY_RESOURCE_STATION		0x00000800U
#define IWIFI_LEGACY_RESOURCE_DATA_QUEUE	0x00001000U
#define IWIFI_LEGACY_RESOURCE_MANAGEMENT_QUEUE	0x00002000U
#define IWIFI_LEGACY_RESOURCE_TIME_EVENT	0x00004000U
#define IWIFI_LEGACY_RESOURCE_ASSOCIATED	0x00008000U
#define IWIFI_LEGACY_RESOURCE_QUOTA		0x00010000U
#define IWIFI_LEGACY_RESOURCE_SMART_FIFO	0x00020000U

/*
 * The session's fixed choices: the context numbers, the transmit FIFO of
 * both queues (best effort, 1), the aggregation window (64), the receive
 * chain counts (one idle, one active: the default power scheme allows no
 * diversity), the listen interval, and the time event that protects the
 * connection exchange (600 time units, starting within 500).  Every TID
 * is barred from aggregation.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * txq.h (IWL_MVM_TX_FIFO_BE), mvm/time-event.h
 * (IWL_MVM_TE_SESSION_PROTECTION_MAX_TIME_MS), mvm/mac80211.c
 * (iwl_mvm_protect_assoc: the delay of 500) and iwl-trans.h
 * (IWL_FRAME_LIMIT).
 */
#define IWIFI_LEGACY_CONTEXT_ID		0U
#define IWIFI_LEGACY_CONTEXT_COLOR	0U
#define IWIFI_LEGACY_QUEUE_FIFO		1U
#define IWIFI_LEGACY_QUEUE_WINDOW	64U
#define IWIFI_LEGACY_TIDS_BARRED	0xffffU
#define IWIFI_LEGACY_EVENT_DURATION_TU	600U
#define IWIFI_LEGACY_EVENT_DELAY_TU	500U

/*
 * The time event and beacon filter layouts the image must list: the second
 * time event layout and the 44-byte beacon filter (the selection's values).
 */
#define IWIFI_LEGACY_TIME_EVENT_LAYOUT	2U
#define IWIFI_LEGACY_BEACON_FILTER_LAYOUT	3U

static int iwifi_legacy_channel_valid(uint8_t channel);
static int iwifi_legacy_station_block_ack_valid(const struct intel_wifi_assoc_legacy_station *station);
static const struct intel_wifi_assoc_link *iwifi_legacy_link(const struct intel_wifi_assoc_state *state);
static uint8_t iwifi_legacy_phy_widen_chains(const struct intel_wifi_assoc_state *state, const struct intel_wifi_assoc_link *link);
static int iwifi_legacy_edca_valid(const struct intel_wifi_assoc_edca *categories);
static enum intel_wifi_assoc_step iwifi_legacy_after_quota(const struct intel_wifi_assoc_state *state);
static enum intel_wifi_assoc_step iwifi_legacy_flush_step(const struct intel_wifi_assoc_state *state);
static unsigned iwifi_legacy_bits(uint8_t mask);
static int iwifi_legacy_address_valid(const uint8_t address[6]);
static void iwifi_legacy_edca_encode(const struct intel_wifi_assoc_profile *profile, uint8_t *output);
static void iwifi_legacy_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_legacy_put_le32(uint8_t *bytes, uint32_t value);
static uint32_t iwifi_legacy_get_le32(const uint8_t *bytes);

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

	/* Refuses a width or primary position the record cannot hold. */
	if (phy->width_code > IWIFI_LEGACY_WIDTH_CODE_MAX ||
	    phy->control_position > IWIFI_LEGACY_POSITION_MAX) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a primary position within a 20 MHz channel. */
	if (phy->width_code == 0U && phy->control_position != 0U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a payload too small for the command. */
	if (capacity < total)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the context word and the action; the apply time is 0. */
	kern_memset(payload, 0, total);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)phy->id |
			      (uint32_t)phy->color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, phy->action);

	/* Writes the channel record of the layout with its width and position. */
	band = IWIFI_LEGACY_BAND_5GHZ;
	if (phy->channel <= 14U)
		band = IWIFI_LEGACY_BAND_24GHZ;
	if (phy->layout == INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_NARROW) {
		/* Band, channel, width and control position, a byte each. */
		payload[IWIFI_LEGACY_RECORD_OFFSET] = band;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 1U] = phy->channel;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 2U] = phy->width_code;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 3U] = phy->control_position;
		tail = payload + IWIFI_LEGACY_RECORD_OFFSET + 4U;
	} else {
		/* The 32-bit channel, then band, width and control position. */
		iwifi_legacy_put_le32(payload + IWIFI_LEGACY_RECORD_OFFSET,
				      phy->channel);
		payload[IWIFI_LEGACY_RECORD_OFFSET + 4U] = band;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 5U] = phy->width_code;
		payload[IWIFI_LEGACY_RECORD_OFFSET + 6U] = phy->control_position;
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
 * Encodes a binding command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * binding.c (iwl_mvm_binding_cmd and iwl_mvm_binding_update: the short
 * layout without the LMAC word, the channel context in the first and the
 * last word, unused MAC slots invalid, and a removal that names no MAC
 * context).
 */
int
drv_intel_wifi_assoc_legacy_binding_encode(
	const struct intel_wifi_assoc_legacy_binding *binding,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint32_t phy_word;
	uint32_t mac_word;
	size_t index;

	/* Refuses missing arguments and an unknown action. */
	if (binding == NULL || payload == NULL || length == NULL ||
	    binding->action < INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD ||
	    binding->action > INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a MAC count that does not fit the action. */
	if (binding->action == INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE) {
		/* A removal unbinds the last MAC context. */
		if (binding->mac_count != 0U)
			return INTEL_WIFI_ASSOC_INVALID;
	} else {
		/* An addition or a modification binds one to three. */
		if (binding->mac_count == 0U ||
		    binding->mac_count > INTEL_WIFI_ASSOC_LEGACY_BINDING_MACS) {
			return INTEL_WIFI_ASSOC_INVALID;
		}
	}

	/* Refuses a MAC context id out of range. */
	for (index = 0U; index < binding->mac_count; index++) {
		/* The driver's MAC contexts are 0 to 3. */
		if (binding->mac_id[index] >= IWIFI_LEGACY_MAC_CONTEXTS)
			return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_BINDING_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the channel context word and the action. */
	phy_word = (uint32_t)binding->phy_id |
		   (uint32_t)binding->phy_color << IWIFI_LEGACY_COLOR_SHIFT;
	iwifi_legacy_put_le32(payload, phy_word);
	iwifi_legacy_put_le32(payload + 4U, binding->action);

	/* Writes each MAC slot: a bound context or the invalid word. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_LEGACY_BINDING_MACS; index++) {
		mac_word = IWIFI_LEGACY_CONTEXT_INVALID;
		if (index < binding->mac_count) {
			mac_word = (uint32_t)binding->mac_id[index] |
				   (uint32_t)binding->mac_color[index] << IWIFI_LEGACY_COLOR_SHIFT;
		}
		iwifi_legacy_put_le32(payload + 8U + index * 4U, mac_word);
	}

	/* Writes the channel context word again as the bound channel. */
	iwifi_legacy_put_le32(payload + 20U, phy_word);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_BINDING_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes a time quota command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * quota.c (iwl_mvm_update_quotas: every record starts invalid, the active
 * bindings share the fragments equally with no low-latency binding, the
 * remainder goes to the first binding with a share, and the longest
 * uninterrupted duration is 0).
 */
int
drv_intel_wifi_assoc_legacy_quota_encode(
	const struct intel_wifi_assoc_legacy_quota *quota,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint8_t *record;
	uint32_t share;
	uint32_t remainder;
	uint32_t amount;
	size_t index;

	/* Refuses missing arguments and too many bindings. */
	if (quota == NULL || payload == NULL || length == NULL ||
	    quota->binding_count > INTEL_WIFI_ASSOC_LEGACY_BINDINGS) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a binding id out of range (one binding per channel context). */
	for (index = 0U; index < quota->binding_count; index++) {
		/* Bindings are 0 to 3. */
		if (quota->binding_id[index] >= INTEL_WIFI_ASSOC_LEGACY_BINDINGS)
			return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_QUOTA_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Splits the fragments equally; nothing to split without bindings. */
	share = 0U;
	remainder = 0U;
	if (quota->binding_count != 0U) {
		share = IWIFI_LEGACY_QUOTA_FRAGMENTS / quota->binding_count;
		remainder = IWIFI_LEGACY_QUOTA_FRAGMENTS % quota->binding_count;
	}

	/* Writes each record: an active binding with its share, or invalid. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_QUOTA_SIZE);
	for (index = 0U; index < INTEL_WIFI_ASSOC_LEGACY_BINDINGS; index++) {
		record = payload + index * IWIFI_LEGACY_QUOTA_RECORD;
		if (index >= quota->binding_count) {
			iwifi_legacy_put_le32(record, IWIFI_LEGACY_CONTEXT_INVALID);
			continue;
		}

		/* The first binding also takes the remainder. */
		amount = share;
		if (index == 0U)
			amount += remainder;
		iwifi_legacy_put_le32(record,
				      (uint32_t)quota->binding_id[index] |
				      (uint32_t)quota->binding_color[index] << IWIFI_LEGACY_COLOR_SHIFT);
		iwifi_legacy_put_le32(record + 4U, amount);
	}

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_QUOTA_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes a station addition or modification.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_sta_send_to_fw: the stream and MIMO-protection masks
 * with the channel width and the A-MPDU masks for an HT peer, the address
 * and queues only on addition or on a queue change, the association id once
 * associated, and the U-APSD categories with an unlimited service period
 * for a WMM peer; iwl_mvm_add_int_sta_common: an internal station with no
 * flags and every TID barred; iwl_mvm_sta_rx_agg: a receive block-ack
 * session is opened with its TID, first sequence number and window, or
 * closed with its TID, by a modification that marks only that change).
 */
int
drv_intel_wifi_assoc_legacy_station_encode(
	const struct intel_wifi_assoc_legacy_station *station,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint32_t flags;
	uint32_t mask;
	uint8_t modify_mask;
	int link;
	int valid;

	/* Refuses missing arguments and numbers out of range. */
	if (station == NULL || payload == NULL || length == NULL ||
	    station->station_id >= INTEL_WIFI_ASSOC_LEGACY_STATIONS ||
	    station->mac_id > INTEL_WIFI_ASSOC_LEGACY_AUX_MAC_ID ||
	    station->modify > 1U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses another station type than the link and the auxiliary ones. */
	if (station->station_type != INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_LINK &&
	    station->station_type != INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_AUX) {
		return INTEL_WIFI_ASSOC_INVALID;
	}
	link = station->station_type == INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_LINK;

	/* Refuses a link station without a usable address or with bad parameters. */
	if (link) {
		/* The access point's address names one station. */
		valid = iwifi_legacy_address_valid(station->address);
		if (!valid || station->rx_streams == 0U ||
		    station->rx_streams > 3U ||
		    station->ampdu_factor > IWIFI_LEGACY_STA_AMPDU_EXPONENT_MAX ||
		    station->ampdu_density > 7U) {
			return INTEL_WIFI_ASSOC_INVALID;
		}

		/* A width beyond 160 MHz does not fit the flags' field. */
		if (station->width_code > IWIFI_LEGACY_WIDTH_CODE_MAX)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Only an HT peer's station flags carry a width. */
		if (station->width_code != 0U && !station->ht)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Refuses block-ack fields the command cannot carry. */
		valid = iwifi_legacy_station_block_ack_valid(station);
		if (!valid)
			return INTEL_WIFI_ASSOC_INVALID;
	} else {
		/* The auxiliary station has no peer: no width, TIDs or sessions. */
		if (station->width_code != 0U ||
		    station->modify_tid_disable != 0U ||
		    station->add_ba != 0U ||
		    station->remove_ba != 0U) {
			return INTEL_WIFI_ASSOC_INVALID;
		}
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_STA_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the operation, the barred TIDs, the MAC context and the number. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_STA_SIZE);
	payload[0] = station->modify;
	iwifi_legacy_put_le16(payload + 2U, station->tid_disable_tx);
	iwifi_legacy_put_le32(payload + 4U,
			      (uint32_t)station->mac_id |
			      (uint32_t)station->mac_color << IWIFI_LEGACY_COLOR_SHIFT);
	payload[16] = station->station_id;
	payload[35] = station->station_type;

	/* Writes the address and the queues on addition or on a queue change. */
	modify_mask = 0U;
	if (!station->modify || station->modify_queues) {
		/* A modification marks the queues as changed. */
		if (station->modify)
			modify_mask |= IWIFI_LEGACY_STA_MODIFY_QUEUES;
		kern_memcpy(payload + 8U, station->address, 6U);
		iwifi_legacy_put_le32(payload + 40U, station->queue_mask);
	}

	/* An internal station carries no flags: done. */
	if (!link) {
		payload[17] = modify_mask;
		*length = INTEL_WIFI_ASSOC_LEGACY_STA_SIZE;
		return INTEL_WIFI_ASSOC_OK;
	}

	/* Writes the streams and, for a peer that is not HT, the 20 MHz width. */
	flags = (uint32_t)(station->rx_streams - 1U) << IWIFI_LEGACY_STA_STREAMS_SHIFT;
	mask = IWIFI_LEGACY_STA_WIDTH_MASK | IWIFI_LEGACY_STA_STREAMS_MASK |
	       IWIFI_LEGACY_STA_RTS_MIMO;
	if (station->ht) {
		/* An HT peer's A-MPDU size exponent, density and channel width. */
		mask |= IWIFI_LEGACY_STA_AGG_MASK | IWIFI_LEGACY_STA_DENSITY_MASK;
		flags |= (uint32_t)station->ampdu_factor << IWIFI_LEGACY_STA_AGG_SHIFT |
			 (uint32_t)station->ampdu_density << IWIFI_LEGACY_STA_DENSITY_SHIFT |
			 (uint32_t)station->width_code << IWIFI_LEGACY_STA_WIDTH_SHIFT;
	}
	iwifi_legacy_put_le32(payload + 20U, flags);
	iwifi_legacy_put_le32(payload + 24U, mask);

	/* Writes the association id and the WMM service period. */
	iwifi_legacy_put_le16(payload + 36U, station->association_id);
	if (station->wme) {
		/* No U-APSD category; the service period is unlimited. */
		modify_mask |= IWIFI_LEGACY_STA_MODIFY_UAPSD;
		payload[46] = IWIFI_LEGACY_STA_SP_UNLIMITED;
	}

	/* A changed set of barred TIDs is marked as changed. */
	if (station->modify_tid_disable)
		modify_mask |= IWIFI_LEGACY_STA_MODIFY_TID_DISABLE;

	/* A receive session to open names its TID, first sequence and window. */
	if (station->add_ba) {
		modify_mask |= IWIFI_LEGACY_STA_MODIFY_ADD_BA;
		payload[28] = station->add_ba_tid;
		iwifi_legacy_put_le16(payload + 30U, station->add_ba_ssn);
		iwifi_legacy_put_le16(payload + 44U, station->rx_ba_window);
	}

	/* A receive session to close names its TID. */
	if (station->remove_ba) {
		modify_mask |= IWIFI_LEGACY_STA_MODIFY_REMOVE_BA;
		payload[29] = station->remove_ba_tid;
	}
	payload[17] = modify_mask;

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_STA_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the removal of a station.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_rm_sta_common: the station number and three zero bytes).
 */
int
drv_intel_wifi_assoc_legacy_station_remove_encode(
	uint8_t station_id,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments and a station number out of range. */
	if (payload == NULL || length == NULL ||
	    station_id >= INTEL_WIFI_ASSOC_LEGACY_STATIONS) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the station number. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_SIZE);
	payload[0] = station_id;

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the modification that sets or clears a station's drain-flow flag.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_drain_sta: a modification naming the MAC context and the
 * station, with the drain-flow flag in the flags and alone in the flag
 * mask, answered with a station status).
 */
int
drv_intel_wifi_assoc_legacy_station_drain_encode(
	uint8_t station_id,
	uint8_t mac_id,
	uint8_t mac_color,
	uint8_t drain,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint32_t flags;

	/* Refuses missing arguments and numbers out of range. */
	if (payload == NULL || length == NULL ||
	    station_id >= INTEL_WIFI_ASSOC_LEGACY_STATIONS ||
	    mac_id > INTEL_WIFI_ASSOC_LEGACY_AUX_MAC_ID ||
	    drain > 1U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_STA_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* The flag is set to drain and cleared to stop draining. */
	flags = 0U;
	if (drain)
		flags = INTEL_WIFI_ASSOC_LEGACY_STA_DRAIN_FLOW;

	/* Writes a modification of the station that changes only that flag. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_STA_SIZE);
	payload[0] = 1U;
	iwifi_legacy_put_le32(payload + 4U,
			      (uint32_t)mac_id |
			      (uint32_t)mac_color << IWIFI_LEGACY_COLOR_SHIFT);
	payload[16] = station_id;
	iwifi_legacy_put_le32(payload + 20U, flags);
	iwifi_legacy_put_le32(payload + 24U, INTEL_WIFI_ASSOC_LEGACY_STA_DRAIN_FLOW);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_STA_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the flush of transmit queues.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * tx.c (iwl_mvm_flush_tx_path: the queue mask and the dump of the FIFO, the
 * command of a transport without the newer transmit interface).
 */
int
drv_intel_wifi_assoc_legacy_flush_encode(
	uint32_t queue_mask,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments and a mask of no queue or of the command queue. */
	if (payload == NULL || length == NULL ||
	    queue_mask == 0U ||
	    (queue_mask & 1U) != 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_FLUSH_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the queues and the dump of the FIFO. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_FLUSH_SIZE);
	iwifi_legacy_put_le32(payload, queue_mask);
	iwifi_legacy_put_le16(payload + 4U, (uint16_t)INTEL_WIFI_ASSOC_LEGACY_FLUSH_DUMP_FIFO);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_FLUSH_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the addition of a time event.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * time-event.c (iwl_mvm_protect_session: applied at once, not fragmented,
 * interval 1, one repetition, reporting the start and the end and
 * starting immediately).
 */
int
drv_intel_wifi_assoc_legacy_time_event_encode(
	const struct intel_wifi_assoc_legacy_time_event *event,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments and values out of range. */
	if (event == NULL || payload == NULL || length == NULL ||
	    event->mac_id >= IWIFI_LEGACY_MAC_CONTEXTS ||
	    event->event_type >= IWIFI_LEGACY_EVENT_TYPES ||
	    event->duration_tu == 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the MAC context, the action and the event type. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)event->mac_id |
			      (uint32_t)event->mac_color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD);
	iwifi_legacy_put_le32(payload + 8U, event->event_type);

	/* Writes the delay, the interval, the duration and the one repetition. */
	iwifi_legacy_put_le32(payload + 16U, event->max_delay_tu);
	iwifi_legacy_put_le32(payload + 24U, 1U);
	iwifi_legacy_put_le32(payload + 28U, event->duration_tu);
	payload[32] = 1U;
	iwifi_legacy_put_le16(payload + 34U, IWIFI_LEGACY_EVENT_POLICY);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the removal of a time event.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * time-event.c (iwl_mvm_remove_time_event: the unique id in the event's
 * id word, the rest zero).
 */
int
drv_intel_wifi_assoc_legacy_time_event_remove_encode(
	uint8_t mac_id,
	uint8_t mac_color,
	uint32_t unique_id,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments and a MAC context out of range. */
	if (payload == NULL || length == NULL ||
	    mac_id >= IWIFI_LEGACY_MAC_CONTEXTS) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the MAC context, the action and the unique id. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE);
	iwifi_legacy_put_le32(payload,
			      (uint32_t)mac_id | (uint32_t)mac_color << IWIFI_LEGACY_COLOR_SHIFT);
	iwifi_legacy_put_le32(payload + 4U, INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE);
	iwifi_legacy_put_le32(payload + 8U, unique_id);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Decodes the status answer of a binding or station command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * utils.c (iwl_mvm_send_cmd_status: the answer is exactly one word).
 */
int
drv_intel_wifi_assoc_legacy_status_decode(
	const uint8_t *answer,
	size_t length,
	uint32_t *status)
{
	/* Refuses missing arguments. */
	if (answer == NULL || status == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses an answer that is not one word. */
	if (length != INTEL_WIFI_ASSOC_LEGACY_STATUS_SIZE)
		return INTEL_WIFI_ASSOC_TRUNCATED;

	/* Succeeded: publishes the status. */
	*status = iwifi_legacy_get_le32(answer);
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Decodes the answer to a time event command.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * time-event.c (iwl_mvm_time_event_response: the answer has exactly its
 * own length).
 */
int
drv_intel_wifi_assoc_legacy_time_answer_decode(
	const uint8_t *answer,
	size_t length,
	struct intel_wifi_assoc_legacy_time_answer *decoded)
{
	uint32_t context;

	/* Refuses missing arguments. */
	if (answer == NULL || decoded == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses an answer of another length. */
	if (length != INTEL_WIFI_ASSOC_LEGACY_TIME_ANSWER_SIZE)
		return INTEL_WIFI_ASSOC_TRUNCATED;

	/* Reads the status, the event type, the unique id and the context. */
	decoded->status = iwifi_legacy_get_le32(answer);
	decoded->event_type = iwifi_legacy_get_le32(answer + 4U);
	decoded->unique_id = iwifi_legacy_get_le32(answer + 8U);
	context = iwifi_legacy_get_le32(answer + 12U);
	decoded->mac_id = (uint8_t)context;
	decoded->mac_color = (uint8_t)(context >> IWIFI_LEGACY_COLOR_SHIFT);

	/* Succeeded: the answer is decoded. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Decodes a time event notice.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * time-event.c (iwl_mvm_te_notif: the notice has exactly its own length).
 */
int
drv_intel_wifi_assoc_legacy_time_notice_decode(
	const uint8_t *notice,
	size_t length,
	struct intel_wifi_assoc_legacy_time_notice *decoded)
{
	uint32_t context;

	/* Refuses missing arguments. */
	if (notice == NULL || decoded == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a notice of another length. */
	if (length != INTEL_WIFI_ASSOC_LEGACY_TIME_NOTICE_SIZE)
		return INTEL_WIFI_ASSOC_TRUNCATED;

	/* Reads the time stamp, the ids, the context, the action and the status. */
	decoded->timestamp = iwifi_legacy_get_le32(notice);
	decoded->session_id = iwifi_legacy_get_le32(notice + 4U);
	decoded->unique_id = iwifi_legacy_get_le32(notice + 8U);
	context = iwifi_legacy_get_le32(notice + 12U);
	decoded->mac_id = (uint8_t)context;
	decoded->mac_color = (uint8_t)(context >> IWIFI_LEGACY_COLOR_SHIFT);
	decoded->action = iwifi_legacy_get_le32(notice + 16U);
	decoded->status = iwifi_legacy_get_le32(notice + 20U);

	/* Succeeded: the notice is decoded. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes a transmit queue setup.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_enable_txq: the station, TID, queue, FIFO, window and the
 * transport's start as the first sequence number, and whether the queue
 * aggregates; iwl_mvm_disable_txq: a disabling names the station, TID and
 * queue only).
 */
int
drv_intel_wifi_assoc_legacy_queue_encode(
	const struct intel_wifi_assoc_legacy_queue *queue,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments and numbers out of range. */
	if (queue == NULL || payload == NULL || length == NULL ||
	    queue->queue == 0U ||
	    queue->queue >= INTEL_WIFI_ASSOC_LEGACY_QUEUES ||
	    queue->station_id >= INTEL_WIFI_ASSOC_LEGACY_STATIONS ||
	    queue->tid >= INTEL_WIFI_ASSOC_LEGACY_TIDS ||
	    queue->enable > 1U ||
	    queue->fifo >= INTEL_WIFI_ASSOC_LEGACY_FIFOS ||
	    queue->aggregate > 1U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses to aggregate on a queue that is being disabled. */
	if (!queue->enable && queue->aggregate != 0U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_QUEUE_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the station, the TID, the queue and the action. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_QUEUE_SIZE);
	payload[1] = queue->station_id;
	payload[2] = queue->tid;
	payload[3] = queue->queue;
	payload[4] = queue->enable;

	/* An enabled queue also gets its aggregation, FIFO, window and first sequence. */
	if (queue->enable) {
		payload[5] = queue->aggregate;
		payload[6] = queue->fifo;
		payload[7] = queue->window;
		iwifi_legacy_put_le16(payload + 8U, queue->ssn);
	}

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_QUEUE_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the beacon filter with filtering off.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * power.c (_iwl_mvm_disable_beacon_filter and
 * iwl_mvm_beacon_filter_send_cmd: the whole command zero, of the shorter
 * length when the image lacks the long thresholds).
 */
int
drv_intel_wifi_assoc_legacy_beacon_filter_encode(
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	/* Refuses missing arguments. */
	if (payload == NULL || length == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the command: every field zero, filtering off. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_SIZE);

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the smart-FIFO configuration.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sf.c (iwl_mvm_sf_update and iwl_mvm_fill_sf_command: initial-off with no
 * bound interface; full-on once the one station is associated with a known
 * DTIM period, with the legacy-rate watermark for a peer that is not HT and
 * the managed station's timers).
 */
int
drv_intel_wifi_assoc_legacy_smart_fifo_encode(
	uint8_t associated,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	static const uint32_t station_timers[IWIFI_LEGACY_SF_KINDS][2] = {
		{2016U, 320U}, {2016U, 320U}, {10016U, 2016U}, {2016U, 320U},
		{2016U, 320U}};
	uint32_t aging;
	uint32_t idle;
	unsigned index;

	/* Refuses missing arguments and an unknown state. */
	if (payload == NULL || length == NULL || associated > 1U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a payload too small for the command. */
	if (capacity < INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Writes the state and the two watermarks. */
	kern_memset(payload, 0, INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_SIZE);
	if (associated) {
		iwifi_legacy_put_le32(payload, IWIFI_LEGACY_SF_FULL_ON);
		iwifi_legacy_put_le32(payload + 8U, IWIFI_LEGACY_SF_MARK_LEGACY);
	} else {
		iwifi_legacy_put_le32(payload, IWIFI_LEGACY_SF_INIT_OFF);
		iwifi_legacy_put_le32(payload + 8U, IWIFI_LEGACY_SF_MARK_MIMO2);
	}
	iwifi_legacy_put_le32(payload + 4U, IWIFI_LEGACY_SF_MARK_SCAN);

	/* Writes the long-delay timers, then the full-on aging and idle timers. */
	for (index = 0U; index < IWIFI_LEGACY_SF_KINDS; index++) {
		/* The managed station's timers, or the defaults. */
		if (associated) {
			aging = station_timers[index][0];
			idle = station_timers[index][1];
		} else {
			aging = IWIFI_LEGACY_SF_AGING_DEFAULT;
			idle = IWIFI_LEGACY_SF_IDLE_DEFAULT;
		}
		iwifi_legacy_put_le32(payload + 12U + index * 8U, IWIFI_LEGACY_SF_LONG_DELAY);
		iwifi_legacy_put_le32(payload + 16U + index * 8U, IWIFI_LEGACY_SF_LONG_DELAY);
		iwifi_legacy_put_le32(payload + 52U + index * 8U, aging);
		iwifi_legacy_put_le32(payload + 56U + index * 8U, idle);
	}

	/* Succeeded: publishes the length. */
	*length = INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_SIZE;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Checks that api is an older image whose association commands are encoded
 * here, and records the session's choices.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sf.c (iwl_mvm_sf_update: nothing is sent when the image runs the smart
 * FIFO itself) and mvm/quota.c (iwl_mvm_update_quotas: nothing is sent when
 * the image shares the air time itself).
 */
int
drv_intel_wifi_assoc_legacy_select(
	const struct intel_wifi_fw_api *api,
	struct intel_wifi_assoc_legacy_session *session)
{
	uint32_t offload;

	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses an image of another command set. */
	if (api->station_api != INTEL_WIFI_STATION_API_LEGACY)
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Refuses a channel context or station layout not encoded here. */
	if ((api->phy_context_layout != INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_NARROW &&
	     api->phy_context_layout != INTEL_WIFI_ASSOC_LEGACY_PHY_LAYOUT_WIDE) ||
	    api->add_sta_layout != INTEL_WIFI_ASSOC_LEGACY_STA_SIZE) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses a time event or beacon filter layout not encoded here. */
	if (api->session_layout != IWIFI_LEGACY_TIME_EVENT_LAYOUT ||
	    api->beacon_filter_layout != IWIFI_LEGACY_BEACON_FILTER_LAYOUT) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Succeeded: records the choices when asked. */
	if (session != NULL) {
		/* The layout and the two optional commands. */
		offload = api->api_words[INTEL_WIFI_ASSOC_LEGACY_API_SMART_FIFO_OFFLOAD / 32U] &
			  (UINT32_C(1) << (INTEL_WIFI_ASSOC_LEGACY_API_SMART_FIFO_OFFLOAD % 32U));
		session->phy_layout = api->phy_context_layout;
		session->send_time_quota = api->send_time_quota != 0U;
		session->send_smart_fifo = offload == 0U;
	}
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Reports whether the older images' commands can carry an agreed link (see
 * the header for the contract).
 */
int
drv_intel_wifi_assoc_legacy_link_valid(
	const struct intel_wifi_assoc_link *link)
{
	int valid;

	/* Refuses a missing link. */
	if (link == NULL)
		return 0;

	/* An association without a link carries nothing more. */
	if (link->valid == 0U)
		return 1;

	/* Refuses a width the older images do not run: 160 MHz and wider. */
	if (link->width_code > IWIFI_LEGACY_LINK_WIDTH_CODE_MAX)
		return 0;

	/* Refuses flags other than 0 or 1. */
	if (link->qos > 1U ||
	    link->ht > 1U ||
	    link->protection > 1U ||
	    link->mimo > 1U) {
		return 0;
	}

	/* Refuses A-MPDU limits beyond the station command's fields. */
	if (link->ampdu_spacing > 7U || link->ampdu_exponent > 7U)
		return 0;

	/* The data queue belongs to the transport and the HE link is not carried. */
	if (link->data_queue != 0U || link->he != 0U)
		return 0;

	/* The primary channel's position must be one the width has. */
	switch (link->width_code) {
	case 0U:
		/* A 20 MHz channel has its primary channel at the only position. */
		if (link->position != 0U)
			return 0;
		break;
	case 1U:
		/* A 40 MHz channel has its primary channel below or above the centre. */
		if (link->position != 0U && link->position != 4U)
			return 0;
		break;
	default:
		/* An 80 MHz channel has two positions below the centre and two above. */
		if (link->position != 0U &&
		    link->position != 1U &&
		    link->position != 4U &&
		    link->position != 5U) {
			return 0;
		}
		break;
	}

	/* Checks the access point's parameters of the four categories. */
	if (link->qos != 0U) {
		valid = iwifi_legacy_edca_valid(link->edca);
		if (!valid)
			return 0;
	}

	/* The link is carried. */
	return 1;
}

/*
 * Reports whether the older images' commands can carry profile: 1 when they
 * can, 0 when not.
 */
int
drv_intel_wifi_assoc_legacy_profile_valid(
	const struct intel_wifi_assoc_profile *profile)
{
	/* Refuses a missing profile. */
	if (profile == NULL)
		return 0;

	/* Refuses no or too many transmit chains and a zero listen interval. */
	if (profile->tx_chain_mask == 0U || profile->tx_chain_mask > 0x0fU ||
	    profile->listen_interval == 0U) {
		return 0;
	}

	/* Refuses acknowledgment rates the MAC context cannot carry. */
	if (profile->cck_ack_rates > 0x0fU || profile->ofdm_ack_rates == 0U)
		return 0;

	/* The profile is valid. */
	return 1;
}

/*
 * Encodes the command of state's current step.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac80211.c (iwl_mvm_mac_add_interface, iwl_mvm_assign_vif_chanctx,
 * iwl_mvm_protect_assoc, iwl_mvm_bss_info_changed_station and
 * iwl_mvm_unassign_vif_chanctx), mvm/sta.c (iwl_mvm_add_sta,
 * iwl_mvm_sta_alloc_queue: the station is added without queues, each queue
 * is enabled and then the station names its queues; iwl_mvm_update_sta;
 * iwl_mvm_disable_txq and iwl_mvm_rm_sta), mvm/binding.c (status answer)
 * and mvm/time-event.c (iwl_mvm_remove_time_event).
 */
int
drv_intel_wifi_assoc_legacy_step_encode(
	const struct intel_wifi_assoc_state *state,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_profile *profile;
	const struct intel_wifi_assoc_link *link;
	struct intel_wifi_assoc_profile linked_profile;
	struct intel_wifi_assoc_legacy_mac mac;
	struct intel_wifi_assoc_legacy_phy phy;
	struct intel_wifi_assoc_legacy_binding binding;
	struct intel_wifi_assoc_legacy_quota quota;
	struct intel_wifi_assoc_legacy_station station;
	struct intel_wifi_assoc_legacy_queue queue;
	struct intel_wifi_assoc_legacy_time_event event;
	uint32_t beacon_ms;
	uint8_t dtim_period;
	uint8_t queue_number;
	uint8_t queue_index;
	uint8_t queue_bit;
	uint8_t enable;
	uint8_t associated;
	uint8_t *payload;
	size_t capacity;
	size_t length;
	int is_queue;
	int result;

	/* Refuses missing arguments. */
	if (state == NULL || command == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* The narrow header of the classic group; the answer is not read. */
	profile = &state->profile;
	command->header = INTEL_WIFI_ASSOC_HEADER_LEGACY;
	command->group = INTEL_WIFI_ASSOC_FAMILY_CLASSIC;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_IGNORED;
	payload = command->payload;
	capacity = sizeof(command->payload);
	length = 0U;

	/* The MAC context the steps name. */
	kern_memset(&mac, 0, sizeof(mac));
	mac.id = IWIFI_LEGACY_CONTEXT_ID;
	mac.color = IWIFI_LEGACY_CONTEXT_COLOR;
	mac.profile = profile;
	mac.listen_interval = profile->listen_interval;

	/* The access point's station the steps name. */
	kern_memset(&station, 0, sizeof(station));
	station.station_id = INTEL_WIFI_ASSOC_LEGACY_STATION_ID;
	station.mac_id = IWIFI_LEGACY_CONTEXT_ID;
	station.mac_color = IWIFI_LEGACY_CONTEXT_COLOR;
	station.station_type = INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_LINK;
	kern_memcpy(station.address, profile->bssid, 6U);
	station.tid_disable_tx = IWIFI_LEGACY_TIDS_BARRED;
	station.rx_streams = 1U;
	station.wme = profile->qos;

	/* A queue step needs the transport's part done first. */
	is_queue = drv_intel_wifi_assoc_legacy_step_queue(state->step, &queue_number, &queue_index, &enable);
	if (is_queue) {
		/* The queue's bit in the transport's records. */
		queue_bit = (uint8_t)(1U << queue_index);

		/* An enable needs the start, a disable the stop. */
		if (enable && (state->legacy.queue_started & queue_bit) == 0U)
			return INTEL_WIFI_ASSOC_INVALID;
		if (!enable && (state->legacy.queue_stopped & queue_bit) == 0U)
			return INTEL_WIFI_ASSOC_INVALID;

		/* The station, TID, FIFO, window and the transport's start. */
		kern_memset(&queue, 0, sizeof(queue));
		queue.queue = queue_number;
		queue.station_id = INTEL_WIFI_ASSOC_LEGACY_STATION_ID;
		queue.tid = INTEL_WIFI_ASSOC_LEGACY_DATA_TID;
		if (queue_index == 1U)
			queue.tid = INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_TID;
		queue.enable = enable;
		if (enable) {
			/* The best effort FIFO and the transport's start. */
			queue.fifo = IWIFI_LEGACY_QUEUE_FIFO;
			queue.window = IWIFI_LEGACY_QUEUE_WINDOW;
			queue.ssn = state->legacy.queue_ssn[queue_index];
		}
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_QUEUE_OPCODE;
		result = drv_intel_wifi_assoc_legacy_queue_encode(&queue, payload, capacity, &length);
		command->payload_length = length;
		return result;
	}

	/* Encodes the step's command. */
	switch (state->step) {
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_DISASSOCIATE:
		/* Adds the MAC context, or tells it the association. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_MAC_OPCODE;
		mac.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_MODIFY;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD)
			mac.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE) {
			mac.update = &state->update;

			/*
			 * An agreed link replaces the association request's QoS
			 * and EDCA with the access point's, and tells the MAC
			 * context the link is HT and how much it protects.  A
			 * link without QoS keeps the profile's EDCA records.
			 */
			link = iwifi_legacy_link(state);
			if (link != NULL) {
				linked_profile = *profile;
				linked_profile.qos = link->qos;
				if (link->qos != 0U) {
					kern_memcpy(linked_profile.edca,
						    link->edca,
						    sizeof(linked_profile.edca));
				}
				mac.profile = &linked_profile;
				mac.ht = link->ht;
				mac.ht_protection = link->protection;
			}
		}
		result = drv_intel_wifi_assoc_legacy_mac_encode(&mac, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_REMOVE:
		/* Removes the MAC context. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_MAC_OPCODE;
		result = drv_intel_wifi_assoc_legacy_mac_remove_encode(IWIFI_LEGACY_CONTEXT_ID, IWIFI_LEGACY_CONTEXT_COLOR, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_ADD:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN:
		/* Adds, removes or widens the channel context on the session's channel. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_PHY_OPCODE;
		kern_memset(&phy, 0, sizeof(phy));
		phy.id = IWIFI_LEGACY_CONTEXT_ID;
		phy.color = IWIFI_LEGACY_CONTEXT_COLOR;
		phy.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_REMOVE)
			phy.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE;
		phy.layout = state->legacy.phy_layout;
		phy.channel = profile->channel;
		phy.tx_chain_mask = profile->tx_chain_mask;
		phy.rx_chain_mask = profile->rx_chain_mask;
		phy.chains_static = 1U;
		phy.chains_dynamic = 1U;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN) {
			/* The channel context takes the agreed link's width and position. */
			link = iwifi_legacy_link(state);
			if (link == NULL)
				return INTEL_WIFI_ASSOC_INVALID;
			phy.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_MODIFY;
			phy.width_code = link->width_code;
			phy.control_position = link->position;
			phy.chains_dynamic = iwifi_legacy_phy_widen_chains(state, link);
		}
		result = drv_intel_wifi_assoc_legacy_phy_encode(&phy, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_REMOVE:
		/* Binds the MAC context to the channel context, or unbinds it. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_BINDING_OPCODE;
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_STATUS_ZERO;
		kern_memset(&binding, 0, sizeof(binding));
		binding.phy_id = IWIFI_LEGACY_CONTEXT_ID;
		binding.phy_color = IWIFI_LEGACY_CONTEXT_COLOR;
		binding.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_REMOVE;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD) {
			/* The one MAC context. */
			binding.action = INTEL_WIFI_ASSOC_LEGACY_ACTION_ADD;
			binding.mac_count = 1U;
			binding.mac_id[0] = IWIFI_LEGACY_CONTEXT_ID;
			binding.mac_color[0] = IWIFI_LEGACY_CONTEXT_COLOR;
		}
		result = drv_intel_wifi_assoc_legacy_binding_encode(&binding, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_IDLE:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_RELEASE:
		/* Gives the binding all the air time once associated, else none. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_QUOTA_OPCODE;
		kern_memset(&quota, 0, sizeof(quota));
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE) {
			/* The one binding. */
			quota.binding_count = 1U;
			quota.binding_id[0] = IWIFI_LEGACY_CONTEXT_ID;
			quota.binding_color[0] = IWIFI_LEGACY_CONTEXT_COLOR;
		}
		result = drv_intel_wifi_assoc_legacy_quota_encode(&quota, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_QUEUES:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ASSOCIATE:
		/* Adds the station, names its queues, or gives its association id. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_STA_OPCODE;
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_STATION;
		if (state->step != INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD) {
			/* The two queues, and the association id once associated. */
			station.modify = 1U;
			station.queue_mask = UINT32_C(1) << INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE |
					     UINT32_C(1) << INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_QUEUE;
			if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_QUEUES) {
				station.modify_queues = 1U;
			} else {
				station.association_id = state->update.association_id;

				/*
				 * An agreed link tells the firmware the access
				 * point's streams, HT limits, width and WMM.
				 */
				link = iwifi_legacy_link(state);
				if (link != NULL) {
					if (link->mimo != 0U)
						station.rx_streams = 2U;
					station.ht = link->ht;
					station.ampdu_factor = link->ampdu_exponent;
					station.ampdu_density = link->ampdu_spacing;
					station.wme = link->qos;
					if (link->ht != 0U)
						station.width_code = link->width_code;
				}
			}
		}
		result = drv_intel_wifi_assoc_legacy_station_encode(&station, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE:
		/* Sets the started data queue up again so that it builds aggregates. */
		link = iwifi_legacy_link(state);

		/* Only an agreed QoS link has traffic to aggregate. */
		if (link == NULL || link->qos == 0U)
			return INTEL_WIFI_ASSOC_INVALID;

		/* The setup names the first sequence number of a started queue. */
		if ((state->legacy.queue_started & 0x01U) == 0U)
			return INTEL_WIFI_ASSOC_INVALID;

		command->opcode = INTEL_WIFI_ASSOC_LEGACY_QUEUE_OPCODE;
		kern_memset(&queue, 0, sizeof(queue));
		queue.queue = INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE;
		queue.station_id = INTEL_WIFI_ASSOC_LEGACY_STATION_ID;
		queue.tid = INTEL_WIFI_ASSOC_LEGACY_DATA_TID;
		queue.enable = 1U;
		queue.fifo = IWIFI_LEGACY_QUEUE_FIFO;
		queue.window = IWIFI_LEGACY_QUEUE_WINDOW;
		queue.ssn = state->legacy.queue_ssn[0];
		queue.aggregate = 1U;
		result = drv_intel_wifi_assoc_legacy_queue_encode(&queue, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_UNDRAIN:
		/* Tells the station to drain its frames, or to stop draining. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_STA_OPCODE;
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_STATION;
		enable = 0U;
		if (state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN)
			enable = 1U;
		result = drv_intel_wifi_assoc_legacy_station_drain_encode(INTEL_WIFI_ASSOC_LEGACY_STATION_ID,
									  IWIFI_LEGACY_CONTEXT_ID,
									  IWIFI_LEGACY_CONTEXT_COLOR,
									  enable,
									  payload,
									  capacity,
									  &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH:
		/* Flushes the station's two transmit queues. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_FLUSH_OPCODE;
		result = drv_intel_wifi_assoc_legacy_flush_encode(UINT32_C(1) << INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE |
								  UINT32_C(1) << INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_QUEUE,
								  payload,
								  capacity,
								  &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_REMOVE:
		/* Removes the station. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_REMOVE_STA_OPCODE;
		result = drv_intel_wifi_assoc_legacy_station_remove_encode(INTEL_WIFI_ASSOC_LEGACY_STATION_ID, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_ADD:
		/* Protects the connection exchange. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_OPCODE;
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_TIME_EVENT;
		kern_memset(&event, 0, sizeof(event));
		event.mac_id = IWIFI_LEGACY_CONTEXT_ID;
		event.mac_color = IWIFI_LEGACY_CONTEXT_COLOR;
		event.event_type = INTEL_WIFI_ASSOC_LEGACY_EVENT_ASSOC;
		event.max_delay_tu = IWIFI_LEGACY_EVENT_DELAY_TU;
		event.duration_tu = IWIFI_LEGACY_EVENT_DURATION_TU;
		result = drv_intel_wifi_assoc_legacy_time_event_encode(&event, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_REMOVE:
		/* Removes the time event by the unique id its answer gave. */
		if (!state->legacy.time_event_valid)
			return INTEL_WIFI_ASSOC_INVALID;
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_TIME_EVENT_OPCODE;
		result = drv_intel_wifi_assoc_legacy_time_event_remove_encode(IWIFI_LEGACY_CONTEXT_ID,
									      IWIFI_LEGACY_CONTEXT_COLOR,
									      state->legacy.time_event_id,
									      payload,
									      capacity,
									      &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_OFF:
		/* Moves the smart FIFO to full-on, or back to initial-off. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_OPCODE;
		associated = state->step == INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL;
		result = drv_intel_wifi_assoc_legacy_smart_fifo_encode(associated, payload, capacity, &length);
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_POWER:
		/* Power save off, keep-alive from the DTIM interval. */
		command->opcode = INTEL_WIFI_ASSOC_POWER_SAVE_OPCODE;
		dtim_period = state->update.dtim_period;
		if (dtim_period == 0U)
			dtim_period = profile->dtim_period;
		beacon_ms = ((uint32_t)profile->beacon_interval_tu * 1024U + 999U) / 1000U;
		result = drv_intel_wifi_assoc_mac_power_encode(dtim_period, beacon_ms, payload, capacity);
		length = INTEL_WIFI_ASSOC_POWER_SAVE_SIZE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MULTICAST:
		/* Passes all multicast of the network. */
		command->opcode = INTEL_WIFI_ASSOC_MULTICAST_LIST_OPCODE;
		result = drv_intel_wifi_assoc_mcast_filter_encode(profile->bssid, payload, capacity);
		length = INTEL_WIFI_ASSOC_MULTICAST_LIST_SIZE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BEACON_FILTER:
		/* Every beacon reaches the host. */
		command->opcode = INTEL_WIFI_ASSOC_LEGACY_BEACON_FILTER_OPCODE;
		result = drv_intel_wifi_assoc_legacy_beacon_filter_encode(payload, capacity, &length);
		break;
	default:
		/* Refuses a step that is not one of the older images'. */
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Reports a command the encoder refused. */
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Succeeded: the command is encoded. */
	command->payload_length = length;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Reports the step after state's current step in its stage, or STEP_NONE at
 * the end of the stage.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac80211.c (iwl_mvm_bss_info_changed_station: on association the
 * station is updated first, then the MAC context, the quota, the smart
 * FIFO when the DTIM period is known, and the power table) and mvm/sf.c
 * (iwl_mvm_sf_update).
 */
enum intel_wifi_assoc_step
drv_intel_wifi_assoc_legacy_step_next(
	const struct intel_wifi_assoc_state *state)
{
	const struct intel_wifi_assoc_link *link;

	/* Nothing follows without a state. */
	if (state == NULL)
		return INTEL_WIFI_ASSOC_STEP_NONE;

	/* Finds the next step of the stage. */
	switch (state->step) {
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_ADD;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_ADD:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD:
		/* The quota only when the image does not share the time itself. */
		if (state->legacy.send_time_quota)
			return INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_IDLE;
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_IDLE:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_ENABLE;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_ENABLE:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_ENABLE;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_ENABLE:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_QUEUES;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_QUEUES:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_ADD;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ASSOCIATE:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE:
		/* The quota only when the image does not share the time itself. */
		if (state->legacy.send_time_quota)
			return INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE;
		return iwifi_legacy_after_quota(state);
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE:
		return iwifi_legacy_after_quota(state);
	case INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_POWER;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_POWER:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_MULTICAST;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MULTICAST:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_BEACON_FILTER;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN:
		/* The widened channel is followed by the stage's first command. */
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ASSOCIATE;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BEACON_FILTER:
		/* A QoS link's data queue builds aggregates once the stage is done. */
		link = iwifi_legacy_link(state);
		if (link != NULL && link->qos != 0U)
			return INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE;
		return INTEL_WIFI_ASSOC_STEP_NONE;
	default:
		/* The time event and the aggregating queue end their stages. */
		return INTEL_WIFI_ASSOC_STEP_NONE;
	}
}

/*
 * Reports the removal of the newest object of state, or STEP_NONE.
 *
 * Before the first queue is disabled, the station's queues are emptied: the
 * station drains, the two queues are flushed, the transport waits for them
 * to empty (before the station stops draining, iwifi_assoc_queue_prepare)
 * and the station stops draining.  A queue disabled while the firmware
 * still holds its frames makes the firmware assert.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac80211.c (iwl_mvm_bss_info_changed_station on disassociation: the
 * smart FIFO first, then the quota and the MAC context; the station's
 * removal with its time event, iwl_mvm_unassign_vif_chanctx and
 * iwl_mvm_mac_remove_interface) and mvm/sta.c (iwl_mvm_rm_sta: drain, flush
 * of the station's queues, the wait for them to empty and undrain, then the
 * queues before the station).
 */
enum intel_wifi_assoc_step
drv_intel_wifi_assoc_legacy_rollback_step(
	const struct intel_wifi_assoc_state *state)
{
	/* The removals, newest object first, by the bit each removes. */
	static const struct {
		uint32_t resource;
		enum intel_wifi_assoc_step step;
	} order[] = {
		{IWIFI_LEGACY_RESOURCE_SMART_FIFO, INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_OFF},
		{IWIFI_LEGACY_RESOURCE_QUOTA, INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_RELEASE},
		{IWIFI_LEGACY_RESOURCE_ASSOCIATED, INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_DISASSOCIATE},
		{IWIFI_LEGACY_RESOURCE_TIME_EVENT, INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_REMOVE},
		{IWIFI_LEGACY_RESOURCE_MANAGEMENT_QUEUE,
		 INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_DISABLE},
		{IWIFI_LEGACY_RESOURCE_DATA_QUEUE, INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_DISABLE},
		{IWIFI_LEGACY_RESOURCE_STATION, INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_REMOVE},
		{IWIFI_LEGACY_RESOURCE_BINDING, INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_REMOVE},
		{IWIFI_LEGACY_RESOURCE_PHY, INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_REMOVE},
		{IWIFI_LEGACY_RESOURCE_MAC, INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_REMOVE}};
	enum intel_wifi_assoc_step flush;
	size_t index;

	/* Nothing to remove without a state. */
	if (state == NULL)
		return INTEL_WIFI_ASSOC_STEP_NONE;

	/* Finds the first object the session still holds. */
	for (index = 0U; index < sizeof(order) / sizeof(order[0]); index++) {
		/* An object the session no longer holds. */
		if ((state->resources & order[index].resource) == 0U)
			continue;

		/* A queue is disabled only once the queues are empty. */
		if (order[index].resource == IWIFI_LEGACY_RESOURCE_MANAGEMENT_QUEUE ||
		    order[index].resource == IWIFI_LEGACY_RESOURCE_DATA_QUEUE) {
			flush = iwifi_legacy_flush_step(state);
			if (flush != INTEL_WIFI_ASSOC_STEP_NONE)
				return flush;
		}

		/* The newest object left. */
		return order[index].step;
	}

	/* Nothing is left. */
	return INTEL_WIFI_ASSOC_STEP_NONE;
}

/*
 * Records the object step created or removed.
 */
void
drv_intel_wifi_assoc_legacy_step_mark(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step step,
	int certain)
{
	uint32_t created;
	uint32_t removed;

	/* Nothing to record without a state. */
	if (state == NULL)
		return;

	/* Finds what the step creates or removes. */
	created = 0U;
	removed = 0U;
	switch (step) {
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD:
		created = IWIFI_LEGACY_RESOURCE_MAC;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_ADD:
		created = IWIFI_LEGACY_RESOURCE_PHY;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_ADD:
		created = IWIFI_LEGACY_RESOURCE_BINDING;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ADD:
		created = IWIFI_LEGACY_RESOURCE_STATION;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_ENABLE:
		/* Only a queue the transport has started. */
		if ((state->legacy.queue_started & 0x01U) != 0U)
			created = IWIFI_LEGACY_RESOURCE_DATA_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_ENABLE:
		/* Only a queue the transport has started. */
		if ((state->legacy.queue_started & 0x02U) != 0U)
			created = IWIFI_LEGACY_RESOURCE_MANAGEMENT_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_ADD:
		/* Only an event with a known unique id that has not ended. */
		if (state->legacy.time_event_valid && !state->session_ended)
			created = IWIFI_LEGACY_RESOURCE_TIME_EVENT;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ASSOCIATE:
		created = IWIFI_LEGACY_RESOURCE_ASSOCIATED;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_ACTIVE:
		created = IWIFI_LEGACY_RESOURCE_QUOTA;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL:
		created = IWIFI_LEGACY_RESOURCE_SMART_FIFO;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_OFF:
		removed = IWIFI_LEGACY_RESOURCE_SMART_FIFO;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_QUOTA_RELEASE:
		removed = IWIFI_LEGACY_RESOURCE_QUOTA;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_DISASSOCIATE:
		removed = IWIFI_LEGACY_RESOURCE_ASSOCIATED;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_REMOVE:
		removed = IWIFI_LEGACY_RESOURCE_TIME_EVENT;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_DISABLE:
		removed = IWIFI_LEGACY_RESOURCE_MANAGEMENT_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_DISABLE:
		removed = IWIFI_LEGACY_RESOURCE_DATA_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_REMOVE:
		removed = IWIFI_LEGACY_RESOURCE_STATION;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_BINDING_REMOVE:
		removed = IWIFI_LEGACY_RESOURCE_BINDING;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_REMOVE:
		removed = IWIFI_LEGACY_RESOURCE_PHY;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_REMOVE:
		removed = IWIFI_LEGACY_RESOURCE_MAC;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN:
		/* The station drains; the queues are flushed next. */
		if (certain)
			state->legacy.flush_stage = INTEL_WIFI_ASSOC_LEGACY_FLUSH_DRAINING;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH:
		/* The queues are flushed; the transport waits for them next. */
		if (certain)
			state->legacy.flush_stage = INTEL_WIFI_ASSOC_LEGACY_FLUSH_FLUSHED;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_UNDRAIN:
		/* The station no longer drains; the queues may be disabled. */
		if (certain)
			state->legacy.flush_stage = INTEL_WIFI_ASSOC_LEGACY_FLUSH_DONE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN:
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE:
		/*
		 * Both change an object the session already holds (the
		 * channel context, the data queue), so the rollback's removal
		 * of that object undoes them and nothing new is recorded.
		 */
		break;
	default:
		break;
	}

	/* A command without a clear answer may have created, never removed. */
	state->resources |= created;
	if (certain) {
		/* A removed time event has ended. */
		state->resources &= ~removed;
		if (step == INTEL_WIFI_ASSOC_STEP_LEGACY_TIME_EVENT_REMOVE)
			state->session_ended = 1U;
	}
}

/*
 * Reports whether step enables or disables one of the session's queues.
 */
int
drv_intel_wifi_assoc_legacy_step_queue(
	enum intel_wifi_assoc_step step,
	uint8_t *queue,
	uint8_t *index,
	uint8_t *enable)
{
	uint8_t number;
	uint8_t which;
	uint8_t on;

	/* Finds the queue and the direction. */
	switch (step) {
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_ENABLE:
		number = INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE;
		which = 0U;
		on = 1U;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_ENABLE:
		number = INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_QUEUE;
		which = 1U;
		on = 1U;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_DISABLE:
		number = INTEL_WIFI_ASSOC_LEGACY_DATA_QUEUE;
		which = 0U;
		on = 0U;
		break;
	case INTEL_WIFI_ASSOC_STEP_LEGACY_MANAGEMENT_QUEUE_DISABLE:
		number = INTEL_WIFI_ASSOC_LEGACY_MANAGEMENT_QUEUE;
		which = 1U;
		on = 0U;
		break;
	default:
		/* Not a queue step. */
		return 0;
	}

	/* Succeeded: publishes the queue when asked. */
	if (queue != NULL)
		*queue = number;
	if (index != NULL)
		*index = which;
	if (enable != NULL)
		*enable = on;
	return 1;
}

/*
 * Accepts a time event notice for state.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * time-event.c (iwl_mvm_rx_time_event_notif and iwl_mvm_te_handle_notif:
 * a notice names its event by the unique id; a zero status means the
 * firmware could not schedule the event, and the end bit means it is over;
 * either clears the event) and mvm/mac80211.c (iwl_mvm_protect_assoc: the
 * connection exchange does not wait for the start).
 */
int
drv_intel_wifi_assoc_legacy_notice_accept(
	struct intel_wifi_assoc_state *state,
	const uint8_t *notice,
	size_t length)
{
	struct intel_wifi_assoc_legacy_time_notice decoded;
	int result;

	/* Refuses missing arguments. */
	if (state == NULL || notice == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a notice of another length. */
	result = drv_intel_wifi_assoc_legacy_time_notice_decode(notice, length, &decoded);
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Ignores a notice of another event or MAC context. */
	if (!state->legacy.time_event_valid ||
	    decoded.unique_id != state->legacy.time_event_id ||
	    decoded.mac_id != IWIFI_LEGACY_CONTEXT_ID ||
	    decoded.mac_color != IWIFI_LEGACY_CONTEXT_COLOR) {
		return INTEL_WIFI_ASSOC_EVENT_IGNORED;
	}

	/* Ignores the start of a scheduled event. */
	if (decoded.status != 0U &&
	    (decoded.action & INTEL_WIFI_ASSOC_LEGACY_NOTICE_END) == 0U) {
		return INTEL_WIFI_ASSOC_EVENT_IGNORED;
	}

	/* Refuses a second end. */
	if (state->session_ended)
		return INTEL_WIFI_ASSOC_DUPLICATE;

	/* Succeeded: the event is over and needs no removal. */
	state->session_ended = 1U;
	state->resources &= ~IWIFI_LEGACY_RESOURCE_TIME_EVENT;
	return INTEL_WIFI_ASSOC_SESSION_EXPIRED;
}

/*
 * Reports the association stage's step after the quota: the smart FIFO's
 * full-on when the image asks for it and the DTIM period is known, else the
 * power table.
 */
static enum intel_wifi_assoc_step
iwifi_legacy_after_quota(
	const struct intel_wifi_assoc_state *state)
{
	/* Full-on only when the image asks and the DTIM period is known. */
	if (state->legacy.send_smart_fifo && state->update.dtim_period != 0U)
		return INTEL_WIFI_ASSOC_STEP_LEGACY_SMART_FIFO_FULL;

	/* Otherwise the power table. */
	return INTEL_WIFI_ASSOC_STEP_LEGACY_POWER;
}

/*
 * Reports the next step that empties the station's queues before the first
 * of them is disabled, or STEP_NONE when they need no more: the station is
 * gone, no queue was started in the transport, or the emptying is done.
 */
static enum intel_wifi_assoc_step
iwifi_legacy_flush_step(
	const struct intel_wifi_assoc_state *state)
{
	/* Without the station or a started queue there is nothing to empty. */
	if ((state->resources & IWIFI_LEGACY_RESOURCE_STATION) == 0U ||
	    state->legacy.queue_started == 0U) {
		return INTEL_WIFI_ASSOC_STEP_NONE;
	}

	/* Each stage asks for the command that ends it. */
	switch (state->legacy.flush_stage) {
	case INTEL_WIFI_ASSOC_LEGACY_FLUSH_NONE:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN;
	case INTEL_WIFI_ASSOC_LEGACY_FLUSH_DRAINING:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH;
	case INTEL_WIFI_ASSOC_LEGACY_FLUSH_FLUSHED:
		return INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_UNDRAIN;
	default:
		/* The queues are empty, or as empty as the wait could make them. */
		return INTEL_WIFI_ASSOC_STEP_NONE;
	}
}

/*
 * Reports the link the session's association agreed, or NULL before the
 * association stage and when no link was agreed.
 */
static const struct intel_wifi_assoc_link *
iwifi_legacy_link(
	const struct intel_wifi_assoc_state *state)
{
	/* No answer of the access point yet. */
	if (!state->update_valid)
		return NULL;

	/* The answer agreed no link. */
	if (state->update.link.valid == 0U)
		return NULL;

	/* Reports the link. */
	return &state->update.link;
}

/*
 * Reports how many receive chains the widened channel context counts as
 * active: two for an HT link on an image with two receive chains, else one.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * mac80211.c (iwl_mvm_change_chanctx: the modified channel context is sent
 * with the static and the dynamic receive chain counts of the channel
 * context, and mvm/phy-ctxt.c iwl_mvm_phy_ctxt_changed).
 */
static uint8_t
iwifi_legacy_phy_widen_chains(
	const struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_link *link)
{
	/* A peer that is not HT is received on one chain. */
	if (!link->ht)
		return 1U;

	/* An image with a single receive chain has no second one to use. */
	if (iwifi_legacy_bits(state->profile.rx_chain_mask) < 2U)
		return 1U;

	/* Succeeded: two chains are active for an HT peer. */
	return 2U;
}

/*
 * Reports whether the block-ack fields of station fit the station command:
 * 1 when they do, 0 when not.
 */
static int
iwifi_legacy_station_block_ack_valid(
	const struct intel_wifi_assoc_legacy_station *station)
{
	/* Refuses flags other than 0 or 1. */
	if (station->modify_tid_disable > 1U ||
	    station->add_ba > 1U ||
	    station->remove_ba > 1U) {
		return 0;
	}

	/* An addition changes no session: the fields belong to a modification. */
	if (!station->modify) {
		if (station->modify_tid_disable != 0U ||
		    station->add_ba != 0U ||
		    station->remove_ba != 0U) {
			return 0;
		}
	}

	/* One command opens or closes a session, not both. */
	if (station->add_ba != 0U && station->remove_ba != 0U)
		return 0;

	/* Checks the session to open. */
	if (station->add_ba != 0U) {
		if (station->add_ba_tid > IWIFI_LEGACY_STA_BA_TID_MAX ||
		    station->add_ba_ssn > IWIFI_LEGACY_STA_BA_SSN_MAX ||
		    station->rx_ba_window < IWIFI_LEGACY_STA_BA_WINDOW_MIN ||
		    station->rx_ba_window > IWIFI_LEGACY_STA_BA_WINDOW_MAX) {
			return 0;
		}
	}

	/* Checks the session to close. */
	if (station->remove_ba != 0U) {
		if (station->remove_ba_tid > IWIFI_LEGACY_STA_BA_TID_MAX)
			return 0;
	}

	/* The fields are valid. */
	return 1;
}

/*
 * Reports whether four access categories' parameters fit the MAC context:
 * 1 when they do, 0 when not.
 */
static int
iwifi_legacy_edca_valid(
	const struct intel_wifi_assoc_edca *categories)
{
	size_t index;

	/* Checks every access category's parameters. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_EDCA_COUNT; index++) {
		/* Refuses out-of-range values and a reversed window. */
		if (categories[index].ecw_min > 15U ||
		    categories[index].ecw_max > 15U ||
		    categories[index].ecw_min > categories[index].ecw_max ||
		    categories[index].aifsn > 15U ||
		    categories[index].txop_32us > 2047U) {
			return 0;
		}
	}

	/* The parameters are valid. */
	return 1;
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

/* Reads a little-endian 32-bit word. */
static uint32_t
iwifi_legacy_get_le32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* The low byte comes first. */
	value = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
		(uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;

	/* Reports the word. */
	return value;
}
