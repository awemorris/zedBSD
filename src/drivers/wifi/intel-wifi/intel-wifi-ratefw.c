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
 * ends allow it, and LDPC and STBC where both ends support them.  Until the
 * link is authorized the width stays 20 MHz; the driver sends the
 * configuration again with the link's width once it is.  A-MSDU is never
 * offered (the maximum MPDU length stays 0).
 *
 * For VHT and HE the MCS set of a stream is every MCS up to the highest the
 * link's map allows; for HT it is the bitmap of the link's MCS set.
 *
 * The notification carries the rate as a word of the newer format; the
 * decoder turns it into the common rate description, which the driver logs.
 */

#include "intel-wifi-ratefw.h"
#include <kern/kcrt.h>

#include <stdint.h>

/* Marks a parameter the body does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Checks that an image speaks the firmware rate control this module
 * encodes.
 *
 * Reports UNSUPPORTED when the image leaves rate control to the host or
 * lists another layout of the command or the notification.
 */
int
drv_intel_wifi_ratefw_validate(
	const struct intel_wifi_fw_api *api)
{
	UNUSED_PARAMETER(api);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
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
	UNUSED_PARAMETER(station);
	UNUSED_PARAMETER(legacy_rates);
	UNUSED_PARAMETER(chains);
	UNUSED_PARAMETER(config);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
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
	UNUSED_PARAMETER(link);
	UNUSED_PARAMETER(station);
	UNUSED_PARAMETER(chains);
	UNUSED_PARAMETER(authorized);
	UNUSED_PARAMETER(config);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
}

/*
 * Encodes a configuration into a command payload.
 *
 * Reports TRUNCATED when capacity is below INTEL_WIFI_RATEFW_CONFIG_SIZE and
 * INVALID for a code out of range.
 */
int
drv_intel_wifi_ratefw_config_encode(
	const struct intel_wifi_ratefw_config *config,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	UNUSED_PARAMETER(config);
	UNUSED_PARAMETER(payload);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(length);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
}

/*
 * Decodes a rate-change notification.
 *
 * Reports INVALID for a message of another group or opcode and TRUNCATED
 * for a payload shorter than INTEL_WIFI_RATEFW_NOTICE_SIZE.  A rate word the
 * decoder does not know leaves rate_valid clear rather than failing.
 */
int
drv_intel_wifi_ratefw_notice_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_ratefw_notice *notice)
{
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(notice);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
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
	UNUSED_PARAMETER(word);
	UNUSED_PARAMETER(rate);

	/* Not written yet: refuses the request. */
	return INTEL_WIFI_RATEFW_UNSUPPORTED;
}
