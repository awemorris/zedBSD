/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which per-CPU record an address starts, for a fatal stop.
 *
 * A fatal stop of the HAL reads the register that names the calling CPU's
 * record before it knows that the register holds a record at all (a CPU
 * that has not run its bootstrap holds whatever the firmware left).  The
 * check below compares and divides addresses only, so it cannot itself
 * fault, and it is inline and free of the rest of the HAL so that a host
 * test can include this file.
 */

#ifndef HAL_PERCPU_INDEX_H
#define HAL_PERCPU_INDEX_H

#include <stddef.h>
#include <stdint.h>

#include "fatal-guard.h"

/*
 * Reports which of count records of size bytes laid out from base the
 * address value is the start of, or HAL_FATAL_GUARD_CPU_UNKNOWN when it is
 * the start of none of them: below base, at or past the end of the last
 * record, or inside a record.  It compares and divides addresses only and
 * reads no memory, so a fatal stop can use it on a value it does not
 * trust.  size is not 0, and count is below HAL_FATAL_GUARD_CPU_UNKNOWN.
 */
static inline unsigned
hal_percpu_index_of(
	uintptr_t base,
	unsigned count,
	size_t size,
	uintptr_t value)
{
	uintptr_t offset;
	uintptr_t index;

	/* A value below base wraps to a large offset, which the end check below rejects. */
	offset = value - base;

	/* An address inside a record is not the start of one. */
	if (offset % size != 0U)
		return HAL_FATAL_GUARD_CPU_UNKNOWN;

	/* An address at or past the end of the last record starts none. */
	index = offset / size;
	if (index >= count)
		return HAL_FATAL_GUARD_CPU_UNKNOWN;

	/* Succeeded: the record that starts at value. */
	return (unsigned)index;
}

#endif
