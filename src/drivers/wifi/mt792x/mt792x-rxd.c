/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x receive descriptor parser.
 *
 * Declared in mt792x-rxd.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-rxd.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_rxd_parse(
	enum mt792x_gen gen,
	const uint8_t *packet,
	size_t length,
	struct mt792x_rxd_info *info)
{
	(void)gen;
	(void)packet;
	(void)length;
	(void)info;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_rxd_deliverable(
	const struct mt792x_rxd_info *info)
{
	(void)info;

	return ENOSYS;
}
