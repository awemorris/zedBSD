/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x data paths.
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
drv_mt792x_txrx_send(
	struct mt792x_controller *controller,
	const uint8_t *frame,
	size_t length,
	const struct mt792x_token_owner *owner,
	int protect,
	int fixed_rate)
{
	(void)controller;
	(void)frame;
	(void)length;
	(void)owner;
	(void)protect;
	(void)fixed_rate;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
unsigned
drv_mt792x_txrx_poll(
	struct mt792x_controller *controller,
	unsigned budget)
{
	(void)controller;
	(void)budget;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
unsigned
drv_mt792x_txrx_report_flush(
	struct mt792x_controller *controller)
{
	(void)controller;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_txrx_watchdog(
	struct mt792x_controller *controller,
	uint64_t now_ticks)
{
	(void)controller;
	(void)now_ticks;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_txrx_forget(
	struct mt792x_controller *controller)
{
	(void)controller;
}
