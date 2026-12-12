/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x regulatory tables.
 *
 * Declared in mt792x-regd.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-regd.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_regd_world(
	const struct mt792x_regd_channel **table,
	size_t *count)
{
	(void)table;
	(void)count;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_regd_scan_profile(
	unsigned options,
	struct wlan_scan_profile *profile)
{
	(void)options;
	(void)profile;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_regd_domain(
	unsigned options,
	struct mt792x_domain *domain)
{
	(void)options;
	(void)domain;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns NULL.
 */
const struct mt792x_regd_channel *
drv_mt792x_regd_lookup(
	uint8_t band,
	uint8_t channel)
{
	(void)band;
	(void)channel;

	return NULL;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_regd_link_width(
	unsigned options,
	uint8_t band,
	uint8_t primary,
	uint8_t center,
	uint8_t width_code,
	uint8_t radio_max_width_code,
	uint8_t *out_width_code,
	uint8_t *out_center)
{
	(void)options;
	(void)band;
	(void)primary;
	(void)center;
	(void)width_code;
	(void)radio_max_width_code;
	(void)out_width_code;
	(void)out_center;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_regd_power(
	unsigned options,
	uint8_t band,
	struct mt792x_power_limits *limits)
{
	(void)options;
	(void)band;
	(void)limits;

	return ENOSYS;
}
