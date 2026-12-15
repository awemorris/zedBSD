/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi runtime codecs and state: the API 89 image's first commands,
 * and the country answer of both the API 89 image and the older (8000 and
 * 9000) images.
 */

#include "intel-wifi-runtime.h"
#include <drivers/kapi/kcrt.h>

/* The header sizes of the country answer versions 6 and 10, in bytes. */
#define IWIFI_RUNTIME_MCC_V6_HEADER 20U
#define IWIFI_RUNTIME_MCC_V10_HEADER 24U

/*
 * The bits of the version 10 capability word that the caps module reads, and
 * where it reads them in the 16-bit word of version 6.
 *
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/
 * iwl-nvm-parse.c (iwl_get_reg_capa and the REG_CAPA_V* bit definitions).
 */
#define IWIFI_RUNTIME_MCC_V10_BIT_160 0x00000008U
#define IWIFI_RUNTIME_MCC_V10_BIT_80 0x00000010U
#define IWIFI_RUNTIME_MCC_V10_BIT_11AX_DISABLED 0x00002000U
#define IWIFI_RUNTIME_MCC_V6_BIT_160 0x0008U
#define IWIFI_RUNTIME_MCC_V6_BIT_80 0x0010U
#define IWIFI_RUNTIME_MCC_V6_BIT_40 0x0100U
#define IWIFI_RUNTIME_MCC_V6_BIT_11AX_DISABLED 0x0400U

/*
 * The bits of the version 5 capability word, which has the version-1 bit
 * positions, and the positions the caps module reads them from.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c (regulatory capability
 * bits, versions 1 and 2) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (country answer,
 * version 4 layout).
 */
#define IWIFI_RUNTIME_MCC_V5_BIT_160 0x0004U
#define IWIFI_RUNTIME_MCC_V5_BIT_80 0x0008U
#define IWIFI_RUNTIME_MCC_V5_BIT_40_FORBIDDEN 0x0080U
#define IWIFI_RUNTIME_MCC_V5_BIT_11AX_DISABLED 0x0400U

static int iwifi_runtime_profile_valid(const struct intel_wifi_runtime_profile *profile);
static int iwifi_runtime_bit(const uint32_t *words, size_t count, unsigned int bit);
static int iwifi_runtime_step_enabled(enum intel_wifi_runtime_step step, const struct intel_wifi_runtime_profile *profile);
static void iwifi_runtime_put_le32(uint8_t *bytes, uint32_t value);
static void iwifi_runtime_put_le16(uint8_t *bytes, uint16_t value);
static uint32_t iwifi_runtime_get_le32(const uint8_t *bytes);
static uint16_t iwifi_runtime_get_le16(const uint8_t *bytes);
static uint16_t iwifi_runtime_mcc_capabilities_v10(uint32_t word);
static uint16_t iwifi_runtime_mcc_capabilities_v5(uint16_t word);
static enum intel_wifi_runtime_step iwifi_runtime_next_step(enum intel_wifi_runtime_step step, const struct intel_wifi_runtime_profile *profile);

/*
 * Builds the runtime profile from the firmware image and the NVM answer.
 */
int
drv_intel_wifi_runtime_profile_from_manifest(
	const struct intel_wifi_firmware_manifest *manifest,
	const struct intel_wifi_protocol_nvm *nvm,
	int ltr_enabled,
	struct intel_wifi_runtime_profile *profile)
{
	struct intel_wifi_runtime_profile parsed;
	int valid;

	/*
	 * Refuses missing arguments, an LTR flag other than 0 or 1, and missing
	 * chains.
	 */
	if (manifest == NULL ||
	    nvm == NULL ||
	    profile == NULL ||
	    (ltr_enabled != 0 && ltr_enabled != 1) ||
	    nvm->tx_chain_mask == 0U ||
	    nvm->rx_chain_mask == 0U) {
		return INTEL_WIFI_RUNTIME_INVALID;
	}

	/*
	 * Takes the chains, the regulatory mode, the LTR state and the image's
	 * bits.
	 */
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.tx_chain_mask = nvm->tx_chain_mask;
	parsed.rx_chain_mask = nvm->rx_chain_mask;
	parsed.firmware_regulatory = nvm->firmware_regulatory ? 1U : 0U;
	parsed.ltr_enabled = ltr_enabled ? 1U : 0U;
	kern_memcpy(parsed.api_changes, manifest->api_changes,
	       sizeof(parsed.api_changes));
	kern_memcpy(parsed.capabilities, manifest->capabilities,
	       sizeof(parsed.capabilities));

	/* Refuses an image without the capabilities the runtime depends on. */
	valid = iwifi_runtime_profile_valid(&parsed);
	if (!valid)
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;

	/* Succeeded: publishes the profile. */
	*profile = parsed;
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Checks that the selected firmware layouts are the runtime layouts encoded
 * here.
 *
 * The image must also have no dynamic queue allocation, because the runtime
 * sends no queue enable command.
 */
int
drv_intel_wifi_runtime_validate(
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_runtime_profile *profile)
{
	int valid;

	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses an unusable profile. */
	valid = iwifi_runtime_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses another country update answer layout. */
	if (api->mcc_response_layout !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION &&
	    api->mcc_response_layout !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION &&
	    api->mcc_response_layout !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION) {
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;
	}

	/* Refuses another power layout, beacon filter layout or station API. */
	if (api->power_layout != 7U ||
	    api->beacon_filter_layout != 4U ||
	    api->station_api != INTEL_WIFI_STATION_API_MLD) {
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;
	}

	/* Refuses an image that needs commands the runtime does not send. */
	if (api->send_soc_config != 1U ||
	    api->send_time_quota != 0U ||
	    api->send_dqa_enable != 0U) {
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;
	}

	/* Succeeded: the runtime commands are the ones encoded here. */
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Encodes the command of one runtime step.
 */
int
drv_intel_wifi_runtime_command_encode(
	enum intel_wifi_runtime_step step,
	const struct intel_wifi_runtime_profile *profile,
	struct intel_wifi_runtime_command *command)
{
	struct intel_wifi_runtime_command encoded;
	int valid;

	/* Refuses an unusable profile. */
	valid = iwifi_runtime_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses a missing output and a step past the end. */
	if (command == NULL || step >= INTEL_WIFI_RUNTIME_STEP_DONE)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses a step this profile does not send. */
	valid = iwifi_runtime_step_enabled(step, profile);
	if (!valid)
		return INTEL_WIFI_RUNTIME_INVALID;

	/*
	 * Sends zero in the wide-header version field, as API 89 accepts.
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_send_cmd).
	 */
	kern_memset(&encoded, 0, sizeof(encoded));
	encoded.wire_version = 0U;
	encoded.response_version = 0U;

	/* Fills the family, opcode, version and payload of the step. */
	switch (step) {
	case INTEL_WIFI_RUNTIME_STEP_TRANSMIT_CHAINS:
		/* The transmit chain mask from the NVM answer. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_OPCODE;
		encoded.layout_version = INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_TRANSMIT_CHAINS_SIZE;
		iwifi_runtime_put_le32(encoded.payload, profile->tx_chain_mask);
		break;
	case INTEL_WIFI_RUNTIME_STEP_COEXISTENCE:
		/* The coexistence mode 3, Wi-Fi only. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_COEXISTENCE_OPCODE;
		encoded.layout_version = INTEL_WIFI_RUNTIME_COEXISTENCE_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_COEXISTENCE_SIZE;
		iwifi_runtime_put_le32(encoded.payload, 3U);
		break;
	case INTEL_WIFI_RUNTIME_STEP_SOC_CONFIG:
		/* The platform flags and the crystal start-up latency. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_PLATFORM;
		encoded.opcode = INTEL_WIFI_RUNTIME_SOC_CONFIG_OPCODE;
		encoded.layout_version = INTEL_WIFI_RUNTIME_SOC_CONFIG_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_SOC_CONFIG_SIZE;
		iwifi_runtime_put_le32(encoded.payload,
				       INTEL_WIFI_RUNTIME_SOC_CONFIG_FLAGS);
		iwifi_runtime_put_le32(
			encoded.payload + 4U,
			INTEL_WIFI_RUNTIME_SOC_CONFIG_XTAL_LATENCY);
		break;
	case INTEL_WIFI_RUNTIME_STEP_LATENCY_TOLERANCE:
		/* The latency tolerance command, whose first word is 1. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_OPCODE;
		encoded.layout_version = INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_LATENCY_TOLERANCE_SIZE;
		iwifi_runtime_put_le32(encoded.payload, 1U);
		break;
	case INTEL_WIFI_RUNTIME_STEP_TEMP_REPORT:
		/* An empty set of temperature thresholds. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_RADIO;
		encoded.opcode = INTEL_WIFI_RUNTIME_TEMP_REPORT_OPCODE;
		encoded.layout_version =
			INTEL_WIFI_RUNTIME_TEMP_REPORT_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_TEMP_REPORT_SIZE;
		break;
	case INTEL_WIFI_RUNTIME_STEP_POWER_POLICY:
		/* The device power policy, all zero. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_POWER_POLICY_OPCODE;
		encoded.layout_version =
			INTEL_WIFI_RUNTIME_POWER_POLICY_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_POWER_POLICY_SIZE;
		break;
	case INTEL_WIFI_RUNTIME_STEP_COUNTRY_UPDATE:
		/*
		 * Asks for country "ZZ", the world domain, with source byte
		 * 0x10.
		 */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_OPCODE;
		encoded.layout_version = INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_VERSION;
		encoded.response_version =
			profile->country_response_version != 0U ?
			profile->country_response_version :
			INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_SIZE;
		iwifi_runtime_put_le16(encoded.payload,
				       (uint16_t)(('Z' << 8) | 'Z'));
		encoded.payload[2] = 0x10U;
		break;
	case INTEL_WIFI_RUNTIME_STEP_SCAN_CONFIG:
		/* The scan setup with the transmit and receive chain masks. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_PROTOCOL_SCAN_SETUP_OPCODE;
		encoded.layout_version = 5U;
		encoded.payload_length = 12U;
		iwifi_runtime_put_le32(encoded.payload + 4U,
				       profile->tx_chain_mask);
		iwifi_runtime_put_le32(encoded.payload + 8U,
				       profile->rx_chain_mask);
		break;
	case INTEL_WIFI_RUNTIME_STEP_BEACON_FILTER:
		/* Beacon filtering all zero, which delivers every beacon. */
		encoded.group = INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE;
		encoded.opcode = INTEL_WIFI_RUNTIME_BEACON_FILTER_OPCODE;
		encoded.layout_version =
			INTEL_WIFI_RUNTIME_BEACON_FILTER_VERSION;
		encoded.payload_length = INTEL_WIFI_RUNTIME_BEACON_FILTER_SIZE;
		break;
	case INTEL_WIFI_RUNTIME_STEP_DONE:
	default:
		/* No command follows the last step. */
		return INTEL_WIFI_RUNTIME_INVALID;
	}

	/* Succeeded: publishes the command. */
	*command = encoded;
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Decodes the answer to the country update, version 5, 6 or 10: the country
 * and its channels.
 *
 * Versions 5 and 6 have a 20-byte header with a 16-bit capability word, whose
 * bits version 5 places as the first version of the word did; version 10 has
 * a 24-byte header with a 32-bit capability word.  All are followed by one
 * 32-bit flag word per channel.
 *
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/
 * nvm-reg.h (struct iwl_mcc_update_resp_v8: the field offsets of the version
 * 10 header).
 */
int
drv_intel_wifi_runtime_mcc_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_runtime_mcc *mcc)
{
	struct intel_wifi_runtime_mcc parsed;
	size_t expected;
	size_t header;
	size_t index;
	const uint8_t *bytes;

	/* Refuses missing arguments and an unset epoch. */
	if (message == NULL || mcc == NULL || generation == 0U)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != generation)
		return INTEL_WIFI_RUNTIME_STALE;

	/* Refuses a message other than the country answer. */
	if (message->group != INTEL_WIFI_RUNTIME_FAMILY_CLASSIC_WIDE ||
	    message->opcode != INTEL_WIFI_RUNTIME_COUNTRY_UPDATE_OPCODE ||
	    (message->version != INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION &&
	     message->version != INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION &&
	     message->version != INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION)) {
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;
	}

	/* Reports an answer the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_RUNTIME_FAILED;

	/* Refuses a payload shorter than the header of its version. */
	if (message->version == INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION)
		header = IWIFI_RUNTIME_MCC_V10_HEADER;
	else
		header = IWIFI_RUNTIME_MCC_V6_HEADER;
	if (message->payload == NULL || message->payload_length < header)
		return INTEL_WIFI_RUNTIME_TRUNCATED;

	/*
	 * Decodes the header.  Versions 4, 5 and 6 share the 20-byte layout;
	 * the reserved padding carries nothing.
	 */
	bytes = message->payload;
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.status = iwifi_runtime_get_le32(bytes);
	parsed.mcc = iwifi_runtime_get_le16(bytes + 4U);
	parsed.answer_version = message->version;
	if (message->version == INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION) {
		parsed.capability_word = iwifi_runtime_get_le32(bytes + 8U);
		parsed.capabilities =
			iwifi_runtime_mcc_capabilities_v10(parsed.capability_word);
		parsed.time = iwifi_runtime_get_le16(bytes + 12U);
		parsed.geographic_info = iwifi_runtime_get_le16(bytes + 14U);
		parsed.source = bytes[16U];
		parsed.channel_count = iwifi_runtime_get_le32(bytes + 20U);
	} else {
		parsed.capability_word = iwifi_runtime_get_le16(bytes + 6U);
		parsed.capabilities = (uint16_t)parsed.capability_word;
		if (message->version ==
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION) {
			parsed.capabilities = iwifi_runtime_mcc_capabilities_v5(
				(uint16_t)parsed.capability_word);
		}
		parsed.time = iwifi_runtime_get_le16(bytes + 8U);
		parsed.geographic_info = iwifi_runtime_get_le16(bytes + 10U);
		parsed.source = bytes[12U];
		parsed.channel_count = iwifi_runtime_get_le32(bytes + 16U);
	}

	/* Every documented status still carries a usable channel list. */
	if (parsed.status > INTEL_WIFI_RUNTIME_COUNTRY_STATUS_MAX)
		return INTEL_WIFI_RUNTIME_FAILED;

	/* Refuses an answer without channels. */
	if (parsed.channel_count == 0U)
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;

	/* Refuses more channels than the record holds. */
	if (parsed.channel_count > INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT)
		return INTEL_WIFI_RUNTIME_OVERSIZED;

	/* Refuses a payload shorter than its channel list. */
	expected = header + (size_t)parsed.channel_count * 4U;
	if (message->payload_length < expected)
		return INTEL_WIFI_RUNTIME_TRUNCATED;

	/* Refuses a payload longer than its channel list. */
	if (message->payload_length > expected)
		return INTEL_WIFI_RUNTIME_OVERSIZED;

	/* Decodes the flag word of every channel. */
	for (index = 0U; index < parsed.channel_count; index++) {
		parsed.channel[index] =
			iwifi_runtime_get_le32(bytes + header + index * 4U);
	}

	/* Succeeded: publishes the answer. */
	*mcc = parsed;
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Decodes the version 3 answer to the country update: the country and its
 * channels.  A country code of 0 is the world domain.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * nvm.c (iwl_mvm_update_mcc: the payload length must equal the header and
 * the channel list, and a country code of 0 is replaced by "00").
 */
int
drv_intel_wifi_runtime_mcc_decode_legacy(
	const uint8_t *payload,
	size_t length,
	struct intel_wifi_runtime_mcc *mcc)
{
	struct intel_wifi_runtime_mcc parsed;
	size_t expected;
	size_t index;

	/* Refuses missing arguments. */
	if (mcc == NULL)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses a payload shorter than the 16-byte header. */
	if (payload == NULL || length < INTEL_WIFI_RUNTIME_COUNTRY_LEGACY_HEADER)
		return INTEL_WIFI_RUNTIME_TRUNCATED;

	/* Decodes the header. */
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.status = iwifi_runtime_get_le32(payload);
	parsed.mcc = iwifi_runtime_get_le16(payload + 4U);
	parsed.capabilities = payload[6U];
	parsed.source = payload[7U];
	parsed.time = iwifi_runtime_get_le16(payload + 8U);
	parsed.geographic_info = iwifi_runtime_get_le16(payload + 10U);
	parsed.channel_count = iwifi_runtime_get_le32(payload + 12U);

	/* Every documented status still carries a usable channel list. */
	if (parsed.status > INTEL_WIFI_RUNTIME_COUNTRY_STATUS_MAX)
		return INTEL_WIFI_RUNTIME_FAILED;

	/* Refuses an answer without channels. */
	if (parsed.channel_count == 0U)
		return INTEL_WIFI_RUNTIME_UNSUPPORTED;

	/* Refuses more channels than the record holds. */
	if (parsed.channel_count > INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT)
		return INTEL_WIFI_RUNTIME_OVERSIZED;

	/* Refuses a payload shorter than its channel list. */
	expected = INTEL_WIFI_RUNTIME_COUNTRY_LEGACY_HEADER + (size_t)parsed.channel_count * 4U;
	if (length < expected)
		return INTEL_WIFI_RUNTIME_TRUNCATED;

	/* Refuses a payload longer than its channel list. */
	if (length > expected)
		return INTEL_WIFI_RUNTIME_OVERSIZED;

	/* Decodes the flag word of every channel. */
	for (index = 0U; index < parsed.channel_count; index++) {
		parsed.channel[index] = iwifi_runtime_get_le32(
			payload + INTEL_WIFI_RUNTIME_COUNTRY_LEGACY_HEADER + index * 4U);
	}

	/* A country code of 0 names the world domain. */
	if (parsed.mcc == 0U)
		parsed.mcc = INTEL_WIFI_RUNTIME_COUNTRY_WORLD;

	/* Succeeded: publishes the answer. */
	*mcc = parsed;
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Starts the runtime sequence of one firmware epoch at its first step.
 */
int
drv_intel_wifi_runtime_begin(
	struct intel_wifi_runtime_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_runtime_profile *profile,
	uint32_t generation,
	uint64_t now_us)
{
	struct intel_wifi_runtime_state started;
	int result;

	/*
	 * Refuses a missing state, an unset epoch and a deadline that
	 * overflows.
	 */
	if (state == NULL ||
	    generation == 0U ||
	    now_us > UINT64_MAX - INTEL_WIFI_RUNTIME_COMMAND_TIMEOUT_US) {
		return INTEL_WIFI_RUNTIME_INVALID;
	}

	/*
	 * Refuses an image that does not list the runtime commands as expected.
	 */
	result = drv_intel_wifi_runtime_validate(api, profile);
	if (result != INTEL_WIFI_RUNTIME_OK)
		return result;

	/* Starts at the first step with one command timeout. */
	kern_memset(&started, 0, sizeof(started));
	started.profile = *profile;
	started.generation = generation;
	started.deadline = now_us + INTEL_WIFI_RUNTIME_COMMAND_TIMEOUT_US;
	started.step = INTEL_WIFI_RUNTIME_STEP_TRANSMIT_CHAINS;
	started.active = 1U;

	/* Succeeded: publishes the started sequence. */
	*state = started;
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Encodes the command of the step the sequence is waiting on.
 */
int
drv_intel_wifi_runtime_current(
	const struct intel_wifi_runtime_state *state,
	uint64_t now_us,
	struct intel_wifi_runtime_command *command)
{
	int error;

	/* Refuses a sequence that is not running. */
	if (state == NULL ||
	    command == NULL ||
	    !state->active ||
	    state->terminal ||
	    state->generation == 0U) {
		return INTEL_WIFI_RUNTIME_INVALID;
	}

	/* Reports a step whose time is up. */
	if (now_us >= state->deadline)
		return INTEL_WIFI_RUNTIME_TIMEOUT;

	/* Encodes the step's command. */
	error = drv_intel_wifi_runtime_command_encode(
		state->step, &state->profile, command);
	if (error != INTEL_WIFI_RUNTIME_OK)
		return error;

	/* Succeeded. */
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Takes the answer to one step and moves the sequence to the next step.
 */
int
drv_intel_wifi_runtime_ack(
	struct intel_wifi_runtime_state *state,
	uint32_t generation,
	enum intel_wifi_runtime_step step,
	uint64_t now_us)
{
	enum intel_wifi_runtime_step next;

	/* Refuses a missing state and an unset epoch. */
	if (state == NULL || generation == 0U)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses a step past the end. */
	if ((unsigned int)step >= (unsigned int)INTEL_WIFI_RUNTIME_STEP_DONE)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* Refuses an answer of an earlier firmware epoch. */
	if (generation != state->generation)
		return INTEL_WIFI_RUNTIME_STALE;

	/* An answer after the sequence ended is a repeat. */
	if (state->terminal || !state->active)
		return INTEL_WIFI_RUNTIME_DUPLICATE;

	/* Ends the sequence when the step's time is up. */
	if (now_us >= state->deadline) {
		state->active = 0U;
		state->terminal = 1U;
		return INTEL_WIFI_RUNTIME_TIMEOUT;
	}

	/*
	 * An answer to an earlier step is a repeat; one to a later step is out
	 * of order.
	 */
	if (step != state->step) {
		/* An earlier step was already answered. */
		if (step < state->step)
			return INTEL_WIFI_RUNTIME_DUPLICATE;
		return INTEL_WIFI_RUNTIME_OUT_OF_ORDER;
	}

	/* Moves to the next step this profile sends. */
	next = iwifi_runtime_next_step(step, &state->profile);
	state->step = next;

	/* Ends the sequence after its last step. */
	if (next == INTEL_WIFI_RUNTIME_STEP_DONE) {
		state->active = 0U;
		state->terminal = 1U;
		return INTEL_WIFI_RUNTIME_COMPLETE;
	}

	/* Ends the sequence when the next deadline would overflow. */
	if (now_us > UINT64_MAX - INTEL_WIFI_RUNTIME_COMMAND_TIMEOUT_US) {
		state->active = 0U;
		state->terminal = 1U;
		return INTEL_WIFI_RUNTIME_TIMEOUT;
	}

	/* Gives the next step one command timeout. */
	state->deadline = now_us + INTEL_WIFI_RUNTIME_COMMAND_TIMEOUT_US;

	/* Succeeded: the sequence waits on the next step. */
	return INTEL_WIFI_RUNTIME_OK;
}

/*
 * Ends the sequence when the step it waits on has run out of time.
 */
int
drv_intel_wifi_runtime_expire(
	struct intel_wifi_runtime_state *state,
	uint64_t now_us)
{
	/* Refuses a missing or unstarted state. */
	if (state == NULL || state->generation == 0U)
		return INTEL_WIFI_RUNTIME_INVALID;

	/* A sequence that already ended cannot expire again. */
	if (state->terminal || !state->active)
		return INTEL_WIFI_RUNTIME_DUPLICATE;

	/* The step still has time. */
	if (now_us < state->deadline)
		return INTEL_WIFI_RUNTIME_OK;

	/* Ends the sequence. */
	state->active = 0U;
	state->terminal = 1U;

	/* Reports the timeout. */
	return INTEL_WIFI_RUNTIME_TIMEOUT;
}

/*
 * Returns the capability word of a version 10 answer in the bit positions of
 * version 6, which the caps module reads: 160 MHz and 80 MHz as carried, 40
 * MHz always allowed, and the 11ax disable bit moved from bit 13 to bit 10.
 */
static uint16_t
iwifi_runtime_mcc_capabilities_v10(
	uint32_t word)
{
	uint16_t capabilities;

	/* The 40 MHz width is allowed in every country of this version. */
	capabilities = IWIFI_RUNTIME_MCC_V6_BIT_40;

	/* Moves the 160 MHz, 80 MHz and 11ax bits to their old places. */
	if ((word & IWIFI_RUNTIME_MCC_V10_BIT_160) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_160;
	if ((word & IWIFI_RUNTIME_MCC_V10_BIT_80) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_80;
	if ((word & IWIFI_RUNTIME_MCC_V10_BIT_11AX_DISABLED) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_11AX_DISABLED;

	/* Succeeded: the version 6 positions. */
	return capabilities;
}

/*
 * Returns the capability word of a version 5 answer in the bit positions of
 * version 6, which the caps module reads: 160 MHz and 80 MHz as carried, 40
 * MHz allowed unless the word forbids it, and the 11ax disable bit as carried.
 * Every other bit is left out.
 */
static uint16_t
iwifi_runtime_mcc_capabilities_v5(
	uint16_t word)
{
	uint16_t capabilities;

	/* The 40 MHz width is allowed unless the word forbids it. */
	capabilities = 0U;
	if ((word & IWIFI_RUNTIME_MCC_V5_BIT_40_FORBIDDEN) == 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_40;

	/* Moves the 160 MHz and 80 MHz bits to their places in version 6. */
	if ((word & IWIFI_RUNTIME_MCC_V5_BIT_160) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_160;
	if ((word & IWIFI_RUNTIME_MCC_V5_BIT_80) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_80;

	/* Keeps the 11ax disable bit where it is. */
	if ((word & IWIFI_RUNTIME_MCC_V5_BIT_11AX_DISABLED) != 0U)
		capabilities |= IWIFI_RUNTIME_MCC_V6_BIT_11AX_DISABLED;

	/* Succeeded: the version 6 positions. */
	return capabilities;
}

/*
 * Reports whether a runtime profile is one the runtime can run: 1 when it is,
 * 0 when not.
 */
static int
iwifi_runtime_profile_valid(
	const struct intel_wifi_runtime_profile *profile)
{
	int set;

	/*
	 * Rejects a missing profile, chain masks out of range and flags other
	 * than 0 or 1.
	 */
	if (profile == NULL ||
	    profile->tx_chain_mask == 0U ||
	    profile->rx_chain_mask == 0U ||
	    profile->tx_chain_mask > 0x07U ||
	    profile->rx_chain_mask > 0x07U ||
	    profile->firmware_regulatory > 1U ||
	    profile->ltr_enabled > 1U) {
		return 0;
	}

	/* Rejects a country answer version the decoder does not read. */
	if (profile->country_response_version != 0U &&
	    profile->country_response_version !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V5_VERSION &&
	    profile->country_response_version !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_VERSION &&
	    profile->country_response_version !=
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION) {
		return 0;
	}

	/* Rejects an image without the short scan setup command. */
	set = iwifi_runtime_bit(profile->api_changes, 4U,
				INTEL_WIFI_RUNTIME_API_BIT_SHORT_SCAN_SETUP);
	if (!set)
		return 0;

	/*
	 * Rejects an image without the wider channel records of the scan
	 * request.
	 */
	set = iwifi_runtime_bit(profile->api_changes, 4U,
				INTEL_WIFI_RUNTIME_API_BIT_WIDE_CHANNEL_RECORDS);
	if (!set)
		return 0;

	/*
	 * Rejects an image that does not put the DS element in probe requests.
	 */
	set = iwifi_runtime_bit(profile->capabilities, 5U,
				INTEL_WIFI_RUNTIME_FEATURE_BIT_PROBE_DS_ELEMENT);
	if (!set)
		return 0;

	/* Rejects an image that allocates its queues dynamically. */
	set = iwifi_runtime_bit(profile->capabilities, 5U,
				INTEL_WIFI_RUNTIME_FEATURE_BIT_DYNAMIC_QUEUES);
	if (set)
		return 0;

	/* Rejects an image without the firmware's own thermal stop. */
	set = iwifi_runtime_bit(profile->capabilities, 5U,
				INTEL_WIFI_RUNTIME_FEATURE_BIT_FIRMWARE_THERMAL_STOP);
	if (!set)
		return 0;

	/* A firmware regulatory domain needs country updates of either kind. */
	if (profile->firmware_regulatory) {
		/*
		 * The country update API, or failing that the country list
		 * feature.
		 */
		set = iwifi_runtime_bit(profile->api_changes, 4U,
					INTEL_WIFI_RUNTIME_API_BIT_COUNTRY_UPDATE);
		if (!set) {
			set = iwifi_runtime_bit(
				profile->capabilities, 5U,
				INTEL_WIFI_RUNTIME_FEATURE_BIT_COUNTRY_LIST);
		}

		/* Rejects an image with neither. */
		if (!set)
			return 0;

		/*
		 * Rejects an image whose country updates do not include
		 * 802.11ax.
		 */
		set = iwifi_runtime_bit(profile->capabilities, 5U,
					INTEL_WIFI_RUNTIME_FEATURE_BIT_COUNTRY_UPDATE_HE);
		if (!set)
			return 0;
	}

	/* The profile is usable. */
	return 1;
}

/*
 * Reports whether a bit is set in a set of words: 1 when it is, 0 when it is
 * not or lies past the last word.
 */
static int
iwifi_runtime_bit(
	const uint32_t *words,
	size_t count,
	unsigned int bit)
{
	size_t word;
	uint32_t mask;

	/* A bit past the last word, or of a missing set, is not set. */
	word = bit / 32U;
	if (words == NULL || word >= count)
		return 0;

	/* Bit n is bit n % 32 of word n / 32. */
	mask = UINT32_C(1) << (bit % 32U);
	if ((words[word] & mask) == 0U)
		return 0;

	/* The bit is set. */
	return 1;
}

/* Reports whether a profile sends a step: 1 when it does, 0 when not. */
static int
iwifi_runtime_step_enabled(
	enum intel_wifi_runtime_step step,
	const struct intel_wifi_runtime_profile *profile)
{
	int self_latency;

	/*
	 * The latency command is sent only with LTR on and when the firmware
	 * does not set it.
	 */
	if (step == INTEL_WIFI_RUNTIME_STEP_LATENCY_TOLERANCE) {
		/* Without LTR the command is not sent. */
		if (!profile->ltr_enabled)
			return 0;

		/* A firmware that sets the latency itself needs no command. */
		self_latency = iwifi_runtime_bit(
			profile->capabilities, 5U,
			INTEL_WIFI_RUNTIME_FEATURE_BIT_SELF_LATENCY);
		if (self_latency)
			return 0;

		/* The command is sent. */
		return 1;
	}

	/* The country update is sent only with a firmware regulatory domain. */
	if (step == INTEL_WIFI_RUNTIME_STEP_COUNTRY_UPDATE)
		return profile->firmware_regulatory;

	/* A step past the end is not sent. */
	if (step >= INTEL_WIFI_RUNTIME_STEP_DONE)
		return 0;

	/* Every other step is sent. */
	return 1;
}

/* Stores a 32-bit value in little-endian byte order. */
static void
iwifi_runtime_put_le32(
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
iwifi_runtime_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_runtime_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a 16-bit little-endian value. */
static uint16_t
iwifi_runtime_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Finds the step after a step that this profile sends. */
static enum intel_wifi_runtime_step
iwifi_runtime_next_step(
	enum intel_wifi_runtime_step step,
	const struct intel_wifi_runtime_profile *profile)
{
	unsigned int next;
	int enabled;

	/*
	 * Skips the steps the profile does not send; the end stops the search.
	 */
	next = (unsigned int)step + 1U;
	while (next < (unsigned int)INTEL_WIFI_RUNTIME_STEP_DONE) {
		/* Stops at a step that is sent. */
		enabled = iwifi_runtime_step_enabled(
			(enum intel_wifi_runtime_step)next, profile);
		if (enabled)
			break;

		/* Tries the following step. */
		next++;
	}

	/* Reports the step found, or the end. */
	return (enum intel_wifi_runtime_step)next;
}
