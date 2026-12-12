/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x WLAN radio methods.
 *
 * Declared in mt792x-hw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-hw.h"

/*
 * The radio methods given to the WLAN layer.
 *
 * Every method is empty until the radio is written, so the table carries no
 * behavior yet.
 */
const struct wlan_radio_ops drv_mt792x_radio_ops = { 0 };

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_event(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	(void)controller;
	(void)event;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_async_done(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_async *slot,
	int error,
	int32_t status)
{
	(void)controller;
	(void)slot;
	(void)error;
	(void)status;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_tid_drained(
	struct mt792x_controller *controller,
	uint8_t tid)
{
	(void)controller;
	(void)tid;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_forget(
	struct mt792x_controller *controller)
{
	(void)controller;
}
