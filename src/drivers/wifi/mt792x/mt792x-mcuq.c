/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x MCU transport.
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
drv_mt792x_mcuq_send_wait(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline_ticks,
	uint8_t *answer,
	size_t capacity,
	size_t *answer_length,
	int32_t *status)
{
	(void)controller;
	(void)command;
	(void)payload;
	(void)length;
	(void)deadline_ticks;
	(void)answer;
	(void)capacity;
	(void)answer_length;
	(void)status;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcuq_send_async(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint8_t purpose,
	uint8_t tid)
{
	(void)controller;
	(void)command;
	(void)payload;
	(void)length;
	(void)purpose;
	(void)tid;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcuq_scatter(
	struct mt792x_controller *controller,
	const uint8_t *bytes,
	size_t length,
	uint64_t deadline_ticks)
{
	(void)controller;
	(void)bytes;
	(void)length;
	(void)deadline_ticks;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mcuq_event(
	struct mt792x_controller *controller,
	const uint8_t *packet,
	size_t length)
{
	(void)controller;
	(void)packet;
	(void)length;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mcuq_drain_events(
	struct mt792x_controller *controller)
{
	(void)controller;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcuq_expire(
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
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcuq_busy(
	const struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mcuq_halt(
	struct mt792x_controller *controller)
{
	(void)controller;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mcuq_reset(
	struct mt792x_controller *controller)
{
	(void)controller;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mcuq_start(
	struct mt792x_controller *controller)
{
	(void)controller;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcuq_wait_event(
	struct mt792x_controller *controller,
	enum mt792x_mcu_event_kind kind,
	uint8_t eid,
	uint64_t deadline_ticks,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	(void)controller;
	(void)kind;
	(void)eid;
	(void)deadline_ticks;
	(void)payload;
	(void)capacity;
	(void)length;

	return ENOSYS;
}
