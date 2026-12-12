/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x register access.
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
drv_mt792x_mmio_init(
	struct mt792x_mmio *mmio,
	volatile void *base,
	size_t size,
	const struct mt792x_remap_layout *layout)
{
	(void)mmio;
	(void)base;
	(void)size;
	(void)layout;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
uint32_t
drv_mt792x_mmio_read32(
	struct mt792x_mmio *mmio,
	uint32_t address)
{
	(void)mmio;
	(void)address;

	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mmio_write32(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t value)
{
	(void)mmio;
	(void)address;
	(void)value;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_mmio_rmw32(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t clear,
	uint32_t set)
{
	(void)mmio;
	(void)address;
	(void)clear;
	(void)set;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_mmio_poll(
	struct mt792x_mmio *mmio,
	uint32_t address,
	uint32_t mask,
	uint32_t value,
	uint32_t timeout_us)
{
	(void)mmio;
	(void)address;
	(void)mask;
	(void)value;
	(void)timeout_us;

	return ENOSYS;
}
