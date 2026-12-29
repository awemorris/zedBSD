/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Persistent peer identifier for Display Sink, stored as 32 lowercase
 * hexadecimal digits in the desktop settings key dispsink.device_id.
 */

#include "userland/desktop/dispsink/identity.h"

#include <keiland/keiland.h>

#include <crypto/rand.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Desktop settings application name and key holding the persistent peer identifier. */
#define DISPSINK_SETTINGS_APP		"dispsink"
#define DISPSINK_SETTINGS_DEVICE_ID	"dispsink.device_id"

/* Exact character count of the hexadecimal device identifier without its NUL. */
#define DISPSINK_DEVICE_ID_HEX_LEN	(NETDISP_DEVICE_ID_LEN * 2U)

static int identity_hex_nibble(char c);
static int identity_parse_hex(const char *hex, uint8_t out[NETDISP_DEVICE_ID_LEN]);
static void identity_format_hex(const uint8_t id[NETDISP_DEVICE_ID_LEN], char out[DISPSINK_DEVICE_ID_HEX_LEN + 1U]);

/*
 * Loads the persistent 16-byte peer identifier from desktop settings, or
 * generates and saves a fresh one when absent or malformed.
 *
 * When desktop settings cannot be opened or written (for example when no home
 * directory is available or the configuration directory is read-only), the
 * newly generated identifier is still returned for the current run.
 */
int
dispsink_identity(
	uint8_t id[NETDISP_DEVICE_ID_LEN])
{
	struct kl_settings *settings;
	char stored[KL_SETTINGS_VALUE_MAX];
	char encoded[DISPSINK_DEVICE_ID_HEX_LEN + 1U];
	uint8_t parsed[NETDISP_DEVICE_ID_LEN];
	uint8_t fresh[NETDISP_DEVICE_ID_LEN];
	int random_ok;
	int decode_rc;
	int error;

	/* Refuses a missing output buffer. */
	if (id == NULL)
		return EINVAL;

	/* Opens the application's own settings without requiring a display. */
	settings = kl_settings_open(NULL, DISPSINK_SETTINGS_APP);
	if (settings != NULL) {
		/* Uses the stored identifier when it is present and validly formatted. */
		error = kl_settings_get(settings,
					DISPSINK_SETTINGS_DEVICE_ID,
					stored,
					sizeof(stored),
					NULL);
		if (error == 0) {
			decode_rc = identity_parse_hex(stored, parsed);
			if (decode_rc == 0) {
				memcpy(id, parsed, NETDISP_DEVICE_ID_LEN);
				kl_settings_close(settings);

				/* Succeeded: reused the stored peer identifier. */
				return 0;
			}
		}
	}

	/* Generates a fresh cryptographic random peer identifier. */
	random_ok = RAND_bytes(fresh, (int)NETDISP_DEVICE_ID_LEN);
	if (random_ok != 1) {
		if (settings != NULL)
			kl_settings_close(settings);

		return EIO;
	}

	/* Formats the new identifier and saves it when desktop settings are writable. */
	if (settings != NULL) {
		identity_format_hex(fresh, encoded);
		(void)kl_settings_set(settings,
				      DISPSINK_SETTINGS_DEVICE_ID,
				      encoded,
				      NULL);
		kl_settings_close(settings);
	}

	/* Publishes the newly generated identifier to the caller. */
	memcpy(id, fresh, NETDISP_DEVICE_ID_LEN);

	/* Succeeded: returns the generated peer identifier. */
	return 0;
}

/* Converts one hexadecimal digit character to its nibble value, or -1 if invalid. */
static int
identity_hex_nibble(
	char c)
{
	/* Accepts decimal digits. */
	if (c >= '0' && c <= '9')
		return (int)(c - '0');

	/* Accepts lowercase hexadecimal digits. */
	if (c >= 'a' && c <= 'f')
		return 10 + (int)(c - 'a');

	/* Rejects any other character. */
	return -1;
}

/* Parses an exact 32-character lowercase hexadecimal identifier into 16 bytes. */
static int
identity_parse_hex(
	const char *hex,
	uint8_t out[NETDISP_DEVICE_ID_LEN])
{
	size_t length;
	size_t i;
	int hi;
	int lo;

	/* Refuses a missing string pointer. */
	if (hex == NULL)
		return -1;

	/* Requires an exact 32-character string. */
	length = strlen(hex);
	if (length != DISPSINK_DEVICE_ID_HEX_LEN)
		return -1;

	/* Decodes each pair of hexadecimal digits into one byte. */
	for (i = 0U; i < NETDISP_DEVICE_ID_LEN; i++) {
		/* Decodes the high and low nibbles of this byte. */
		hi = identity_hex_nibble(hex[i * 2U]);
		lo = identity_hex_nibble(hex[i * 2U + 1U]);
		if (hi < 0 || lo < 0)
			return -1;

		/* Packs both nibbles into the output byte. */
		out[i] = (uint8_t)((hi << 4) | lo);
	}

	/* Succeeded: decoded all 16 bytes. */
	return 0;
}

/* Formats a 16-byte peer identifier as 32 lowercase hexadecimal digits plus NUL. */
static void
identity_format_hex(
	const uint8_t id[NETDISP_DEVICE_ID_LEN],
	char out[DISPSINK_DEVICE_ID_HEX_LEN + 1U])
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	/* Encodes each byte as two lowercase hexadecimal digits. */
	for (i = 0U; i < NETDISP_DEVICE_ID_LEN; i++) {
		out[i * 2U] = digits[(id[i] >> 4) & 0x0FU];
		out[i * 2U + 1U] = digits[id[i] & 0x0FU];
	}

	/* Terminates the formatted string. */
	out[DISPSINK_DEVICE_ID_HEX_LEN] = '\0';
}
