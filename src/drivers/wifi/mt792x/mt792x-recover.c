/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x fatal path.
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
 * It does nothing.
 */
void
drv_mt792x_recover_latch(
	struct mt792x_controller *controller,
	enum mt792x_fatal cause,
	int detail)
{
	(void)controller;
	(void)cause;
	(void)detail;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_recover_run(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_device_stop(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}
