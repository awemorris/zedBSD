/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Register access of one GT (see mmio.h).
 */

#include "mmio.h"
#include <kern/clock.h>
#include <kern/device-io.h>

#include <uapi/errno.h>
#include <stdbool.h>

/* How long one sleep between the reads of a sleeping wait lasts, in microseconds. */
#define XE_MMIO_WAIT_NAP_MIN_US		10U
#define XE_MMIO_WAIT_NAP_MAX_US		20U

static uint64_t xe_mmio_elapsed_us(uint64_t start, uint64_t frequency);

/*
 * Makes a GT's view of the register block.
 */
void
drv_xe_mmio_init(
	struct xe_mmio *mmio,
	volatile uint8_t *base,
	size_t size,
	uint32_t window_base,
	uint32_t window_length)
{
	/* Borrows the device's mapping and records the GT's window. */
	mmio->base = base;
	mmio->size = size;
	mmio->window_base = window_base;
	mmio->window_length = window_length;
}

/*
 * Reads a 32-bit register of the GT.
 */
uint32_t
drv_xe_mmio_read32(
	const struct xe_mmio *mmio,
	uint32_t offset)
{
	uint32_t block_offset;
	uint32_t value;

	/* A register outside the mapped block reads as an absent device's. */
	block_offset = drv_xe_mmio_offset(mmio, offset);
	if (mmio->base == NULL || (size_t)block_offset + sizeof(uint32_t) > mmio->size)
		return 0xffffffffU;

	/* Reads the register. */
	value = kern_mmio_read32(mmio->base + block_offset);

	/* Succeeded: the register's value. */
	return value;
}

/*
 * Writes a 32-bit register of the GT.
 */
void
drv_xe_mmio_write32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t value)
{
	uint32_t block_offset;

	/* A register outside the mapped block is not written. */
	block_offset = drv_xe_mmio_offset(mmio, offset);
	if (mmio->base == NULL || (size_t)block_offset + sizeof(uint32_t) > mmio->size)
		return;

	/* Writes the register. */
	kern_mmio_write32(mmio->base + block_offset, value);
}

/*
 * Waits until the register's masked value equals the expected value.
 */
int
drv_xe_mmio_wait32(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t mask,
	uint32_t expected,
	unsigned timeout_us,
	int may_sleep,
	uint32_t *last)
{
	uint64_t start;
	uint64_t frequency;
	uint64_t elapsed;
	uint64_t polls;
	uint32_t value;
	bool timed;

	/*
	 * Measures the wait off the monotonic counter.  Without one the wait
	 * counts its reads (busy) or its naps (sleeping) instead, which can
	 * only last longer than asked.
	 */
	timed = kern_rtc_read_counter(&start, &frequency);
	if (frequency == 0U)
		timed = false;

	/* Reads until the value comes or the time is over. */
	polls = 0U;
	for (;;) {
		/* The value has come. */
		value = drv_xe_mmio_read32(mmio, offset);
		if ((value & mask) == expected)
			break;

		/* Measures the wait so far: by the counter, by the naps, or by the reads. */
		if (timed) {
			elapsed = xe_mmio_elapsed_us(start, frequency);
		} else if (may_sleep) {
			elapsed = polls * XE_MMIO_WAIT_NAP_MIN_US;
		} else {
			elapsed = polls;
		}

		/* Stops once the wait has lasted its time. */
		if (elapsed >= timeout_us) {
			if (last != NULL)
				*last = value;
			return ETIMEDOUT;
		}

		/* Yields the processor between reads when the caller may sleep. */
		if (may_sleep)
			kern_usleep_range(XE_MMIO_WAIT_NAP_MIN_US, XE_MMIO_WAIT_NAP_MAX_US);
		polls++;
	}

	/* Reports the value that ended the wait. */
	if (last != NULL)
		*last = value;

	/* Succeeded: the register shows the expected value. */
	return 0;
}

/* Reports how many microseconds have passed since a sample of the monotonic counter. */
static uint64_t
xe_mmio_elapsed_us(
	uint64_t start,
	uint64_t frequency)
{
	uint64_t now;
	uint64_t now_frequency;
	bool available;

	/* A counter that went away or changed its rate ends the wait. */
	available = kern_rtc_read_counter(&now, &now_frequency);
	if (!available || now_frequency != frequency || now < start)
		return UINT64_MAX;

	/* Converts the ticks that passed to microseconds; a wait lasts far less than the product can overflow. */
	return (now - start) * 1000000U / frequency;
}
