/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private firmware protocol codecs.
 */

#include "intel-wifi-protocol.h"
#include <drivers/kapi/kcrt.h>

/* One row of the command version table that the driver requires. */
struct iwifi_required_version {
	uint8_t group;
	uint8_t opcode;
	uint8_t command_version;
	uint8_t notification_version;
};

static void iwifi_protocol_version_at(const struct intel_wifi_protocol_command_table *table, size_t index, struct intel_wifi_protocol_command_version *version);
static int iwifi_protocol_required_version(const struct intel_wifi_protocol_command_table *table, const struct iwifi_required_version *required);
static int iwifi_protocol_message_validate(const struct intel_wifi_protocol_message *message, uint8_t group, uint8_t opcode, uint8_t version, uint32_t generation, size_t minimum_payload_length, size_t maximum_payload_length);
static uint16_t iwifi_protocol_get_le16(const uint8_t *bytes);
static void iwifi_protocol_lmac_decode(const uint8_t *bytes, struct intel_wifi_protocol_lmac_alive *lmac);
static uint32_t iwifi_protocol_get_le32(const uint8_t *bytes);
static uint64_t iwifi_protocol_get_le64(const uint8_t *bytes);
static int iwifi_protocol_table_validate(const struct intel_wifi_protocol_command_table *table, const struct iwifi_required_version *required, size_t required_count);
static int iwifi_protocol_alive_decode_layout(const struct intel_wifi_protocol_message *message, uint32_t generation, uint8_t version, size_t size, int sku_required, struct intel_wifi_protocol_alive *alive);

/*
 * The command versions the boot path depends on, as the pinned firmware
 * lists them.
 *
 * Each row is family, opcode, command layout version and notification layout
 * version: ALIVE (0, 1) has no command and notification version 6; SCAN_SETUP
 * (1, 0x0c) is version 5 and SCAN_START (1, 0x0d) version 17; NVM_HANDOFF (12,
 * 0) is version 1; NVM_QUERY (12, 2) is command version 1 with a version 4
 * answer; PNVM_ACCEPTED (12, 0xfe) has no command and notification version 1.
 * 99 is the image's "no version".  The boot is refused when the image lists
 * any of them differently, because the layouts the driver writes and reads are
 * those versions.
 *
 * Values referenced: linux-firmware 20260410
 * intel/iwlwifi/iwlwifi-so-a0-gf-a0-89.ucode (the command version record,
 * type 48, read by zedBSD) and Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h and
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (the family and opcode
 * numbers).
 */
static const struct iwifi_required_version iwifi_api89_required[] = {
	{0x00U, 0x01U, 99U, 6U},
	{0x01U, 0x0cU, 5U, 0U},
	{0x01U, 0x0dU, 17U, 0U},
	{0x0cU, 0x00U, 1U, 0U},
	{0x0cU, 0x02U, 1U, 4U},
	{0x0cU, 0xfeU, 99U, 1U}};

/*
 * The commands the driver sends and the notifications it reads when it runs a
 * core 107 image, as the six core 107 images list them.
 *
 * Each row is family, opcode, command layout version and notification layout
 * version; 99 is the image's "no version".  The six images list the same
 * versions for these commands and differ only in commands the driver does not
 * use.  The driver is refused an image that lists any of them differently,
 * because the layouts it writes and reads are those versions.
 *
 * Value referenced: linux-firmware 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
 * intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode (command version record, type
 * 48, read by zedBSD) and the five other *-c107.ucode images of the same tag.
 */
static const struct iwifi_required_version iwifi_core107_required[] = {
	{0x00U, 0x01U, 99U, 8U},
	{0x00U, 0xc1U, 99U, 9U},
	{0x00U, 0xc5U, 99U, 7U},
	{0x01U, 0x08U, 6U, 0U},
	{0x01U, 0x0cU, 5U, 0U},
	{0x01U, 0x0dU, 18U, 0U},
	{0x01U, 0x0eU, 1U, 0U},
	{0x01U, 0x1cU, 12U, 9U},
	{0x01U, 0x77U, 7U, 0U},
	{0x01U, 0x98U, 1U, 0U},
	{0x01U, 0x9bU, 6U, 0U},
	{0x01U, 0xa9U, 3U, 0U},
	{0x01U, 0xc8U, 1U, 10U},
	{0x01U, 0xd0U, 1U, 0U},
	{0x01U, 0xd2U, 4U, 0U},
	{0x01U, 0xeeU, 3U, 0U},
	{0x02U, 0x01U, 2U, 0U},
	{0x03U, 0x05U, 2U, 0U},
	{0x03U, 0x08U, 4U, 0U},
	{0x03U, 0x09U, 8U, 0U},
	{0x03U, 0x0aU, 3U, 0U},
	{0x03U, 0xfbU, 99U, 3U},
	{0x04U, 0x04U, 1U, 0U},
	{0x05U, 0x08U, 3U, 0U},
	{0x05U, 0x0fU, 6U, 0U},
	{0x05U, 0x16U, 2U, 1U},
	{0x05U, 0x17U, 3U, 2U},
	{0x05U, 0x18U, 1U, 0U},
	{0x05U, 0xf7U, 99U, 4U},
	{0x0cU, 0x00U, 1U, 0U},
	{0x0cU, 0x02U, 1U, 5U},
	{0x0cU, 0xfeU, 99U, 1U}};

/*
 * The same list for the API 100 images, without the ALIVE row and the
 * country-answer row, which are checked separately because the two API 100 GF
 * images list the ALIVE notification at version 7 and at version 8, and the
 * country answer (1, 0xc8) at notification version 6 in the GF images and at
 * 5 in the HR image.
 *
 * Value referenced: linux-firmware 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
 * intel/iwlwifi/iwlwifi-bz-b0-gf-a0-100.ucode and
 * intel/iwlwifi/iwlwifi-sc-a0-gf-a0-100.ucode (command version record, type
 * 48, read by zedBSD).
 */
static const struct iwifi_required_version iwifi_api100_required[] = {
	{0x00U, 0xc1U, 99U, 5U},
	{0x00U, 0xc5U, 99U, 5U},
	{0x01U, 0x08U, 4U, 0U},
	{0x01U, 0x0cU, 5U, 0U},
	{0x01U, 0x0dU, 17U, 0U},
	{0x01U, 0x0eU, 1U, 0U},
	{0x01U, 0x1cU, 10U, 8U},
	{0x01U, 0x77U, 7U, 0U},
	{0x01U, 0x98U, 1U, 0U},
	{0x01U, 0x9bU, 6U, 0U},
	{0x01U, 0xa9U, 1U, 0U},
	{0x01U, 0xd0U, 1U, 0U},
	{0x01U, 0xd2U, 4U, 0U},
	{0x01U, 0xeeU, 3U, 0U},
	{0x02U, 0x01U, 2U, 0U},
	{0x03U, 0x05U, 2U, 0U},
	{0x03U, 0x08U, 3U, 0U},
	{0x03U, 0x09U, 7U, 0U},
	{0x03U, 0x0aU, 2U, 0U},
	{0x03U, 0xfbU, 99U, 3U},
	{0x04U, 0x04U, 1U, 0U},
	{0x05U, 0x08U, 3U, 0U},
	{0x05U, 0x0fU, 4U, 0U},
	{0x05U, 0x16U, 2U, 1U},
	{0x05U, 0x17U, 3U, 2U},
	{0x05U, 0x18U, 1U, 0U},
	{0x05U, 0xf7U, 99U, 3U},
	{0x0cU, 0x00U, 1U, 0U},
	{0x0cU, 0x02U, 1U, 4U},
	{0x0cU, 0xfeU, 99U, 1U}};

/*
 * The commands that neither the API 100 nor the core 107 images list.  The
 * versions of a row are not used.
 *
 * Value referenced: linux-firmware 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
 * intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode and
 * iwlwifi-bz-b0-gf-a0-100.ucode (command version record, type 48, read by
 * zedBSD).
 */
static const struct iwifi_required_version iwifi_profile_absent[] = {
	{0x02U, 0x03U, 0U, 0U},
	{0x00U, 0x04U, 0U, 0U},
	{0x05U, 0x00U, 0U, 0U}};

/* The ALIVE notification versions the two API 100 images list. */
#define IWIFI_API100_ALIVE_VERSION_LOW 7U
#define IWIFI_API100_ALIVE_VERSION_HIGH 8U

/*
 * The country-answer command version and the two notification versions the
 * API 100 images list.
 *
 * Values referenced: linux-firmware 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
 * intel/iwlwifi/iwlwifi-bz-b0-gf-a0-100.ucode (version 6) and
 * intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode (version 5) (command version
 * record, type 48, read by zedBSD).
 */
#define IWIFI_API100_COUNTRY_OPCODE 0xc8U
#define IWIFI_API100_COUNTRY_COMMAND_VERSION 1U
#define IWIFI_API100_COUNTRY_NOTIFICATION_LOW 5U
#define IWIFI_API100_COUNTRY_NOTIFICATION_HIGH 6U

/*
 * Takes the command version record of an image as a table, without copying it.
 */
int
drv_intel_wifi_protocol_command_table_parse(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_protocol_command_table *table)
{
	struct intel_wifi_protocol_command_table parsed;

	/* Refuses missing buffers. */
	if (bytes == NULL || table == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a record that is empty or not made of whole entries. */
	if (length == 0U ||
	    length % INTEL_WIFI_PROTOCOL_COMMAND_VERSION_ENTRY_SIZE != 0U) {
		return INTEL_WIFI_PROTOCOL_TRUNCATED;
	}

	/* Refuses more entries than any pinned image carries. */
	parsed.count = length / INTEL_WIFI_PROTOCOL_COMMAND_VERSION_ENTRY_SIZE;
	if (parsed.count > INTEL_WIFI_PROTOCOL_COMMAND_COUNT_MAX)
		return INTEL_WIFI_PROTOCOL_OVERSIZED;

	/* Publishes the table. */
	parsed.bytes = bytes;
	*table = parsed;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Finds the versions the table lists for one command of one family.
 */
int
drv_intel_wifi_protocol_command_version_lookup(
	const struct intel_wifi_protocol_command_table *table,
	uint8_t group,
	uint8_t opcode,
	struct intel_wifi_protocol_command_version *version)
{
	struct intel_wifi_protocol_command_version entry;
	struct intel_wifi_protocol_command_version candidate;
	size_t index;
	int found = 0;

	/* Refuses a missing or impossible table and a missing output. */
	if (table == NULL ||
	    version == NULL ||
	    table->bytes == NULL ||
	    table->count == 0U ||
	    table->count > INTEL_WIFI_PROTOCOL_COMMAND_COUNT_MAX) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/*
	 * Scans every entry; a command listed twice makes the table ambiguous.
	 */
	kern_memset(&candidate, 0, sizeof(candidate));
	for (index = 0; index < table->count; index++) {
		iwifi_protocol_version_at(table, index, &entry);

		/* Takes the entry of the command. */
		if (entry.group == group && entry.opcode == opcode) {
			/* A second entry of the same command is refused. */
			if (found)
				return INTEL_WIFI_PROTOCOL_DUPLICATE;
			candidate = entry;
			found = 1;
		}
	}

	/* Reports a command the table does not list. */
	if (!found)
		return INTEL_WIFI_PROTOCOL_MISSING;

	/* Succeeded: reports the versions of the command. */
	*version = candidate;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Checks that a table is the one of the pinned API 89 image.
 */
int
drv_intel_wifi_protocol_command_table_validate_api89(
	const struct intel_wifi_protocol_command_table *table)
{
	int result;
	struct intel_wifi_protocol_command_version sentinel;
	size_t index;

	/* Refuses a missing table. */
	if (table == NULL || table->bytes == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a table of another length. */
	if (table->count != INTEL_WIFI_PROTOCOL_API89_COMMAND_COUNT)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Reads the last entry, which must be the all-zero end mark. */
	iwifi_protocol_version_at(table, table->count - 1U, &sentinel);
	if (sentinel.opcode != 0U ||
	    sentinel.group != 0U ||
	    sentinel.command_version != 0U ||
	    sentinel.notification_version != 0U) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Requires every version the boot path depends on. */
	for (index = 0; index < sizeof(iwifi_api89_required) /
					sizeof(iwifi_api89_required[0]);
	     index++) {
		/* Refuses the table at the first version that differs. */
		result = iwifi_protocol_required_version(
			table, &iwifi_api89_required[index]);
		if (result != INTEL_WIFI_PROTOCOL_OK)
			return result;
	}

	/* Succeeded: the table is the pinned image's. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Checks that a command-version table speaks the core 107 command set the
 * driver encodes.
 *
 * The count is not checked here: the six core 107 images share the list and
 * their count is checked against the pinned image when the file is loaded.
 */
int
drv_intel_wifi_protocol_command_table_validate_core107(
	const struct intel_wifi_protocol_command_table *table)
{
	/* Requires the core 107 list and the absent list. */
	return iwifi_protocol_table_validate(
		table, iwifi_core107_required,
		sizeof(iwifi_core107_required) /
			sizeof(iwifi_core107_required[0]));
}

/*
 * Checks that a command-version table speaks the API 100 command set the
 * driver encodes.
 *
 * The two API 100 GF images differ in the ALIVE notification version, 7 for
 * the Bz image and 8 for the Sc image, and both are accepted.  The country
 * answer is accepted at notification version 5 (the HR image) and 6 (the GF
 * images).
 */
int
drv_intel_wifi_protocol_command_table_validate_api100(
	const struct intel_wifi_protocol_command_table *table)
{
	struct intel_wifi_protocol_command_version alive;
	struct intel_wifi_protocol_command_version country;
	int result;

	/* Requires the API 100 list and the absent list. */
	result = iwifi_protocol_table_validate(
		table, iwifi_api100_required,
		sizeof(iwifi_api100_required) /
			sizeof(iwifi_api100_required[0]));
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Finds the ALIVE notification, which has no command version. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
		INTEL_WIFI_PROTOCOL_ALIVE_OPCODE, &alive);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Refuses an ALIVE command version other than "none". */
	if (alive.command_version != INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses an ALIVE notification version other than 7 and 8. */
	if (alive.notification_version != IWIFI_API100_ALIVE_VERSION_LOW &&
	    alive.notification_version != IWIFI_API100_ALIVE_VERSION_HIGH) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Finds the country answer, a command with a notification version. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC_WIDE,
		IWIFI_API100_COUNTRY_OPCODE, &country);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Refuses another command version of the country update. */
	if (country.command_version != IWIFI_API100_COUNTRY_COMMAND_VERSION)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses a country answer version other than 5 and 6. */
	if (country.notification_version !=
		    IWIFI_API100_COUNTRY_NOTIFICATION_LOW &&
	    country.notification_version !=
		    IWIFI_API100_COUNTRY_NOTIFICATION_HIGH) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Succeeded: the table is one of the two pinned API 100 images'. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Decodes an ALIVE notification of version 8.
 */
int
drv_intel_wifi_protocol_alive_decode_v8(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_protocol_alive *alive)
{
	/* Decodes the 152-byte layout. */
	return iwifi_protocol_alive_decode_layout(
		message, generation, INTEL_WIFI_PROTOCOL_ALIVE_V8_VERSION,
		INTEL_WIFI_PROTOCOL_ALIVE_V8_SIZE, 1, alive);
}

/*
 * Decodes the ALIVE notification of a device whose firmware was chosen from
 * the board-variant table.
 *
 * Versions 6 and 7 have the 144-byte layout and version 8 the 152-byte one;
 * every check of the other decoders applies, except that an all-zero board
 * signature is accepted and stored as zero, because the firmware of these
 * devices takes no platform data.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/pnvm.c (iwl_pnvm_load: an all-zero
 * board signature means no platform-data step).
 */
int
drv_intel_wifi_protocol_alive_decode_variant(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_protocol_alive *alive)
{
	uint8_t version;

	/* Decodes the 152-byte layout of version 8. */
	if (message != NULL &&
	    message->version == INTEL_WIFI_PROTOCOL_ALIVE_V8_VERSION) {
		return iwifi_protocol_alive_decode_layout(
			message, generation, INTEL_WIFI_PROTOCOL_ALIVE_V8_VERSION,
			INTEL_WIFI_PROTOCOL_ALIVE_V8_SIZE, 0, alive);
	}

	/*
	 * Takes the 144-byte layout of version 7 when the message carries it,
	 * else of version 6, which refuses every other version as unsupported
	 * after the checks of the epoch.
	 */
	version = INTEL_WIFI_PROTOCOL_ALIVE_VERSION;
	if (message != NULL &&
	    message->version == INTEL_WIFI_PROTOCOL_ALIVE_V7_VERSION) {
		version = INTEL_WIFI_PROTOCOL_ALIVE_V7_VERSION;
	}
	return iwifi_protocol_alive_decode_layout(
		message, generation, version, INTEL_WIFI_PROTOCOL_ALIVE_SIZE, 0,
		alive);
}

/*
 * Checks that an answer is the one a pending command waits for.
 */
int
drv_intel_wifi_protocol_command_response_validate(
	const struct intel_wifi_protocol_message *message,
	const struct intel_wifi_protocol_pending_command *pending)
{
	int result;

	/* Refuses a missing pending command. */
	if (pending == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a command whose answer layout is unknown. */
	if (pending->response_version == INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses impossible answer bounds. */
	if (pending->minimum_response_length >
		    pending->maximum_response_length ||
	    pending->maximum_response_length >
		    INTEL_WIFI_PROTOCOL_COMMAND_RESPONSE_MAX) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/*
	 * Checks the family, opcode, version, epoch and length of the answer.
	 */
	result = iwifi_protocol_message_validate(
		message, pending->group, pending->opcode,
		pending->response_version, pending->generation,
		pending->minimum_response_length,
		pending->maximum_response_length);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Refuses an answer from another ring slot. */
	if (message->queue != pending->queue ||
	    message->index != pending->index) {
		return INTEL_WIFI_PROTOCOL_TOKEN_MISMATCH;
	}

	/* Succeeded: the answer belongs to the command. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Decodes the ALIVE notification of a firmware start, version 6 or 7.
 */
int
drv_intel_wifi_protocol_alive_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_protocol_alive *alive)
{
	uint8_t version;

	/* Takes the version the message carries when it is 7, else 6. */
	version = INTEL_WIFI_PROTOCOL_ALIVE_VERSION;
	if (message != NULL &&
	    message->version == INTEL_WIFI_PROTOCOL_ALIVE_V7_VERSION) {
		version = INTEL_WIFI_PROTOCOL_ALIVE_V7_VERSION;
	}

	/* Decodes the 144-byte layout. */
	return iwifi_protocol_alive_decode_layout(
		message, generation, version, INTEL_WIFI_PROTOCOL_ALIVE_SIZE, 1,
		alive);
}

/*
 * Decodes the ALIVE notification of a two-image device.
 *
 * The image lists no usable version for the notification, so the layout is
 * told by its length: one lower-MAC record, or two.  Any other length is
 * refused.  The notification carries no board signature or restore region,
 * so those fields stay zero.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/fw.c (iwl_alive_fn).
 */
int
drv_intel_wifi_protocol_alive_decode_split(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_protocol_alive *alive)
{
	struct intel_wifi_protocol_alive decoded;
	const uint8_t *bytes;
	const uint8_t *umac;
	int result;

	/* Refuses a missing message or output. */
	if (message == NULL || alive == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Checks the notification's identity, whatever version it carries. */
	result = iwifi_protocol_message_validate(
		message, INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
		INTEL_WIFI_PROTOCOL_ALIVE_OPCODE, message->version, generation,
		INTEL_WIFI_PROTOCOL_ALIVE_ONE_LMAC_SIZE,
		INTEL_WIFI_PROTOCOL_ALIVE_TWO_LMAC_SIZE);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Refuses a length between the two layouts. */
	if (message->payload_length != INTEL_WIFI_PROTOCOL_ALIVE_ONE_LMAC_SIZE &&
	    message->payload_length != INTEL_WIFI_PROTOCOL_ALIVE_TWO_LMAC_SIZE) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/* Decodes the status and the first lower-MAC record. */
	bytes = message->payload;
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.status = iwifi_protocol_get_le16(bytes);
	decoded.flags = iwifi_protocol_get_le16(bytes + 2U);
	iwifi_protocol_lmac_decode(bytes + 4U, &decoded.lmac[0]);

	/* Decodes the second lower-MAC record when there is one. */
	umac = bytes + 52U;
	if (message->payload_length == INTEL_WIFI_PROTOCOL_ALIVE_TWO_LMAC_SIZE) {
		iwifi_protocol_lmac_decode(bytes + 52U, &decoded.lmac[1]);
		umac = bytes + 100U;
	}

	/* Decodes the upper-MAC record. */
	decoded.umac.major = iwifi_protocol_get_le32(umac);
	decoded.umac.minor = iwifi_protocol_get_le32(umac + 4U);
	decoded.umac.upper_error_log_address = iwifi_protocol_get_le32(umac + 8U);
	decoded.umac.trace_buffer_address = iwifi_protocol_get_le32(umac + 12U);

	/* Refuses a firmware that reports an error status. */
	if (decoded.status != INTEL_WIFI_PROTOCOL_ALIVE_HEALTHY)
		return INTEL_WIFI_PROTOCOL_FAILED;

	/* Succeeded: publishes the decoded notification. */
	*alive = decoded;
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Validates the notification that the firmware accepted the PNVM sections.
 */
int
drv_intel_wifi_protocol_pnvm_accepted(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation)
{
	int error;

	/* Checks the notification's identity and exact size. */
	error = iwifi_protocol_message_validate(
		message, INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE,
		INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_OPCODE,
		INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_VERSION, generation,
		INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_SIZE,
		INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_SIZE);
	if (error != INTEL_WIFI_PROTOCOL_OK)
		return error;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Validates the notification that ends the initialization stage.
 */
int
drv_intel_wifi_protocol_init_finished(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation)
{
	int error;

	/*
	 * Checks the notification's identity and exact size; it has no version.
	 */
	error = iwifi_protocol_message_validate(
		message, INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
		INTEL_WIFI_PROTOCOL_INIT_FINISHED_OPCODE,
		INTEL_WIFI_PROTOCOL_UNKNOWN_VERSION, generation,
		INTEL_WIFI_PROTOCOL_INIT_FINISHED_SIZE,
		INTEL_WIFI_PROTOCOL_INIT_FINISHED_SIZE);
	if (error != INTEL_WIFI_PROTOCOL_OK)
		return error;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Decodes the answer to the NVM query: bands, chains and channel flags.
 */
int
drv_intel_wifi_protocol_nvm_query_decode(
	const struct intel_wifi_protocol_message *message,
	const struct intel_wifi_protocol_pending_command *pending,
	struct intel_wifi_protocol_nvm *nvm)
{
	struct intel_wifi_protocol_channel *channel_24;
	struct intel_wifi_protocol_channel *channel_5;

	/*
	 * The 5 GHz channel numbers in the order the firmware lists their flag
	 * words after the 14 channels of 2.4 GHz.
	 *
	 * Values referenced: IEEE Std 802.11-2020 Annex E (the channel numbers)
	 * and Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c
	 * (the order of the channels).
	 */
	static const uint8_t
		channel_5ghz[INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT] = {
			36U,  40U,  44U,  48U,	52U,  56U,  60U,  64U,
			68U,  72U,  76U,  80U,	84U,  88U,  92U,  96U,
			100U, 104U, 108U, 112U, 116U, 120U, 124U, 128U,
			132U, 136U, 140U, 144U, 149U, 153U, 157U, 161U,
			165U, 169U, 173U, 177U, 181U};
	struct intel_wifi_protocol_nvm decoded;
	const uint8_t *bytes;
	uint32_t tx_chains, rx_chains;
	size_t index, channel_count, channel_offset;
	size_t answer_size;
	int result;

	/* Refuses missing arguments. */
	if (pending == NULL || nvm == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a pending command other than the NVM query. */
	if (pending->group != INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE ||
	    pending->opcode != INTEL_WIFI_PROTOCOL_NVM_QUERY_OPCODE) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/*
	 * Takes the answer size of the version the command waits for: 468
	 * bytes for version 4, 488 for version 5, whose five more channel words
	 * follow the first 110 that both versions read.
	 *
	 * Values referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (struct
	 * iwl_nvm_get_info_rsp, IWL_NUM_CHANNELS_V3).
	 */
	if (pending->response_version == INTEL_WIFI_PROTOCOL_NVM_QUERY_VERSION) {
		answer_size = INTEL_WIFI_PROTOCOL_NVM_QUERY_SIZE;
	} else if (pending->response_version ==
		   INTEL_WIFI_PROTOCOL_NVM_QUERY_V5_VERSION) {
		answer_size = INTEL_WIFI_PROTOCOL_NVM_QUERY_V5_SIZE;
	} else {
		/* Refuses an answer version the driver does not read. */
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Refuses a command whose answer length is not that size exactly. */
	if (pending->minimum_response_length != answer_size ||
	    pending->maximum_response_length != answer_size) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Checks that the answer belongs to the command. */
	result = drv_intel_wifi_protocol_command_response_validate(message,
								    pending);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Decodes the fixed part of the answer. */
	bytes = message->payload;
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.nvm_flags = iwifi_protocol_get_le32(bytes);
	decoded.nvm_revision = iwifi_protocol_get_le16(bytes + 4U);
	decoded.board_kind = bytes[6];
	decoded.hardware_address_count = bytes[7];
	decoded.standard_flags = iwifi_protocol_get_le32(bytes + 8U);
	tx_chains = iwifi_protocol_get_le32(bytes + 12U);
	rx_chains = iwifi_protocol_get_le32(bytes + 16U);
	decoded.firmware_regulatory = iwifi_protocol_get_le32(bytes + 20U) != 0U;
	decoded.channel_total = iwifi_protocol_get_le32(bytes + 24U);

	/* Refuses a radio whose fuses were never programmed. */
	if ((decoded.nvm_flags &
	     INTEL_WIFI_PROTOCOL_NVM_FUSES_BLANK) != 0U) {
		return INTEL_WIFI_PROTOCOL_FAILED;
	}

	/* Notes the bands and the 802.11 amendments the module may use. */
	decoded.band_24_enabled =
		(decoded.standard_flags &
		 INTEL_WIFI_PROTOCOL_NVM_BAND_24_ENABLED) != 0U;
	decoded.band_52_enabled =
		(decoded.standard_flags &
		 INTEL_WIFI_PROTOCOL_NVM_BAND_52_ENABLED) != 0U;
	decoded.standard_11n = (decoded.standard_flags &
			      INTEL_WIFI_PROTOCOL_NVM_11N_ENABLED) != 0U;
	decoded.standard_11ac = (decoded.standard_flags &
			       INTEL_WIFI_PROTOCOL_NVM_11AC_ENABLED) != 0U;
	decoded.standard_11ax = (decoded.standard_flags &
			      INTEL_WIFI_PROTOCOL_NVM_11AX_ENABLED) != 0U;
	decoded.mimo_disabled = (decoded.standard_flags &
				 INTEL_WIFI_PROTOCOL_NVM_MIMO_DISABLED) != 0U;

	/*
	 * Refuses a module without 2.4 GHz or without transmit and receive
	 * chains.
	 */
	if (!decoded.band_24_enabled || tx_chains == 0U || rx_chains == 0U)
		return INTEL_WIFI_PROTOCOL_MISSING;

	/* Refuses chain masks wider than a byte. */
	if (tx_chains > UINT8_MAX || rx_chains > UINT8_MAX)
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;

	/* Refuses more channels than the answer can hold. */
	if (decoded.channel_total > INTEL_WIFI_PROTOCOL_NVM_CHANNEL_LIMIT)
		return INTEL_WIFI_PROTOCOL_OVERSIZED;

	/* Keeps the chain masks. */
	decoded.tx_chain_mask = (uint8_t)tx_chains;
	decoded.rx_chain_mask = (uint8_t)rx_chains;

	/* Decodes the flag words of the 2.4 GHz channels, at most 14. */
	channel_count = decoded.channel_total;
	if (channel_count > INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT)
		channel_count = INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT;
	decoded.channel_24ghz_count = channel_count;
	for (index = 0; index < channel_count; index++) {
		channel_24 = &decoded.channel_24ghz[index];

		/*
		 * Decodes one channel of the 2.4 GHz band; channel n is entry n
		 * - 1.
		 */
		channel_24->number = (uint8_t)(index + 1U);
		channel_24->flags = iwifi_protocol_get_le32(
			bytes + 28U + index * sizeof(uint32_t));

		/* A usable channel exists on this module. */
		channel_24->valid = 0;
		if ((channel_24->flags & INTEL_WIFI_PROTOCOL_CHANNEL_FLAG_USABLE) != 0U)
			channel_24->valid = 1;

		/*
		 * A usable channel that allows transmitting can be scanned
		 * actively.
		 */
		channel_24->active = 0;
		if (channel_24->valid &&
		    (channel_24->flags &
		     INTEL_WIFI_PROTOCOL_CHANNEL_FLAG_MAY_TRANSMIT) != 0U) {
			channel_24->active = 1;
		}

		/* Counts the usable channels. */
		if (channel_24->valid)
			decoded.valid_24ghz_count++;
	}

	/*
	 * Decodes the flag words of the 5 GHz channels, which follow the 14 of
	 * 2.4 GHz.
	 */
	channel_offset = INTEL_WIFI_PROTOCOL_24GHZ_CHANNEL_LIMIT;
	if (decoded.channel_total > channel_offset) {
		/*
		 * The channels past the 2.4 GHz ones belong to 5 GHz and
		 * beyond.
		 */
		channel_count = decoded.channel_total - channel_offset;
	} else {
		/* The answer lists no channel beyond 2.4 GHz. */
		channel_count = 0U;
	}

	/* Decodes at most the 37 channels of 5 GHz; 6 GHz is not decoded. */
	if (channel_count > INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT)
		channel_count = INTEL_WIFI_PROTOCOL_5GHZ_CHANNEL_LIMIT;
	decoded.channel_5ghz_count = channel_count;
	for (index = 0U; index < channel_count; index++) {
		channel_5 = &decoded.channel_5ghz[index];

		/* Decodes one channel of the 5 GHz band. */
		channel_5->number = channel_5ghz[index];
		channel_5->flags = iwifi_protocol_get_le32(
			bytes + 28U +
			(channel_offset + index) * sizeof(uint32_t));

		/*
		 * A usable channel exists on this module, and only while 5 GHz
		 * is enabled.
		 */
		channel_5->valid = 0;
		if (decoded.band_52_enabled &&
		    (channel_5->flags &
		     INTEL_WIFI_PROTOCOL_CHANNEL_FLAG_USABLE) != 0U) {
			channel_5->valid = 1;
		}

		/*
		 * A usable channel that allows transmitting can be scanned
		 * actively.
		 */
		channel_5->active = 0;
		if (channel_5->valid &&
		    (channel_5->flags &
		     INTEL_WIFI_PROTOCOL_CHANNEL_FLAG_MAY_TRANSMIT) != 0U) {
			channel_5->active = 1;
		}

		/* Counts the usable channels. */
		if (channel_5->valid)
			decoded.valid_5ghz_count++;
	}

	/*
	 * With LAR enabled, MCC is authoritative for regulatory validity.  NVM
	 * still supplies the hardware channel table, but its VALID bit is not a
	 * prerequisite for using a channel accepted by MCC.
	 */
	if (decoded.valid_24ghz_count == 0U && !decoded.firmware_regulatory)
		return INTEL_WIFI_PROTOCOL_MISSING;

	/* Succeeded: publishes the decoded answer. */
	*nvm = decoded;
	return INTEL_WIFI_PROTOCOL_OK;
}

/* Reads entry index of a command version table. */
static void
iwifi_protocol_version_at(
	const struct intel_wifi_protocol_command_table *table,
	size_t index,
	struct intel_wifi_protocol_command_version *version)
{
	const uint8_t *entry;

	/*
	 * Each entry is opcode, family, command version and notification
	 * version.
	 */
	entry = table->bytes +
		index * INTEL_WIFI_PROTOCOL_COMMAND_VERSION_ENTRY_SIZE;
	version->opcode = entry[0];
	version->group = entry[1];
	version->command_version = entry[2];
	version->notification_version = entry[3];
}

/* Requires that a table lists one command with the given versions. */
static int
iwifi_protocol_required_version(
	const struct intel_wifi_protocol_command_table *table,
	const struct iwifi_required_version *required)
{
	struct intel_wifi_protocol_command_version version;
	int result;

	/* Finds the command in the table. */
	result = drv_intel_wifi_protocol_command_version_lookup(
		table, required->group, required->opcode, &version);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Refuses versions other than the required ones. */
	if (version.command_version != required->command_version ||
	    version.notification_version != required->notification_version) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Succeeded: the table lists the required versions. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Checks a command-version table against a profile's required list and the
 * absent list.
 *
 * The table must end with the all-zero mark, list every row of the required
 * list at exactly its versions, and list none of the absent commands.
 */
static int
iwifi_protocol_table_validate(
	const struct intel_wifi_protocol_command_table *table,
	const struct iwifi_required_version *required,
	size_t required_count)
{
	struct intel_wifi_protocol_command_version sentinel;
	struct intel_wifi_protocol_command_version listed;
	size_t index;
	int result;

	/* Refuses a missing table and a count the lookup cannot take. */
	if (table == NULL || table->bytes == NULL || table->count == 0U ||
	    table->count > INTEL_WIFI_PROTOCOL_COMMAND_COUNT_MAX) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/* Reads the last entry, which must be the all-zero end mark. */
	iwifi_protocol_version_at(table, table->count - 1U, &sentinel);
	if (sentinel.opcode != 0U ||
	    sentinel.group != 0U ||
	    sentinel.command_version != 0U ||
	    sentinel.notification_version != 0U) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Requires every version of the profile's list. */
	for (index = 0U; index < required_count; index++) {
		/* Refuses the table at the first version that differs. */
		result = iwifi_protocol_required_version(table,
							 &required[index]);
		if (result != INTEL_WIFI_PROTOCOL_OK)
			return result;
	}

	/* Requires that the commands of the absent list are not listed. */
	for (index = 0U; index < sizeof(iwifi_profile_absent) /
					 sizeof(iwifi_profile_absent[0]);
	     index++) {
		/* A command listed, even twice, refuses the table. */
		result = drv_intel_wifi_protocol_command_version_lookup(
			table, iwifi_profile_absent[index].group,
			iwifi_profile_absent[index].opcode, &listed);
		if (result != INTEL_WIFI_PROTOCOL_MISSING)
			return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Succeeded: the table lists the profile's versions. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Decodes an ALIVE notification of one of the two layouts: the 144-byte
 * layout of versions 6 and 7, or the 152-byte layout of version 8, whose last
 * eight bytes are the platform id.  A caller that takes an all-zero board
 * signature passes sku_required 0.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/alive.h (struct iwl_alive_ntf_v7
 * and struct iwl_alive_ntf).
 */
static int
iwifi_protocol_alive_decode_layout(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	uint8_t version,
	size_t size,
	int sku_required,
	struct intel_wifi_protocol_alive *alive)
{
	struct intel_wifi_protocol_alive decoded;
	const uint8_t *bytes;
	int result;

	/* Refuses a missing output. */
	if (alive == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Checks the notification's identity and exact size. */
	result = iwifi_protocol_message_validate(
		message, INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
		INTEL_WIFI_PROTOCOL_ALIVE_OPCODE, version, generation, size,
		size);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return result;

	/* Decodes every field of the notification. */
	bytes = message->payload;
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.status = iwifi_protocol_get_le16(bytes);
	decoded.flags = iwifi_protocol_get_le16(bytes + 2U);
	iwifi_protocol_lmac_decode(bytes + 4U, &decoded.lmac[0]);
	iwifi_protocol_lmac_decode(bytes + 52U, &decoded.lmac[1]);
	decoded.umac.major = iwifi_protocol_get_le32(bytes + 100U);
	decoded.umac.minor = iwifi_protocol_get_le32(bytes + 104U);
	decoded.umac.upper_error_log_address = iwifi_protocol_get_le32(bytes + 108U);
	decoded.umac.trace_buffer_address = iwifi_protocol_get_le32(bytes + 112U);
	decoded.sku[0] = iwifi_protocol_get_le32(bytes + 116U);
	decoded.sku[1] = iwifi_protocol_get_le32(bytes + 120U);
	decoded.sku[2] = iwifi_protocol_get_le32(bytes + 124U);
	decoded.restore_region_base = iwifi_protocol_get_le64(bytes + 128U);
	decoded.restore_region_size = iwifi_protocol_get_le32(bytes + 136U);
	decoded.restore_region_enabled = iwifi_protocol_get_le32(bytes + 140U);

	/* Reads the platform id that follows the 144 bytes of the older layout. */
	if (size == INTEL_WIFI_PROTOCOL_ALIVE_V8_SIZE)
		decoded.platform_id = iwifi_protocol_get_le64(bytes + 144U);

	/* Refuses a firmware that reports an error status. */
	if (decoded.status != INTEL_WIFI_PROTOCOL_ALIVE_HEALTHY)
		return INTEL_WIFI_PROTOCOL_FAILED;

	/*
	 * Refuses a notification without a board signature, unless the caller
	 * takes one.
	 */
	if (sku_required &&
	    (decoded.sku[0] | decoded.sku[1] | decoded.sku[2]) == 0U) {
		return INTEL_WIFI_PROTOCOL_MISSING;
	}

	/*
	 * Refuses a firmware that asks for a restore region: the driver has
	 * none.
	 */
	if (decoded.restore_region_enabled != 0U) {
		/*
		 * A restore region must be inside the address space even to be
		 * refused as unsupported.
		 */
		if (decoded.restore_region_base == 0U ||
		    decoded.restore_region_size == 0U ||
		    UINT64_MAX - decoded.restore_region_base <
			    decoded.restore_region_size) {
			return INTEL_WIFI_PROTOCOL_INVALID;
		}

		/* Refuses the restore region the driver cannot provide. */
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Refuses a restore region that is described but not enabled. */
	if (decoded.restore_region_base != 0U ||
	    decoded.restore_region_size != 0U) {
		return INTEL_WIFI_PROTOCOL_INVALID;
	}

	/* Succeeded: publishes the decoded notification. */
	*alive = decoded;
	return INTEL_WIFI_PROTOCOL_OK;
}

/* Checks the identity, epoch, failure bit and length of a firmware message. */
static int
iwifi_protocol_message_validate(
	const struct intel_wifi_protocol_message *message,
	uint8_t group,
	uint8_t opcode,
	uint8_t version,
	uint32_t generation,
	size_t minimum_payload_length,
	size_t maximum_payload_length)
{
	/* Refuses a missing message. */
	if (message == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses impossible length bounds. */
	if (minimum_payload_length > maximum_payload_length)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a missing payload of nonzero length. */
	if (message->payload_length != 0U && message->payload == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != generation)
		return INTEL_WIFI_PROTOCOL_STALE;

	/* Refuses a message of another command or layout version. */
	if (message->group != group || message->opcode != opcode ||
	    message->version != version) {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Reports a command the firmware failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_PROTOCOL_FAILED;

	/* Refuses a payload shorter than the layout. */
	if (message->payload_length < minimum_payload_length)
		return INTEL_WIFI_PROTOCOL_TRUNCATED;

	/* Refuses a payload longer than the layout. */
	if (message->payload_length > maximum_payload_length)
		return INTEL_WIFI_PROTOCOL_OVERSIZED;

	/* Succeeded: the message is the expected one. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/* Reads a 16-bit little-endian value. */
static uint16_t
iwifi_protocol_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Decodes the record of one lower MAC in the ALIVE notification. */
static void
iwifi_protocol_lmac_decode(
	const uint8_t *bytes,
	struct intel_wifi_protocol_lmac_alive *lmac)
{
	lmac->major = iwifi_protocol_get_le32(bytes);
	lmac->minor = iwifi_protocol_get_le32(bytes + 4U);
	lmac->version_subtype = bytes[8];
	lmac->version_type = bytes[9];
	lmac->mac = bytes[10];
	lmac->option = bytes[11];
	lmac->timestamp = iwifi_protocol_get_le32(bytes + 12U);
	lmac->error_log_address = iwifi_protocol_get_le32(bytes + 16U);
	lmac->event_log_address = iwifi_protocol_get_le32(bytes + 20U);
	lmac->cpu_state_address = iwifi_protocol_get_le32(bytes + 24U);
	lmac->trace_setup_address = iwifi_protocol_get_le32(bytes + 28U);
	lmac->alive_counter_address = iwifi_protocol_get_le32(bytes + 32U);
	lmac->scheduler_sram_base = iwifi_protocol_get_le32(bytes + 36U);
	lmac->relay_buffer_address = iwifi_protocol_get_le32(bytes + 40U);
	lmac->relay_buffer_size = iwifi_protocol_get_le32(bytes + 44U);
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_protocol_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a 64-bit little-endian value. */
static uint64_t
iwifi_protocol_get_le64(
	const uint8_t *bytes)
{
	uint64_t value = 0;
	unsigned int index;

	/* Assembles the value from its eight bytes, least significant first. */
	for (index = 0; index < 8U; index++)
		value |= (uint64_t)bytes[index] << (index * 8U);

	/* Reports the value. */
	return value;
}
