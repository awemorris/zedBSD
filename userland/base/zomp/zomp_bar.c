/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The centralized sense-reversing barrier of a team, polling and then
 * blocking.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include "zomp_bar.h"
#include "zomp_icv.h"
#include "zomp_test.h"

/*
 * Initializes a barrier object once.
 */
void
zomp_barrier_init(
	struct zomp_barrier *bar)
{
	UNUSED_PARAMETER(bar);

	ZOMP_STUB();
}

/*
 * Prepares a barrier for a team of the given size.
 */
uint32_t
zomp_barrier_reset(
	struct zomp_barrier *bar,
	uint32_t size)
{
	UNUSED_PARAMETER(bar);
	UNUSED_PARAMETER(size);

	ZOMP_STUB();
}

/*
 * Waits until every thread of the team has arrived at the barrier.
 */
void
zomp_barrier_wait(
	struct zomp_barrier *bar,
	uint32_t *local_sense,
	uint32_t spin_limit)
{
	UNUSED_PARAMETER(bar);
	UNUSED_PARAMETER(local_sense);
	UNUSED_PARAMETER(spin_limit);

	ZOMP_STUB();
}
