/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware files in kernel memory.
 *
 * Declared in mt792x-hw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-hw.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_fwimage_load(
	const struct mt792x_firmware_file *file,
	struct mt792x_fwimage *image)
{
	(void)file;
	(void)image;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_fwimage_release(
	struct mt792x_fwimage *image)
{
	(void)image;
}
