/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private initialization protocol codecs.
 */

#include "intel-wifi-init.h"

static void iwifi_init_put_le32(uint8_t *bytes, uint32_t value);
static uint32_t iwifi_init_get_le32(const uint8_t *bytes);

/*
 * Encodes the stage-select command for the requested profile.
 */
int
drv_intel_wifi_init_stage_select_encode(
	enum intel_wifi_init_profile profile,
	uint8_t output[INTEL_WIFI_INIT_STAGE_SELECT_SIZE])
{
	uint32_t flags;

	/* Refuses a missing output buffer. */
	if (output == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/*
	 * Selects the flags of the profile: none for runtime, STORE_READ to
	 * stop after the NVM.
	 */
	if (profile == INTEL_WIFI_INIT_PROFILE_RUNTIME) {
		flags = 0U;
	} else if (profile == INTEL_WIFI_INIT_PROFILE_STORE_READ) {
		flags = INTEL_WIFI_INIT_STAGE_SELECT_STORE_READ;
	} else {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Writes the flags as the one word of the payload. */
	iwifi_init_put_le32(output, flags);

	/* Succeeded: the payload is ready to send. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Decodes a stage-select payload back into its profile.
 */
int
drv_intel_wifi_init_stage_select_decode(
	const uint8_t *bytes,
	size_t length,
	enum intel_wifi_init_profile *profile)
{
	enum intel_wifi_init_profile decoded;
	uint32_t flags;

	/* Refuses missing buffers. */
	if (bytes == NULL || profile == NULL)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Refuses a payload shorter than the one word. */
	if (length < INTEL_WIFI_INIT_STAGE_SELECT_SIZE)
		return INTEL_WIFI_PROTOCOL_TRUNCATED;

	/* Refuses a payload longer than the one word. */
	if (length > INTEL_WIFI_INIT_STAGE_SELECT_SIZE)
		return INTEL_WIFI_PROTOCOL_OVERSIZED;

	/*
	 * Maps the flags back to the profile; any other flag set is not one the
	 * driver sends.
	 */
	flags = iwifi_init_get_le32(bytes);
	if (flags == 0U) {
		decoded = INTEL_WIFI_INIT_PROFILE_RUNTIME;
	} else if (flags == INTEL_WIFI_INIT_STAGE_SELECT_STORE_READ) {
		decoded = INTEL_WIFI_INIT_PROFILE_STORE_READ;
	} else {
		return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
	}

	/* Reports the decoded profile. */
	*profile = decoded;

	/* Succeeded. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/*
 * Validates the init-finished notification of the current boot.
 */
int
drv_intel_wifi_init_finished_validate(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation)
{
	int error;

	/* Refuses an unset boot generation. */
	if (generation == 0U)
		return INTEL_WIFI_PROTOCOL_INVALID;

	/* Checks the notification against the current generation. */
	error = drv_intel_wifi_protocol_init_finished(message, generation);
	if (error != INTEL_WIFI_PROTOCOL_OK)
		return error;

	/* Succeeded: the notification finishes this boot's initialization. */
	return INTEL_WIFI_PROTOCOL_OK;
}

/* Stores a 32-bit value in little-endian byte order. */
static void
iwifi_init_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_init_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
