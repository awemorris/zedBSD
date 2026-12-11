/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Register access of one GT.
 *
 * Both GTs of a device share one mapped register block.  The media GT's
 * registers that are relative to it sit in a window of the block: an
 * offset below the window's length moves by the window's base, and an
 * offset at or above it is an absolute register of the device (the
 * interrupt summary, the GuC doorbells, the security controller) and does
 * not move.  The primary GT has an empty window.
 */

#ifndef DRIVERS_GPU_XE_MMIO_H
#define DRIVERS_GPU_XE_MMIO_H

#include <stddef.h>
#include <stdint.h>

/*
 * One GT's view of the register block.  It borrows the device's mapping,
 * which outlives it.
 */
struct xe_mmio {
	volatile uint8_t *base;
	size_t size;
	uint32_t window_base;
	uint32_t window_length;
};

/*
 * Reports the offset in the register block of a GT register offset: moved
 * by the GT's window when the offset lies below the window's length.
 */
static __inline uint32_t
drv_xe_mmio_offset(
	const struct xe_mmio *mmio,
	uint32_t offset)
{
	/* A GT-relative offset moves into the GT's window. */
	if (offset < mmio->window_length)
		return offset + mmio->window_base;

	/* An absolute offset stays. */
	return offset;
}

/*
 * Makes a GT's view of the register block.
 */
void
drv_xe_mmio_init(
	struct xe_mmio *mmio,
	volatile uint8_t *base,
	size_t size,
	uint32_t window_base,
	uint32_t window_length);

/*
 * Reads a 32-bit register of the GT.  An offset outside the block reads
 * all ones, as a register of an absent device does.
 */
uint32_t
drv_xe_mmio_read32(
	const struct xe_mmio *mmio,
	uint32_t offset);

/*
 * Writes a 32-bit register of the GT.  An offset outside the block is
 * ignored.
 */
void
drv_xe_mmio_write32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t value);

/*
 * Waits until the register's masked value equals the expected value, for
 * at most timeout_us microseconds, sleeping between reads when may_sleep
 * is nonzero.  Stores the last value read and returns 0, or ETIMEDOUT.
 */
int
drv_xe_mmio_wait32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t mask,
	uint32_t expected,
	unsigned timeout_us,
	int may_sleep,
	uint32_t *last);

#endif
