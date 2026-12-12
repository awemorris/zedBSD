/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x report queue to the WLAN layer.
 *
 * Declared in mt792x-report.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-report.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_init(
	struct mt792x_report_queue *queue)
{
	(void)queue;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_tx_complete(
	struct mt792x_report_queue *queue,
	uint64_t generation,
	uint64_t cookie,
	int acknowledged,
	int error)
{
	(void)queue;
	(void)generation;
	(void)cookie;
	(void)acknowledged;
	(void)error;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_frame_reserve(
	struct mt792x_report_queue *queue,
	uint16_t *slot,
	uint8_t **buffer)
{
	(void)queue;
	(void)slot;
	(void)buffer;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_frame_commit(
	struct mt792x_report_queue *queue,
	const struct mt792x_report *report)
{
	(void)queue;
	(void)report;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_frame_cancel(
	struct mt792x_report_queue *queue,
	uint16_t slot)
{
	(void)queue;
	(void)slot;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_link_loss(
	struct mt792x_report_queue *queue,
	uint64_t generation,
	int error)
{
	(void)queue;
	(void)generation;
	(void)error;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_take(
	struct mt792x_report_queue *queue,
	struct mt792x_report *report,
	const uint8_t **frame)
{
	(void)queue;
	(void)report;
	(void)frame;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_report_release(
	struct mt792x_report_queue *queue,
	const struct mt792x_report *report)
{
	(void)queue;
	(void)report;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
unsigned
drv_mt792x_report_pending(
	const struct mt792x_report_queue *queue)
{
	(void)queue;

	return 0;
}
