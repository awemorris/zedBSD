/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x ring memory and the WFDMA engine.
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
drv_mt792x_dma_setup(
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
drv_mt792x_dma_enable(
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
drv_mt792x_dma_disable(
	struct mt792x_controller *controller,
	int force)
{
	(void)controller;
	(void)force;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_dma_free(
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
drv_mt792x_dma_tx_copy(
	struct mt792x_controller *controller,
	enum mt792x_ring_role role,
	const uint8_t *head,
	size_t head_length,
	const uint8_t *body,
	size_t body_length)
{
	(void)controller;
	(void)role;
	(void)head;
	(void)head_length;
	(void)body;
	(void)body_length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_dma_tx_token(
	struct mt792x_controller *controller,
	uint16_t token,
	uint16_t length)
{
	(void)controller;
	(void)token;
	(void)length;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_dma_tx_reclaim(
	struct mt792x_controller *controller,
	enum mt792x_ring_role role)
{
	(void)controller;
	(void)role;

	return ENOSYS;
}
