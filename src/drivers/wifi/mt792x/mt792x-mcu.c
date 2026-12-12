/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x MCU message codec.
 *
 * Declared in mt792x-mcu.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-mcu.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint8_t
drv_mt792x_mcu_seq_next(
	uint8_t *counter)
{
	(void)counter;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
size_t
drv_mt792x_mcu_header_length(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command)
{
	(void)gen;
	(void)command;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcu_encode(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command,
	uint8_t seq,
	size_t payload_length,
	uint8_t *header,
	size_t capacity,
	size_t *header_length)
{
	(void)gen;
	(void)command;
	(void)seq;
	(void)payload_length;
	(void)header;
	(void)capacity;
	(void)header_length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcu_event_parse(
	enum mt792x_gen gen,
	const uint8_t *frame,
	size_t length,
	struct mt792x_mcu_event *event)
{
	(void)gen;
	(void)frame;
	(void)length;
	(void)event;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mcu_answer_read(
	enum mt792x_gen gen,
	const struct mt792x_mcu_command *command,
	uint8_t seq,
	const struct mt792x_mcu_event *event,
	int32_t *status)
{
	(void)gen;
	(void)command;
	(void)seq;
	(void)event;
	(void)status;

	return ENOSYS;
}
