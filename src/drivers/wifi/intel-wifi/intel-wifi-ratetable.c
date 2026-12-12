/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi rate table command and the older rate word.
 *
 * The table carries the station, the colour, the step where two spatial
 * streams give way to one, the antennas of each, the aggregation limits and
 * the sixteen rate words.  The older rate word encodes a legacy rate by its
 * PLCP value and an HT or VHT rate by its MCS and streams, together with the
 * width, the guard interval, the antennas and the coding.  Encoding and
 * decoding are exact inverses for every rate the 8000 and 9000 families
 * send.
 */

#include "intel-wifi-ratetable.h"
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Checks that an image speaks the rate table command this module encodes.
 *
 * Reports UNSUPPORTED when the image chose firmware rate control or lists
 * another layout.
 */
int
drv_intel_wifi_ratetable_validate(
	const struct intel_wifi_fw_api *api)
{
	UNUSED_PARAMETER(api);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATETABLE_UNSUPPORTED;
}

/*
 * Encodes one rate table into a command payload.
 *
 * Reports TRUNCATED when capacity is below INTEL_WIFI_RATETABLE_SIZE and
 * INVALID for a colour, antenna mask or limit out of range.
 */
int
drv_intel_wifi_ratetable_encode(
	const struct intel_wifi_ratetable *table,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATETABLE_UNSUPPORTED;
}

/*
 * Encodes one rate as a rate word of the older format.
 *
 * Reports INVALID for a rate the format cannot carry (HE, 160 MHz, an MCS
 * or stream count out of range, VHT MCS 9 at 20 MHz with one or two
 * streams).
 */
int
drv_intel_wifi_ratetable_rate_encode(
	const struct intel_wifi_rate *rate,
	uint32_t *word)
{
	UNUSED_PARAMETER(rate);
	UNUSED_PARAMETER(word);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATETABLE_UNSUPPORTED;
}

/*
 * Decodes a rate word of the older format.
 *
 * Reports MALFORMED for an unknown legacy PLCP value or an MCS the
 * modulation does not have.
 */
int
drv_intel_wifi_ratetable_rate_decode(
	uint32_t word,
	struct intel_wifi_rate *rate)
{
	UNUSED_PARAMETER(word);
	UNUSED_PARAMETER(rate);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATETABLE_UNSUPPORTED;
}
