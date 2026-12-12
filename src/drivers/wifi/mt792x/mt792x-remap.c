/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x register address translation.
 *
 * Declared in mt792x-remap.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-remap.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_remap_translate(
	const struct mt792x_remap_layout *layout,
	uint32_t address,
	struct mt792x_remap_result *result)
{
	(void)layout;
	(void)address;
	(void)result;

	return ENOSYS;
}
