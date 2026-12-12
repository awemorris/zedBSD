/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x transmit descriptor builders and the transmit-free parser.
 *
 * Declared in mt792x-txd.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-txd.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_txd_build(
	enum mt792x_gen gen,
	const struct mt792x_txd_request *request,
	uint8_t txd[MT792X_TXD_SIZE])
{
	(void)gen;
	(void)request;
	(void)txd;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_txp_build(
	enum mt792x_gen gen,
	uint16_t token,
	uint32_t address,
	uint16_t length,
	uint8_t txp[MT792X_TXP_SIZE])
{
	(void)gen;
	(void)token;
	(void)address;
	(void)length;
	(void)txp;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_txfree_begin(
	enum mt792x_gen gen,
	const uint8_t *frame,
	size_t length,
	struct mt792x_txfree_cursor *cursor)
{
	(void)gen;
	(void)frame;
	(void)length;
	(void)cursor;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_txfree_next(
	struct mt792x_txfree_cursor *cursor,
	struct mt792x_txfree_entry *entry)
{
	(void)cursor;
	(void)entry;

	return ENOSYS;
}
