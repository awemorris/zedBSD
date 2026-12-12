/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x ring bookkeeping and descriptor codecs.
 *
 * Declared in mt792x-ring.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-ring.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_tx_ring_init(
	struct mt792x_tx_ring_state *ring,
	uint16_t count)
{
	(void)ring;
	(void)count;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint16_t
drv_mt792x_tx_ring_space(
	const struct mt792x_tx_ring_state *ring)
{
	(void)ring;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint16_t
drv_mt792x_tx_ring_used(
	const struct mt792x_tx_ring_state *ring)
{
	(void)ring;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_tx_ring_reserve(
	struct mt792x_tx_ring_state *ring,
	uint16_t *slot)
{
	(void)ring;
	(void)slot;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_tx_ring_reclaim_to(
	struct mt792x_tx_ring_state *ring,
	uint16_t dma_index,
	uint16_t *first,
	uint16_t *reclaimed_count)
{
	(void)ring;
	(void)dma_index;
	(void)first;
	(void)reclaimed_count;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_rx_ring_init(
	struct mt792x_rx_ring_state *ring,
	uint16_t count)
{
	(void)ring;
	(void)count;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint16_t
drv_mt792x_rx_ring_cpu_index(
	const struct mt792x_rx_ring_state *ring)
{
	(void)ring;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_rx_ring_advance(
	struct mt792x_rx_ring_state *ring)
{
	(void)ring;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_desc_tx_encode(
	uint8_t desc[MT792X_DESC_SIZE],
	uint32_t address,
	uint16_t length)
{
	(void)desc;
	(void)address;
	(void)length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_desc_tx_done(
	const uint8_t desc[MT792X_DESC_SIZE])
{
	(void)desc;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_desc_rx_arm(
	uint8_t desc[MT792X_DESC_SIZE],
	uint32_t address,
	uint16_t buffer_length)
{
	(void)desc;
	(void)address;
	(void)buffer_length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_desc_rx_decode(
	const uint8_t desc[MT792X_DESC_SIZE],
	uint16_t buffer_length,
	struct mt792x_rx_desc_info *info)
{
	(void)desc;
	(void)buffer_length;
	(void)info;

	return ENOSYS;
}
