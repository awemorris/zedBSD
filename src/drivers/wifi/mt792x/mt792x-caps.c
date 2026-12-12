/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x capability builders.
 *
 * Declared in mt792x-caps.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-caps.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_caps_radio(
	const struct mt792x_device *row,
	const struct mt792x_nic_caps *nic,
	struct wlan_radio_capabilities *out)
{
	(void)row;
	(void)nic;
	(void)out;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_caps_sta(
	const struct mt792x_nic_caps *nic,
	const struct wlan_link_capabilities *link,
	struct mt792x_sta_caps *out)
{
	(void)nic;
	(void)link;
	(void)out;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_caps_sta_legacy(
	uint8_t band,
	uint16_t legacy_rates,
	struct mt792x_sta_caps *out)
{
	(void)band;
	(void)legacy_rates;
	(void)out;

	return ENOSYS;
}
