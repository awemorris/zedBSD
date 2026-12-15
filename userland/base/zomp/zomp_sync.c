/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Critical constructs (the process-wide table of names), the reduction
 * lock of a team, and the lock of atomics that are not lock-free.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_thr.h"

/*
 * Finds or makes the lock of a critical name.
 */
pthread_mutex_t *
zomp_crit_lookup(
	const char *name)
{
	UNUSED_PARAMETER(name);

	ZOMP_STUB();
}

/*
 * Takes this module's process-wide locks before fork().
 */
void
zomp_sync_fork_prepare(void)
{
	ZOMP_STUB();
}

/*
 * Releases this module's process-wide locks in the parent after fork().
 */
void
zomp_sync_fork_parent(void)
{
	ZOMP_STUB();
}

/*
 * Makes this module's process-wide locks usable in the child after fork().
 */
void
zomp_sync_fork_child(void)
{
	ZOMP_STUB();
}

/*
 * Enters a critical construct.
 */
void
__zomp_critical_enter(
	void **cache,
	const char *name)
{
	UNUSED_PARAMETER(cache);
	UNUSED_PARAMETER(name);

	ZOMP_STUB();
}

/*
 * Leaves a critical construct.
 */
void
__zomp_critical_exit(
	void **cache)
{
	UNUSED_PARAMETER(cache);

	ZOMP_STUB();
}

/*
 * Takes the current team's reduction lock.
 */
void
__zomp_reduce_enter(void)
{
	ZOMP_STUB();
}

/*
 * Releases the current team's reduction lock.
 */
void
__zomp_reduce_exit(void)
{
	ZOMP_STUB();
}

/*
 * Takes the process-wide lock of atomics that are not lock-free.
 */
void
__zomp_atomic_enter(void)
{
	ZOMP_STUB();
}

/*
 * Releases the process-wide lock of atomics that are not lock-free.
 */
void
__zomp_atomic_exit(void)
{
	ZOMP_STUB();
}
