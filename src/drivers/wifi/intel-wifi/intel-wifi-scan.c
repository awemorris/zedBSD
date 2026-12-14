/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi passive-scan codecs and state: the scan setup and request of
 * the unified API 89 image and of the two-image (8000 and 9000) images, and
 * the scan notifications.
 */

#include "intel-wifi-scan.h"
#include <kern/kcrt.h>

/*
 * The layout of the scan request (version 17), as byte offsets.
 *
 * drv_intel_wifi_scan_request_encode() fills it as follows:
 * - bytes 0 and 4: scan id and out-of-channel priority;
 * - the general section from byte 8: flags (16 bits) at +0, the two probing
 *   stays at +4 and +5, the adaptive default stays for 2.4 GHz, 5 GHz and
 *   the social channels at +6, +7 and +8 (2, 8 and 10), the adaptive budget
 *   at +10, the scan priority at +28 and the two listening stays at +32 and
 *   +33;
 * - the channel section from byte 44: its flags, the channel count, and the
 *   two access-point count overrides (10 and 2) at +2 and +3;
 * - one 8-byte entry per channel from byte 48: a 32-bit flag word whose bit
 *   30 holds the band (1 for 2.4 GHz, 0 for 5 GHz), the channel number at
 *   +4, the power spectral density limit 0x80 (none known) at +5 and the
 *   repetition count 1 at +6;
 * - the schedule from byte 584, of which the first plan runs once (its
 *   repetition count at +2 is 1);
 * - the probe template from byte 596.
 *
 * Version 18 has 68 channel entries instead of 67, so the schedule starts at
 * byte 592 and the probe template at byte 604; the rest is the same.  The
 * schedule is 12 bytes and the probe template 1344 bytes in both.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac_v17, struct iwl_scan_general_params_v11, struct
 * iwl_scan_channel_params_v7, struct iwl_scan_channel_cfg_umac, struct
 * iwl_scan_periodic_parms_v1 and struct iwl_scan_probe_params_v4); Linux
 * v7.3 of the same file (struct iwl_scan_req_umac_v18 and struct
 * iwl_scan_channel_params_v8).
 */
#define IWIFI_SCAN_GENERAL_OFFSET 8U
#define IWIFI_SCAN_CHANNEL_OFFSET 44U
#define IWIFI_SCAN_CHANNEL_CONFIG_OFFSET 48U
#define IWIFI_SCAN_CHANNEL_CONFIG_SIZE 8U
#define IWIFI_SCAN_PERIODIC_SIZE 12U
#define IWIFI_SCAN_PROBE_AREA 1344U
#define IWIFI_SCAN_SLOTS_V17 67U
#define IWIFI_SCAN_SLOTS_V18 68U
/*
 * The flag values of the scan request and the outcome codes of its
 * completion.
 *
 * The general flags set are REPORT_ALL (bit 1: pass every beacon and probe
 * response to the host, not only matches), REPORT_EACH_PASS (bit 2: send the
 * pass-finished notice), ADAPTIVE_STAY (bit 7: use the adaptive stay times of
 * the general section) and LISTEN_ONLY (bit 11: scan every channel passively).
 * CHANNELS_IN_GIVEN_ORDER (bit 5 of the channel section's flags) makes the
 * firmware visit the channels in the listed order.  A completion reports 1
 * when the scan finished and 2 when it was cancelled; anything else is a
 * failure.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (enum
 * iwl_umac_scan_general_flags_v2, enum iwl_scan_channel_flags and the scan
 * completion status).
 */
#define IWIFI_SCAN_FLAG_REPORT_ALL 0x02U
#define IWIFI_SCAN_FLAG_REPORT_EACH_PASS 0x04U
#define IWIFI_SCAN_FLAG_ADAPTIVE_STAY 0x80U
#define IWIFI_SCAN_FLAG_LISTEN_ONLY 0x0800U
#define IWIFI_SCAN_CHANNELS_IN_GIVEN_ORDER 0x20U
#define IWIFI_SCAN_24GHZ_BAND_FLAG 0x40000000U
#define IWIFI_SCAN_OUTCOME_FINISHED 1U
#define IWIFI_SCAN_OUTCOME_CANCELLED 2U

/*
 * The fields of the scan request of the two-image devices (versions 7 and
 * 8), as byte offsets, and the values written there.
 *
 * Both versions start with the request flags (0, a regular scan), the scan
 * id at 4, the out-of-channel priority at 8 (0) and the general flags at 12
 * (16 bits).  Version 7 has the probing, listening and fragmented stays at
 * 16, 17 and 18; version 8 has the probing stay of each band at 16 and 17,
 * the second flags at 21 and the listening stay of each band at 44 and 45.
 * Both have the adaptive default access-point counts for the other and the
 * social channels at 19 and 20, the adaptive budget at 22 (16 bits), the
 * out-of-channel and suspend times of each band at 24 and 32 (zero without
 * an associated interface) and the scan priority at 40.  The channel
 * section (flags, count) follows at 44 (version 7) or 48 (version 8), and
 * the channel entries 4 bytes later.  A channel entry holds the directed
 * SSID bits (32 bits, none for a passive scan), the channel number at 4 and
 * its repetition count (1) at 5.  The tail's first schedule plan runs once
 * (its repetition count at 2), and the probe template starts at 12 of the
 * tail.
 *
 * The general flags are those of a single passive scan reporting every
 * beacon and each pass, with adaptive stays: PASS_ALL (bit 2), PASSIVE (bit
 * 3), ITER_COMPLETE (bit 5) and ADAPTIVE_DWELL (bit 13).  Version 8 also
 * lets the firmware reorder the channels (bit 1 of the second flags).  The
 * stays are 10 TU probing, 110 TU listening and 44 TU fragmented, the
 * adaptive defaults 2 and 10 access points, the budget 300 TU and the
 * priority 6.  No energy-based skipping is asked for: every channel is
 * visited.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac v7 and v8, struct iwl_scan_channel_cfg_umac v1, struct
 * iwl_scan_req_umac_tail_v1, enum iwl_umac_scan_general_flags, enum
 * iwl_umac_scan_general_flags2 and enum iwl_scan_priority_ext) and
 * mvm/scan.c (IWL_SCAN_DWELL_ACTIVE, IWL_SCAN_DWELL_PASSIVE,
 * IWL_SCAN_DWELL_FRAGMENTED, IWL_SCAN_ADWELL_MAX_BUDGET_FULL_SCAN,
 * IWL_SCAN_ADWELL_DEFAULT_LB_N_APS, IWL_SCAN_ADWELL_DEFAULT_N_APS_SOCIAL
 * and the IWL_SCAN_TYPE_UNASSOC row of scan_timing).
 */
#define IWIFI_SCAN_LEGACY_GENERAL_FLAGS 0x202cU
#define IWIFI_SCAN_LEGACY_FLAGS2_REORDER 0x02U
#define IWIFI_SCAN_LEGACY_DWELL_ACTIVE 10U
#define IWIFI_SCAN_LEGACY_DWELL_PASSIVE 110U
#define IWIFI_SCAN_LEGACY_DWELL_FRAGMENTED 44U
#define IWIFI_SCAN_LEGACY_ADWELL_APS 2U
#define IWIFI_SCAN_LEGACY_ADWELL_APS_SOCIAL 10U
#define IWIFI_SCAN_LEGACY_ADWELL_BUDGET 300U
#define IWIFI_SCAN_LEGACY_PRIORITY 6U
#define IWIFI_SCAN_LEGACY_PROBE_OFFSET 12U

static int iwifi_scan_station_valid(const uint8_t address[6]);
static void iwifi_scan_request_write(const struct intel_wifi_scan_profile *profile, uint8_t *output, size_t slots);
static void iwifi_scan_profile_add(struct intel_wifi_scan_profile *profile, const struct intel_wifi_protocol_channel *candidate, const struct intel_wifi_runtime_mcc *mcc, size_t regulatory_index, int firmware_regulatory);
static int iwifi_scan_profile_valid(const struct intel_wifi_scan_profile *profile);
static void iwifi_scan_put_le32(uint8_t *bytes, uint32_t value);
static void iwifi_scan_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_scan_probe_encode(const struct intel_wifi_scan_profile *profile, uint8_t *probe, size_t band_parts);
static int iwifi_scan_event_header(const struct intel_wifi_scan_state *state, const struct intel_wifi_protocol_message *message, uint64_t now_us);
static int iwifi_scan_complete_decode(const struct intel_wifi_protocol_message *message, struct intel_wifi_scan_event *event);
static uint32_t iwifi_scan_get_le32(const uint8_t *bytes);
static int iwifi_scan_status_result(uint8_t status);
static int iwifi_scan_iteration_decode(const struct intel_wifi_protocol_message *message, struct intel_wifi_scan_event *event);

/*
 * Builds the scan profile from the NVM answer and, under a firmware regulatory
 * domain, the country answer.
 */
int
drv_intel_wifi_scan_profile_from_nvm(
	const struct intel_wifi_protocol_nvm *nvm,
	const struct intel_wifi_runtime_mcc *mcc,
	const uint8_t station_address[6],
	struct intel_wifi_scan_profile *profile)
{
	struct intel_wifi_scan_profile parsed;
	size_t index;
	int valid;

	/*
	 * Refuses missing arguments, a module without 2.4 GHz, channel counts out
	 * of range, and a firmware regulatory domain without a usable country
	 * answer.
	 */
	if (nvm == NULL ||
	    station_address == NULL ||
	    profile == NULL ||
	    !nvm->band_24_enabled ||
	    nvm->channel_24ghz_count >
		    INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT ||
	    nvm->channel_5ghz_count > INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT ||
	    (nvm->firmware_regulatory &&
	     (mcc == NULL ||
	      mcc->status > INTEL_WIFI_RUNTIME_COUNTRY_STATUS_MAX ||
	      mcc->channel_count == 0U ||
	      mcc->channel_count > INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT))) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses a station address that cannot send probe requests. */
	valid = iwifi_scan_station_valid(station_address);
	if (!valid)
		return INTEL_WIFI_SCAN_INVALID;

	/* Lists the usable 2.4 GHz channels. */
	kern_memset(&parsed, 0, sizeof(parsed));
	kern_memcpy(parsed.station_address, station_address, 6U);
	parsed.channel_width_mhz = INTEL_WIFI_SCAN_CHANNEL_WIDTH_MHZ;
	for (index = 0U; index < nvm->channel_24ghz_count; index++) {
		iwifi_scan_profile_add(&parsed, &nvm->channel_24ghz[index], mcc,
				       index, nvm->firmware_regulatory);
	}

	/* Lists the usable 5 GHz channels when the band is enabled. */
	if (nvm->band_52_enabled) {
		/*
		 * The 5 GHz entries follow the 14 of 2.4 GHz in the country
		 * answer.
		 */
		for (index = 0U; index < nvm->channel_5ghz_count; index++) {
			iwifi_scan_profile_add(
				&parsed, &nvm->channel_5ghz[index], mcc,
				INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT +
					index,
				nvm->firmware_regulatory);
		}
	}

	/* Refuses a profile without channels or with an impossible one. */
	valid = iwifi_scan_profile_valid(&parsed);
	if (!valid)
		return INTEL_WIFI_SCAN_UNSUPPORTED;

	/* Succeeded: publishes the profile. */
	*profile = parsed;
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Encodes the scan setup of a two-image device.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * scan.c (iwl_mvm_legacy_config_scan, iwl_mvm_fill_scan_config_v1 and
 * iwl_mvm_fill_channels: the 2.4 GHz channels then the 5 GHz channels, at
 * most as many as the image has slots, and the command as long as the
 * header and every slot) and iwl-nvm-parse.c (iwl_init_channel_map: with
 * the firmware deciding the regulatory domain every channel of an enabled
 * band is listed, otherwise only the valid ones).
 */
int
drv_intel_wifi_scan_config_legacy_encode(
	const struct intel_wifi_scan_config_legacy *config,
	uint8_t *payload,
	size_t capacity,
	size_t *length,
	size_t *channel_count)
{
	const struct intel_wifi_protocol_nvm *nvm;
	const struct intel_wifi_protocol_channel *channel;
	uint8_t *list;
	size_t total;
	size_t count;
	size_t index;
	int listed;

	/* Refuses missing arguments and missing chains. */
	if (config == NULL || config->nvm == NULL || payload == NULL ||
	    length == NULL || channel_count == NULL ||
	    config->tx_chains == 0U || config->rx_chains == 0U) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses no slot, or more slots than the count field holds. */
	if (config->channel_slots == 0U ||
	    config->channel_slots > INTEL_WIFI_SCAN_CONFIG_LEGACY_SLOT_LIMIT) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses a payload too small for the header and every slot. */
	total = INTEL_WIFI_SCAN_CONFIG_LEGACY_HEADER + config->channel_slots;
	if (capacity < total)
		return INTEL_WIFI_SCAN_OVERSIZED;

	/* Lists the channels, 2.4 GHz first, up to the slots. */
	nvm = config->nvm;
	kern_memset(payload, 0, total);
	list = payload + INTEL_WIFI_SCAN_CONFIG_LEGACY_HEADER;
	count = 0U;
	for (index = 0U; index < nvm->channel_24ghz_count &&
	     index < INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT; index++) {
		/* A channel is listed when valid, or always under the firmware's domain. */
		channel = &nvm->channel_24ghz[index];
		listed = channel->valid || config->firmware_regulatory;
		if (listed && count < config->channel_slots) {
			list[count] = channel->number;
			count++;
		}
	}
	for (index = 0U; nvm->band_52_enabled && index < nvm->channel_5ghz_count &&
	     index < INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT; index++) {
		/* The same rule within the enabled 5 GHz band. */
		channel = &nvm->channel_5ghz[index];
		listed = channel->valid || config->firmware_regulatory;
		if (listed && count < config->channel_slots) {
			list[count] = channel->number;
			count++;
		}
	}

	/* Refuses a setup without channels. */
	if (count == 0U)
		return INTEL_WIFI_SCAN_UNSUPPORTED;

	/* Writes the header. */
	iwifi_scan_put_le32(payload,
			    INTEL_WIFI_SCAN_CONFIG_LEGACY_FLAGS |
			    (uint32_t)count << INTEL_WIFI_SCAN_CONFIG_LEGACY_COUNT_SHIFT);
	iwifi_scan_put_le32(payload + 4U, config->tx_chains);
	iwifi_scan_put_le32(payload + 8U, config->rx_chains);
	iwifi_scan_put_le32(payload + 12U, INTEL_WIFI_SCAN_CONFIG_LEGACY_RATES);
	payload[24U] = INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_ACTIVE;
	payload[25U] = INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_PASSIVE;
	payload[26U] = INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_FRAGMENTED;
	payload[27U] = INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_EXTENDED;
	kern_memcpy(payload + 28U, config->station_address, 6U);
	payload[34U] = config->broadcast_station;
	payload[35U] = INTEL_WIFI_SCAN_CONFIG_LEGACY_CHANNEL_FLAGS;

	/* Succeeded: publishes the length and the channel count. */
	*length = total;
	*channel_count = count;
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Checks that the selected firmware layouts are the scan layouts encoded
 * here: setup 5 with request 17 or 18 of the unified images, or the older images' setup 1 with request
 * 7 or 8 over the image's channel slots.
 */
int
drv_intel_wifi_scan_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* The older images: their setup, request and channel slots. */
	if (api->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		if (api->scan_config_layout != INTEL_WIFI_SCAN_CONFIG_LEGACY_VERSION ||
		    (api->scan_request_layout != INTEL_WIFI_SCAN_REQUEST_LEGACY_V7 &&
		     api->scan_request_layout != INTEL_WIFI_SCAN_REQUEST_LEGACY_V8) ||
		    api->scan_channel_slots == 0U ||
		    api->scan_channel_slots > INTEL_WIFI_SCAN_REQUEST_LEGACY_SLOT_LIMIT) {
			return INTEL_WIFI_SCAN_UNSUPPORTED;
		}
		return INTEL_WIFI_SCAN_OK;
	}

	/* Refuses another scan setup layout. */
	if (api->scan_config_layout != INTEL_WIFI_SCAN_CONFIG_VERSION)
		return INTEL_WIFI_SCAN_UNSUPPORTED;

	/* Refuses another scan request layout. */
	if (api->scan_request_layout != INTEL_WIFI_SCAN_REQUEST_VERSION &&
	    api->scan_request_layout != INTEL_WIFI_SCAN_REQUEST_V18_VERSION)
		return INTEL_WIFI_SCAN_UNSUPPORTED;

	/* Succeeded: the scan commands are the ones encoded here. */
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Encodes the scan request of a profile (layout 17).
 */
int
drv_intel_wifi_scan_request_encode(
	const struct intel_wifi_scan_profile *profile,
	uint8_t output[INTEL_WIFI_SCAN_REQUEST_SIZE])
{
	int valid;

	/* Refuses an unusable profile. */
	valid = iwifi_scan_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses a missing output buffer. */
	if (output == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Writes the request with 67 channel slots. */
	iwifi_scan_request_write(profile, output, IWIFI_SCAN_SLOTS_V17);

	/* Succeeded: the request is ready to send. */
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Encodes the scan request of the unified images in a given layout.
 *
 * Value referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/
 * scan.h (struct iwl_scan_req_umac_v17 and struct iwl_scan_req_umac_v18:
 * the channel array has 67 and 68 entries and the later sections follow it).
 */
int
drv_intel_wifi_scan_request_encode_layout(
	const struct intel_wifi_scan_profile *profile,
	uint8_t layout,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	size_t slots, size;
	int valid;

	/* Refuses missing arguments. */
	if (profile == NULL || payload == NULL || length == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Takes the channel slots and the size of the layout. */
	if (layout == INTEL_WIFI_SCAN_REQUEST_VERSION) {
		slots = IWIFI_SCAN_SLOTS_V17;
		size = INTEL_WIFI_SCAN_REQUEST_SIZE;
	} else if (layout == INTEL_WIFI_SCAN_REQUEST_V18_VERSION) {
		slots = IWIFI_SCAN_SLOTS_V18;
		size = INTEL_WIFI_SCAN_REQUEST_V18_SIZE;
	} else {
		return INTEL_WIFI_SCAN_UNSUPPORTED;
	}

	/* Refuses a profile with more channels than the layout has slots. */
	if (profile->channel_count > slots)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses an unusable profile. */
	valid = iwifi_scan_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses a buffer smaller than the request. */
	if (capacity < size)
		return INTEL_WIFI_SCAN_OVERSIZED;

	/* Succeeded: writes the request and publishes its length. */
	iwifi_scan_request_write(profile, payload, slots);
	*length = size;
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Writes the scan request of a valid profile with the given number of channel
 * slots; output holds the whole request.
 */
static void
iwifi_scan_request_write(
	const struct intel_wifi_scan_profile *profile,
	uint8_t *output,
	size_t slots)
{
	uint8_t *channel;
	uint16_t flags;
	uint32_t band_flag;
	size_t index, periodic, size;

	/* The schedule follows the channel entries, the probe the schedule. */
	periodic = IWIFI_SCAN_CHANNEL_CONFIG_OFFSET +
		   slots * IWIFI_SCAN_CHANNEL_CONFIG_SIZE;
	size = periodic + IWIFI_SCAN_PERIODIC_SIZE + IWIFI_SCAN_PROBE_AREA;

	/* Writes the scan id and the out-of-channel priority. */
	kern_memset(output, 0, size);
	iwifi_scan_put_le32(output, INTEL_WIFI_SCAN_UID);
	iwifi_scan_put_le32(output + 4U, INTEL_WIFI_SCAN_PRECEDENCE);

	/* Writes the general section: flags, stays, budget and priority. */
	flags = IWIFI_SCAN_FLAG_REPORT_ALL | IWIFI_SCAN_FLAG_REPORT_EACH_PASS |
		IWIFI_SCAN_FLAG_ADAPTIVE_STAY | IWIFI_SCAN_FLAG_LISTEN_ONLY;
	iwifi_scan_put_le16(output + IWIFI_SCAN_GENERAL_OFFSET, flags);
	output[IWIFI_SCAN_GENERAL_OFFSET + 4U] = INTEL_WIFI_SCAN_PROBING_STAY_TU;
	output[IWIFI_SCAN_GENERAL_OFFSET + 5U] = INTEL_WIFI_SCAN_PROBING_STAY_TU;
	output[IWIFI_SCAN_GENERAL_OFFSET + 6U] = 2U;
	output[IWIFI_SCAN_GENERAL_OFFSET + 7U] = 8U;
	output[IWIFI_SCAN_GENERAL_OFFSET + 8U] = 10U;
	iwifi_scan_put_le16(output + IWIFI_SCAN_GENERAL_OFFSET + 10U,
			    INTEL_WIFI_SCAN_ADAPTIVE_BUDGET);
	iwifi_scan_put_le32(output + IWIFI_SCAN_GENERAL_OFFSET + 28U,
			    INTEL_WIFI_SCAN_PRECEDENCE);
	output[IWIFI_SCAN_GENERAL_OFFSET + 32U] =
		INTEL_WIFI_SCAN_LISTENING_STAY_TU;
	output[IWIFI_SCAN_GENERAL_OFFSET + 33U] =
		INTEL_WIFI_SCAN_LISTENING_STAY_TU;

	/*
	 * Writes the channel section: the order flag, the count and the
	 * overrides.
	 */
	output[IWIFI_SCAN_CHANNEL_OFFSET] = IWIFI_SCAN_CHANNELS_IN_GIVEN_ORDER;
	output[IWIFI_SCAN_CHANNEL_OFFSET + 1U] =
		(uint8_t)profile->channel_count;
	output[IWIFI_SCAN_CHANNEL_OFFSET + 2U] = 10U;
	output[IWIFI_SCAN_CHANNEL_OFFSET + 3U] = 2U;

	/* Writes one entry per channel. */
	for (index = 0U; index < profile->channel_count; index++) {
		/* Channels 1 to 14 are 2.4 GHz, the others 5 GHz. */
		channel = output + IWIFI_SCAN_CHANNEL_CONFIG_OFFSET +
			  index * IWIFI_SCAN_CHANNEL_CONFIG_SIZE;
		if (profile->channel[index] <= 14U) {
			band_flag = IWIFI_SCAN_24GHZ_BAND_FLAG;
		} else {
			band_flag = 0U;
		}

		/*
		 * Writes the band, the channel, no known power limit and one
		 * repetition.
		 */
		iwifi_scan_put_le32(channel, band_flag);
		channel[4U] = profile->channel[index];
		channel[5U] = 0x80U;
		channel[6U] = 1U;
	}

	/* Runs the first schedule plan once and writes the probe template. */
	output[periodic + 2U] = 1U;
	iwifi_scan_probe_encode(
		profile, output + periodic + IWIFI_SCAN_PERIODIC_SIZE, 3U);
}

/*
 * Encodes the passive scan request of a two-image device.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * scan.c (iwl_mvm_scan_umac, iwl_mvm_scan_umac_dwell,
 * iwl_mvm_scan_umac_flags, iwl_mvm_fill_scan_sched_params,
 * iwl_mvm_umac_scan_cfg_channels and iwl_mvm_scan_set_legacy_probe_req: the
 * channel entries take as many slots as the image has, the tail follows
 * them, a regular scan has one plan run once, and the probe template has
 * two band parts).
 */
int
drv_intel_wifi_scan_request_legacy_encode(
	const struct intel_wifi_scan_profile *profile,
	unsigned layout,
	size_t channel_slots,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint8_t *entry;
	uint8_t *tail;
	size_t header;
	size_t total;
	size_t index;
	int valid;

	/* Refuses missing arguments and an unusable profile. */
	valid = iwifi_scan_profile_valid(profile);
	if (!valid || payload == NULL || length == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Takes the header of the layout; others are not encoded here. */
	if (layout == INTEL_WIFI_SCAN_REQUEST_LEGACY_V7)
		header = INTEL_WIFI_SCAN_REQUEST_LEGACY_V7_HEADER;
	else if (layout == INTEL_WIFI_SCAN_REQUEST_LEGACY_V8)
		header = INTEL_WIFI_SCAN_REQUEST_LEGACY_V8_HEADER;
	else
		return INTEL_WIFI_SCAN_UNSUPPORTED;

	/* Refuses no slot, more slots than the count holds, or too few. */
	if (channel_slots == 0U ||
	    channel_slots > INTEL_WIFI_SCAN_REQUEST_LEGACY_SLOT_LIMIT ||
	    profile->channel_count > channel_slots) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses a payload too small for the request. */
	total = header + channel_slots * INTEL_WIFI_SCAN_REQUEST_LEGACY_ENTRY +
		INTEL_WIFI_SCAN_REQUEST_LEGACY_TAIL;
	if (capacity < total)
		return INTEL_WIFI_SCAN_OVERSIZED;

	/* Writes the scan id and the general flags. */
	kern_memset(payload, 0, total);
	iwifi_scan_put_le32(payload + 4U, INTEL_WIFI_SCAN_UID);
	iwifi_scan_put_le16(payload + 12U, IWIFI_SCAN_LEGACY_GENERAL_FLAGS);

	/* Writes the stays of the layout. */
	if (layout == INTEL_WIFI_SCAN_REQUEST_LEGACY_V7) {
		/* One probing, listening and fragmented stay. */
		payload[16U] = IWIFI_SCAN_LEGACY_DWELL_ACTIVE;
		payload[17U] = IWIFI_SCAN_LEGACY_DWELL_PASSIVE;
		payload[18U] = IWIFI_SCAN_LEGACY_DWELL_FRAGMENTED;
	} else {
		/* The first band's stays, and channel reordering allowed. */
		payload[16U] = IWIFI_SCAN_LEGACY_DWELL_ACTIVE;
		payload[21U] = IWIFI_SCAN_LEGACY_FLAGS2_REORDER;
		payload[44U] = IWIFI_SCAN_LEGACY_DWELL_PASSIVE;
	}

	/* Writes the adaptive defaults, the budget and the priority. */
	payload[19U] = IWIFI_SCAN_LEGACY_ADWELL_APS;
	payload[20U] = IWIFI_SCAN_LEGACY_ADWELL_APS_SOCIAL;
	iwifi_scan_put_le16(payload + 22U, IWIFI_SCAN_LEGACY_ADWELL_BUDGET);
	iwifi_scan_put_le32(payload + 40U, IWIFI_SCAN_LEGACY_PRIORITY);

	/* Writes the channel count, with no energy-based skipping. */
	payload[header - 3U] = (uint8_t)profile->channel_count;

	/* Writes one entry per channel: no directed SSID, one repetition. */
	for (index = 0U; index < profile->channel_count; index++) {
		entry = payload + header + index * INTEL_WIFI_SCAN_REQUEST_LEGACY_ENTRY;
		entry[4U] = profile->channel[index];
		entry[5U] = 1U;
	}

	/* Runs the first schedule plan once and writes the probe template. */
	tail = payload + header + channel_slots * INTEL_WIFI_SCAN_REQUEST_LEGACY_ENTRY;
	tail[2U] = 1U;
	iwifi_scan_probe_encode(profile, tail + IWIFI_SCAN_LEGACY_PROBE_OFFSET, 2U);

	/* Succeeded: publishes the length. */
	*length = total;
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Decodes one scan notification of a two-image device.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * scan.c (iwl_mvm_rx_umac_scan_complete_notif and
 * iwl_mvm_rx_umac_scan_iter_complete_notif).
 */
int
drv_intel_wifi_scan_legacy_event_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_scan_event *event)
{
	/* Refuses missing arguments. */
	if (message == NULL || message->payload == NULL || event == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses a notification of another family. */
	if (message->group != INTEL_WIFI_SCAN_FAMILY_CLASSIC &&
	    message->group != INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE) {
		return INTEL_WIFI_SCAN_UNSUPPORTED;
	}

	/* Reports a notification the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_SCAN_FAILED;

	/* Decodes the completion or the pass report. */
	if (message->opcode == INTEL_WIFI_SCAN_FINISHED_OPCODE)
		return iwifi_scan_complete_decode(message, event);
	if (message->opcode == INTEL_WIFI_SCAN_PASS_FINISHED_OPCODE)
		return iwifi_scan_iteration_decode(message, event);

	/* Other notifications are not scan events. */
	return INTEL_WIFI_SCAN_UNSUPPORTED;
}

/*
 * Encodes the scan cancel command, one zero word.
 */
int
drv_intel_wifi_scan_abort_encode(
	uint8_t output[INTEL_WIFI_SCAN_CANCEL_SIZE])
{
	/* Refuses a missing output buffer. */
	if (output == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Writes the zero word. */
	kern_memset(output, 0, INTEL_WIFI_SCAN_CANCEL_SIZE);

	/* Succeeded. */
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Starts the bookkeeping of one scan, which then waits for its request to be
 * acknowledged.
 */
int
drv_intel_wifi_scan_begin(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_scan_profile *profile,
	uint32_t generation,
	uint64_t now_us)
{
	struct intel_wifi_scan_state started;
	size_t index;
	int valid;
	int result;

	/* Refuses a missing state. */
	if (state == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses an unusable profile. */
	valid = iwifi_scan_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses an unset epoch and a watchdog deadline that overflows. */
	if (generation == 0U ||
	    now_us > UINT64_MAX - INTEL_WIFI_SCAN_WATCHDOG_US) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses an image whose scan layouts are not the ones encoded here. */
	result = drv_intel_wifi_scan_validate(api);
	if (result != INTEL_WIFI_SCAN_OK)
		return result;

	/* Sets the acknowledgment and watchdog deadlines. */
	kern_memset(&started, 0, sizeof(started));
	started.generation = generation;
	started.acknowledgement_deadline =
		now_us + INTEL_WIFI_SCAN_ACK_TIMEOUT_US;
	started.scan_deadline = now_us + INTEL_WIFI_SCAN_WATCHDOG_US;
	started.phase = INTEL_WIFI_SCAN_PHASE_WAIT_ACK;

	/* Marks every requested channel in the channel bitmap. */
	for (index = 0U; index < profile->channel_count; index++) {
		started.requested_channels[profile->channel[index] / 8U] |=
			(uint8_t)(UINT8_C(1) << (profile->channel[index] % 8U));
	}

	/* Succeeded: publishes the started scan. */
	*state = started;
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Takes the acknowledgment of the scan request and lets the scan run.
 */
int
drv_intel_wifi_scan_request_ack(
	struct intel_wifi_scan_state *state,
	uint32_t generation,
	uint64_t now_us)
{
	/* Refuses a missing state and an unset epoch. */
	if (state == NULL || generation == 0U)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses an acknowledgment of an earlier firmware epoch. */
	if (generation != state->generation)
		return INTEL_WIFI_SCAN_STALE;

	/* An acknowledgment of a running or ended scan is a repeat. */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_RUNNING ||
	    state->phase == INTEL_WIFI_SCAN_PHASE_TERMINAL) {
		return INTEL_WIFI_SCAN_DUPLICATE;
	}

	/* Refuses an acknowledgment when none is awaited. */
	if (state->phase != INTEL_WIFI_SCAN_PHASE_WAIT_ACK)
		return INTEL_WIFI_SCAN_OUT_OF_ORDER;

	/* Ends the scan when the acknowledgment came too late. */
	if (now_us >= state->acknowledgement_deadline) {
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
		return INTEL_WIFI_SCAN_TIMED_OUT;
	}

	/* The scan runs. */
	state->phase = INTEL_WIFI_SCAN_PHASE_RUNNING;

	/* Succeeded. */
	return INTEL_WIFI_SCAN_OK;
}

/*
 * Takes one scan notification: a pass report or the completion.
 */
int
drv_intel_wifi_scan_event_accept(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t now_us,
	struct intel_wifi_scan_event *event)
{
	int result;

	/* Refuses missing arguments. */
	if (state == NULL || event == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/*
	 * Ends the scan, and asks for a cancel, when the watchdog has run out.
	 */
	result = iwifi_scan_event_header(state, message, now_us);
	if (result == INTEL_WIFI_SCAN_TIMED_OUT) {
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
		state->abort_required = 1U;
		return result;
	}

	/* Refuses a notification that does not belong to the running scan. */
	if (result != INTEL_WIFI_SCAN_OK)
		return result;

	/*
	 * Decodes the completion or the pass report; others are not scan
	 * events.
	 */
	if (message->opcode == INTEL_WIFI_SCAN_FINISHED_OPCODE) {
		result = iwifi_scan_complete_decode(message, event);
	} else if (message->opcode == INTEL_WIFI_SCAN_PASS_FINISHED_OPCODE) {
		result = iwifi_scan_iteration_decode(message, event);
	} else {
		return INTEL_WIFI_SCAN_UNSUPPORTED;
	}

	/* A completion, a cancel or a failure ends the scan. */
	if (result == INTEL_WIFI_SCAN_COMPLETE ||
	    result == INTEL_WIFI_SCAN_ABORTED ||
	    result == INTEL_WIFI_SCAN_FAILED)
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;

	/* Reports what the event was. */
	return result;
}

/*
 * Takes one scan notification of an older image: a pass report or the
 * completion, in family 0 or 1 and without a version.
 */
int
drv_intel_wifi_scan_legacy_event_accept(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t now_us,
	struct intel_wifi_scan_event *event)
{
	int result;

	/* Refuses missing arguments and an unset epoch. */
	if (state == NULL ||
	    event == NULL ||
	    message == NULL ||
	    message->generation == 0U) {
		return INTEL_WIFI_SCAN_INVALID;
	}

	/* Refuses a notification of an earlier firmware epoch. */
	if (message->generation != state->generation)
		return INTEL_WIFI_SCAN_STALE;

	/* A notification after the scan ended is a repeat. */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_TERMINAL)
		return INTEL_WIFI_SCAN_DUPLICATE;

	/* Refuses a notification before the request was acknowledged. */
	if (state->phase != INTEL_WIFI_SCAN_PHASE_RUNNING)
		return INTEL_WIFI_SCAN_OUT_OF_ORDER;

	/* Ends the scan, and asks for a cancel, when the watchdog ran out. */
	if (now_us >= state->scan_deadline) {
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
		state->abort_required = 1U;
		return INTEL_WIFI_SCAN_TIMED_OUT;
	}

	/* Decodes the completion or the pass report. */
	result = drv_intel_wifi_scan_legacy_event_decode(message, event);

	/* A completion, a cancel or a failure ends the scan. */
	if (result == INTEL_WIFI_SCAN_COMPLETE ||
	    result == INTEL_WIFI_SCAN_ABORTED ||
	    result == INTEL_WIFI_SCAN_FAILED) {
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
	}

	/* Reports what the event was. */
	return result;
}

/*
 * Ends a scan whose acknowledgment or watchdog deadline has passed.
 */
int
drv_intel_wifi_scan_expire(
	struct intel_wifi_scan_state *state,
	uint64_t now_us)
{
	/* Refuses a missing or unstarted state. */
	if (state == NULL || state->generation == 0U)
		return INTEL_WIFI_SCAN_INVALID;

	/* An ended scan cannot expire again. */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_TERMINAL)
		return INTEL_WIFI_SCAN_DUPLICATE;

	/*
	 * A scan waiting for its acknowledgment expires at the acknowledgment
	 * deadline.
	 */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_WAIT_ACK) {
		/* The acknowledgment still has time. */
		if (now_us < state->acknowledgement_deadline)
			return INTEL_WIFI_SCAN_OK;

		/* Ends the scan. */
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
		return INTEL_WIFI_SCAN_TIMED_OUT;
	}

	/*
	 * A running scan expires at the watchdog deadline and must be
	 * cancelled.
	 */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_RUNNING) {
		/* The scan still has time. */
		if (now_us < state->scan_deadline)
			return INTEL_WIFI_SCAN_OK;

		/* Ends the scan and asks for a cancel. */
		state->phase = INTEL_WIFI_SCAN_PHASE_TERMINAL;
		state->abort_required = 1U;
		return INTEL_WIFI_SCAN_TIMED_OUT;
	}

	/* No other phase has a deadline. */
	return INTEL_WIFI_SCAN_OUT_OF_ORDER;
}

/*
 * Reports whether a station address can send probe requests: 1 when it is an
 * individual address that is neither all zeros nor all ones, 0 when not.
 */
static int
iwifi_scan_station_valid(
	const uint8_t address[6])
{
	size_t index;
	int all_zero;
	int all_ones;

	/* Rejects a missing address and a group address. */
	if (address == NULL || (address[0] & 1U) != 0U)
		return 0;

	/* Notes whether every byte is zero, or every byte is all ones. */
	all_zero = 1;
	all_ones = 1;
	for (index = 0U; index < 6U; index++) {
		/* A nonzero byte rules out the zero address. */
		if (address[index] != 0U)
			all_zero = 0;

		/* A byte other than 0xff rules out the broadcast address. */
		if (address[index] != 0xffU)
			all_ones = 0;
	}

	/* Rejects the zero address. */
	if (all_zero)
		return 0;

	/* Rejects the broadcast address. */
	if (all_ones)
		return 0;

	/* The address can send probe requests. */
	return 1;
}

/*
 * Adds one channel of the NVM answer to a profile when it may be used.
 *
 * Under a firmware regulatory domain the country answer decides; otherwise
 * the NVM's own usable bit does.
 */
static void
iwifi_scan_profile_add(
	struct intel_wifi_scan_profile *profile,
	const struct intel_wifi_protocol_channel *candidate,
	const struct intel_wifi_runtime_mcc *mcc,
	size_t regulatory_index,
	int firmware_regulatory)
{
	/*
	 * Skips a channel without a number, and any channel once the profile is
	 * full.
	 */
	if (candidate->number == 0U ||
	    profile->channel_count >= INTEL_WIFI_SCAN_CHANNEL_LIMIT) {
		return;
	}

	/* Skips a channel the regulatory decision does not allow. */
	if (firmware_regulatory) {
		/* The country answer must list the channel as usable. */
		if (mcc == NULL ||
		    regulatory_index >= mcc->channel_count ||
		    (mcc->channel[regulatory_index] &
		     INTEL_WIFI_PROTOCOL_CHANNEL_FLAG_USABLE) == 0U) {
			return;
		}
	} else if (!candidate->valid) {
		return;
	}

	/* Adds the channel. */
	profile->channel[profile->channel_count++] = candidate->number;
}

/*
 * Reports whether a scan profile can be sent: 1 when it can, 0 when not.
 */
static int
iwifi_scan_profile_valid(
	const struct intel_wifi_scan_profile *profile)
{
	uint8_t channel;
	size_t index, earlier;
	int valid;

	/* Rejects a missing profile. */
	if (profile == NULL)
		return 0;

	/* Rejects a station address that cannot send probe requests. */
	valid = iwifi_scan_station_valid(profile->station_address);
	if (!valid)
		return 0;

	/* Rejects another channel width and a channel count out of range. */
	if (profile->channel_width_mhz != INTEL_WIFI_SCAN_CHANNEL_WIDTH_MHZ ||
	    profile->channel_count == 0U ||
	    profile->channel_count > INTEL_WIFI_SCAN_CHANNEL_LIMIT) {
		return 0;
	}

	/* Checks every channel. */
	for (index = 0U; index < profile->channel_count; index++) {
		/*
		 * Rejects a channel that is not a 20 MHz channel of 2.4 or 5
		 * GHz.
		 */
		channel = profile->channel[index];
		if (!((channel >= 1U && channel <= 14U) ||
		      (channel >= 36U && channel <= 144U &&
		       ((channel - 36U) % 4U) == 0U) ||
		      (channel >= 149U && channel <= 181U &&
		       ((channel - 149U) % 4U) == 0U))) {
			return 0;
		}

		/* Rejects a channel listed twice. */
		for (earlier = 0U; earlier < index; earlier++) {
			/* An earlier entry with the same channel. */
			if (profile->channel[earlier] == channel)
				return 0;
		}
	}

	/* The profile can be sent. */
	return 1;
}

/* Stores a 32-bit value in little-endian byte order. */
static void
iwifi_scan_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Stores a 16-bit value in little-endian byte order. */
static void
iwifi_scan_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Writes the probe request template of the scan request. */
static void
iwifi_scan_probe_encode(
	const struct intel_wifi_scan_profile *profile,
	uint8_t *probe,
	size_t band_parts)
{
	/* The supported and extended rates, in units of 500 kbit/s. */
	static const uint8_t rates[12] = {2U,  4U,  11U, 22U, 12U, 18U,
					  24U, 36U, 48U, 72U, 96U, 108U};
	uint8_t *frame;
	size_t offset;

	/*
	 * Segment descriptors (the MAC header, band_parts band parts and the
	 * common part, 4 bytes each) precede the fixed 512-byte frame area.  This
	 * first profile is forced passive, so firmware never transmits this
	 * frame.  Keep a valid legacy 11g probe body here; a later active-scan
	 * profile must add its negotiated HT/HE information.
	 *
	 * The descriptors give an offset and a length for the MAC header, for
	 * each band part and for the common part.  Here the MAC header part is
	 * at offset 0 with 26 bytes (the 24-byte header and the empty SSID
	 * element), the first band part at offset 26 with 19 bytes (both rate
	 * elements and the DS parameter element), the other band parts are
	 * empty and the common part starts at offset 45 with no bytes.  The
	 * frame has frame control 0x40 (a probe request), broadcast receiver
	 * and BSSID, a zero-length SSID element (element 0), the supported
	 * rates element (1) with the eight rates 1, 2, 5.5, 11, 6, 9, 12 and
	 * 18 Mbit/s, the extended rates element (50) with 24, 36, 48 and 54
	 * Mbit/s, all in units of 500 kbit/s, and the DS parameter element (3)
	 * whose channel byte the firmware fills.
	 *
	 * Values referenced: Linux v6.17
	 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
	 * iwl_scan_probe_req), Linux 7.2 of the same file (struct
	 * iwl_scan_probe_req_v1) and IEEE Std 802.11-2020 (the probe request
	 * frame and its elements).
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_fill_probe_req, the legacy 11g probe body).
	 */
	iwifi_scan_put_le16(probe, 0U);
	iwifi_scan_put_le16(probe + 2U, 26U);
	iwifi_scan_put_le16(probe + 4U, 26U);
	iwifi_scan_put_le16(probe + 6U, 19U);
	iwifi_scan_put_le16(probe + 4U * (band_parts + 1U), 45U);
	iwifi_scan_put_le16(probe + 4U * (band_parts + 1U) + 2U, 0U);

	/* Builds a broadcast probe request with the basic rate elements. */
	frame = probe + 4U * (band_parts + 2U);
	frame[0] = 0x40U;
	kern_memset(frame + 4U, 0xff, 6U);
	kern_memcpy(frame + 10U, profile->station_address, 6U);
	kern_memset(frame + 16U, 0xff, 6U);
	frame[24U] = 0U;
	frame[25U] = 0U;
	offset = 26U;
	frame[offset++] = 1U;
	frame[offset++] = 8U;
	kern_memcpy(frame + offset, rates, 8U);
	offset += 8U;
	frame[offset++] = 50U;
	frame[offset++] = 4U;
	kern_memcpy(frame + offset, rates + 8U, 4U);
	offset += 4U;
	frame[offset++] = 3U;
	frame[offset++] = 1U;
	frame[offset] = 0U;
}

/* Checks that a notification belongs to the running scan. */
static int
iwifi_scan_event_header(
	const struct intel_wifi_scan_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t now_us)
{
	/* Refuses a missing message and an unset epoch. */
	if (message == NULL || message->generation == 0U)
		return INTEL_WIFI_SCAN_INVALID;

	/* Refuses a notification of an earlier firmware epoch. */
	if (message->generation != state->generation)
		return INTEL_WIFI_SCAN_STALE;

	/* A notification after the scan ended is a repeat. */
	if (state->phase == INTEL_WIFI_SCAN_PHASE_TERMINAL)
		return INTEL_WIFI_SCAN_DUPLICATE;

	/* Refuses a notification before the request was acknowledged. */
	if (state->phase != INTEL_WIFI_SCAN_PHASE_RUNNING)
		return INTEL_WIFI_SCAN_OUT_OF_ORDER;

	/* Reports that the watchdog has run out. */
	if (now_us >= state->scan_deadline)
		return INTEL_WIFI_SCAN_TIMED_OUT;

	/* Refuses a notification of another family or layout. */
	if (message->group != INTEL_WIFI_SCAN_FAMILY_CLASSIC ||
	    message->version != INTEL_WIFI_SCAN_NOTIFICATION_VERSION) {
		return INTEL_WIFI_SCAN_UNSUPPORTED;
	}

	/* Reports a notification the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_SCAN_FAILED;

	/* Refuses a missing payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_SCAN_INVALID;

	/* Succeeded: the notification belongs to the scan. */
	return INTEL_WIFI_SCAN_OK;
}

/* Decodes the completion of a scan. */
static int
iwifi_scan_complete_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_scan_event *event)
{
	int outcome;
	uint32_t uid;
	const uint8_t *bytes;

	/* Refuses a payload shorter than the completion. */
	if (message->payload_length < 16U)
		return INTEL_WIFI_SCAN_TRUNCATED;

	/* Refuses a payload longer than the completion. */
	if (message->payload_length > 16U)
		return INTEL_WIFI_SCAN_OVERSIZED;

	/* Refuses the completion of another scan. */
	bytes = message->payload;
	uid = iwifi_scan_get_le32(bytes);
	if (uid != INTEL_WIFI_SCAN_UID)
		return INTEL_WIFI_SCAN_OUT_OF_ORDER;

	/* Decodes the completion. */
	kern_memset(event, 0, sizeof(*event));
	event->kind = INTEL_WIFI_SCAN_EVENT_COMPLETE;
	event->final_schedule = bytes[4U];
	event->last_iteration = bytes[5U];
	event->status = bytes[6U];
	event->energy_skip_status = bytes[7U];

	/*
	 * Scheduling, iteration, EBS, elapsed-time, and reserved fields are
	 * firmware reports.  They do not narrow the v1 completion contract.
	 */
	outcome = iwifi_scan_status_result(event->status);

	/* Reports how the scan ended. */
	return outcome;
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_scan_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Maps the completion's status byte to how the scan ended. */
static int
iwifi_scan_status_result(
	uint8_t status)
{
	/* The scan finished. */
	if (status == IWIFI_SCAN_OUTCOME_FINISHED)
		return INTEL_WIFI_SCAN_COMPLETE;

	/* The scan was cancelled. */
	if (status == IWIFI_SCAN_OUTCOME_CANCELLED)
		return INTEL_WIFI_SCAN_ABORTED;

	/* Any other status is a failure. */
	return INTEL_WIFI_SCAN_FAILED;
}

/* Decodes the report of one pass over the channel list. */
static int
iwifi_scan_iteration_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_scan_event *event)
{
	const uint8_t *result;
	const uint8_t *bytes;
	uint32_t uid;
	size_t available;
	size_t count;
	size_t expected;
	size_t index;

	/* Refuses a payload shorter than the report header. */
	if (message->payload_length < 16U)
		return INTEL_WIFI_SCAN_TRUNCATED;

	/* Refuses a payload too long or not made of whole channel results. */
	if (message->payload_length >
		    INTEL_WIFI_SCAN_ITERATION_NOTIFICATION_SIZE ||
	    (message->payload_length - 16U) % 8U != 0U) {
		return INTEL_WIFI_SCAN_OVERSIZED;
	}

	/* Refuses the report of another scan. */
	bytes = message->payload;
	uid = iwifi_scan_get_le32(bytes);
	if (uid != INTEL_WIFI_SCAN_UID)
		return INTEL_WIFI_SCAN_OUT_OF_ORDER;

	/* Refuses more results than the profile has channels. */
	count = bytes[4U];
	if (count > INTEL_WIFI_SCAN_CHANNEL_LIMIT)
		return INTEL_WIFI_SCAN_OVERSIZED;

	/* Refuses more results than the payload holds. */
	available = (message->payload_length - 16U) / 8U;
	if (count > available)
		return INTEL_WIFI_SCAN_TRUNCATED;

	/* Refuses a payload shorter than its results. */
	expected = 16U + count * 8U;
	if (message->payload_length < expected)
		return INTEL_WIFI_SCAN_TRUNCATED;

	/* Decodes the header. */
	kern_memset(event, 0, sizeof(*event));
	event->kind = INTEL_WIFI_SCAN_EVENT_ITERATION_COMPLETE;
	event->channel_count = count;
	event->status = bytes[5U];
	event->bluetooth_status = bytes[6U];
	event->last_channel = bytes[7U];
	event->tsf = (uint64_t)iwifi_scan_get_le32(bytes + 8U) |
		     ((uint64_t)iwifi_scan_get_le32(bytes + 12U) << 32);

	/*
	 * Decodes the live results.  Channel, band, and per-probe fields are
	 * informational reports; the UID and bounded result count fence this
	 * notification.
	 */
	for (index = 0U; index < count; index++) {
		result = bytes + 16U + index * 8U;
		event->channel[index].channel = result[0U];
		event->channel[index].probe_result = result[2U];
		event->channel[index].probe_not_sent = result[3U];
		event->channel[index].duration =
			iwifi_scan_get_le32(result + 4U);
	}

	/*
	 * Succeeded.  API89 firmware may publish the complete 112-entry result
	 * storage even when scanned_channels says only one entry is live; only
	 * that bounded prefix is decoded.  This is an iteration report, not the
	 * terminal completion, which owns the scan's lifetime.
	 */
	return INTEL_WIFI_SCAN_OK;
}
