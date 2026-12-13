/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit token table.
 *
 * Declared in mt792x-token.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-token.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_init(
	struct mt792x_token_table *table,
	uint16_t count)
{
	(void)table;
	(void)count;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint16_t
drv_mt792x_token_free_count(
	const struct mt792x_token_table *table)
{
	(void)table;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_alloc(
	struct mt792x_token_table *table,
	const struct mt792x_token_owner *owner,
	uint16_t *token)
{
	(void)table;
	(void)owner;
	(void)token;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_slot(
	const struct mt792x_token_table *table,
	uint16_t token,
	uint16_t *slot)
{
	(void)table;
	(void)token;
	(void)slot;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_release(
	struct mt792x_token_table *table,
	uint16_t token,
	struct mt792x_token_owner *owner)
{
	(void)table;
	(void)token;
	(void)owner;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint16_t
drv_mt792x_token_count_tid(
	const struct mt792x_token_table *table,
	uint8_t tid)
{
	(void)table;
	(void)tid;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_oldest(
	const struct mt792x_token_table *table,
	uint64_t *queued_ticks)
{
	(void)table;
	(void)queued_ticks;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_token_drain_next(
	struct mt792x_token_table *table,
	uint16_t *token,
	struct mt792x_token_owner *owner)
{
	(void)table;
	(void)token;
	(void)owner;

	return ENOSYS;
}
