/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x 802.11 header and CCMP header helpers.
 *
 * Declared in mt792x-frame.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-frame.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_frame_header_length(
	const uint8_t *frame,
	size_t length,
	size_t *header_length)
{
	(void)frame;
	(void)length;
	(void)header_length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_frame_ccmp_strip(
	const uint8_t *frame,
	size_t length,
	uint8_t *out,
	size_t capacity,
	size_t *out_length)
{
	(void)frame;
	(void)length;
	(void)out;
	(void)capacity;
	(void)out_length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_frame_ccmp_restore(
	const uint8_t *frame,
	size_t length,
	uint64_t packet_number,
	uint8_t key_index,
	uint8_t *out,
	size_t capacity,
	size_t *out_length)
{
	(void)frame;
	(void)length;
	(void)packet_number;
	(void)key_index;
	(void)out;
	(void)capacity;
	(void)out_length;

	return ENOSYS;
}
