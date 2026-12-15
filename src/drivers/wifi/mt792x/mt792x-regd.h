/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x driver's regulatory table.
 *
 * The chip's firmware does not decide which channels are allowed: the host
 * tells it (the channel domain) and picks its power rules (CLC).  zedBSD has
 * no country setting, so this module holds one table that is safe in every
 * country (the world rules) and derives from it the WLAN layer's scan
 * profile, the firmware's channel domain and the widest channel width a
 * link may use.  Pure.
 */

#ifndef KERN_DRIVERS_MT792X_REGD_H
#define KERN_DRIVERS_MT792X_REGD_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/net/wlan.h>
#include <drivers/kapi/net/wlan-link.h>

#include "mt792x-cmdscan.h"

/* The flags of one channel of the table. */
#define MT792X_REGD_DISABLED 0x01U
#define MT792X_REGD_PASSIVE 0x02U
#define MT792X_REGD_RADAR 0x04U

/* The options of the scan profile. */
#define MT792X_REGD_INCLUDE_RADAR 0x01U

/* One channel of the world table. */
struct mt792x_regd_channel {
	uint8_t band;
	uint8_t channel;
	uint16_t frequency_mhz;
	uint32_t flags;
	uint8_t max_width_code;
	int8_t max_power_half_dbm;
	uint8_t reserved[2];
};

/*
 * Returns the world table and its length through the arguments: every
 * channel of 2.4 GHz (1..14) and 5 GHz (36..177) with its flags.  The
 * values are cited in the .c file.  Returns 0; EINVAL for
 * NULL.
 */
int drv_mt792x_regd_world(const struct mt792x_regd_channel **table,
	size_t *count);

/*
 * Builds the WLAN layer's scan profile: every channel not disabled (and not
 * radar unless options has MT792X_REGD_INCLUDE_RADAR), in table order, all
 * marked WLAN_SCAN_CHANNEL_OFFLOADED_DWELL, the non-passive ones also
 * ACTIVE_ALLOWED.  Returns 0; EINVAL for NULL; ENOBUFS when more than
 * WLAN_SCAN_CHANNEL_MAX channels would be listed.
 */
int drv_mt792x_regd_scan_profile(unsigned options,
	struct wlan_scan_profile *profile);

/*
 * Builds the firmware's channel domain from the same channels, 2.4 GHz
 * first, then 5 GHz, each band in table order: alpha2 "00", each channel's
 * flag word in the firmware's encoding (disabled bit 0, no-initiate bit 1,
 * radar bit 3).  Returns 0; EINVAL for NULL; ENOBUFS when
 * more than MT792X_DOMAIN_CHANNEL_MAX channels.
 */
int drv_mt792x_regd_domain(unsigned options, struct mt792x_domain *domain);

/*
 * Finds a channel of the table.  Returns the entry or NULL.
 */
const struct mt792x_regd_channel *drv_mt792x_regd_lookup(uint8_t band,
	uint8_t channel);

/*
 * The widest width a link may use under the table.
 *
 * Starting at width_code with center, accept the width when every 20 MHz
 * sub-channel it covers (40: center +-2; 80: center -6..+6; 160: -14..+14,
 * in steps of 4) is in the table, not disabled, not radar unless options
 * has MT792X_REGD_INCLUDE_RADAR, and allows that width (max_width_code),
 * and the radio allows it (radio_max_width_code).  Otherwise halve toward the
 * block that holds primary and retry, down to 20 MHz centred on primary.
 * Returns 0 with *out_width_code and *out_center; EINVAL for NULL, an
 * unknown width, or a primary that is not usable on the band (not in the
 * table, disabled, or radar without MT792X_REGD_INCLUDE_RADAR).
 */
int drv_mt792x_regd_link_width(unsigned options, uint8_t band,
	uint8_t primary, uint8_t center, uint8_t width_code,
	uint8_t radio_max_width_code, uint8_t *out_width_code,
	uint8_t *out_center);

/*
 * Builds the transmit power limits of one band from the same channels as
 * the scan profile (options as there): each channel's max_power_half_dbm.
 * last is set to 0 (the caller sets it on the final command).  Returns 0;
 * EINVAL for NULL or an unknown band; ENOBUFS above MT792X_POWER_CHANNEL_MAX.
 */
int drv_mt792x_regd_power(unsigned options, uint8_t band,
	struct mt792x_power_limits *limits);

#endif
