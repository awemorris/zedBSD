/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lock routines of the OpenMP API: simple and nestable locks.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "omp.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_thr.h"
/*
 * Makes a simple lock, unlocked.
 */
void
omp_init_lock(
	omp_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Makes a nestable lock, unlocked.
 */
void
omp_init_nest_lock(
	omp_nest_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Makes a simple lock, unlocked, ignoring the hint.
 */
void
omp_init_lock_with_hint(
	omp_lock_t *lock,
	omp_sync_hint_t hint)
{
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(hint);

	ZOMP_STUB();
}

/*
 * Makes a nestable lock, unlocked, ignoring the hint.
 */
void
omp_init_nest_lock_with_hint(
	omp_nest_lock_t *lock,
	omp_sync_hint_t hint)
{
	UNUSED_PARAMETER(lock);
	UNUSED_PARAMETER(hint);

	ZOMP_STUB();
}

/*
 * Releases what a simple lock holds.
 */
void
omp_destroy_lock(
	omp_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Releases what a nestable lock holds.
 */
void
omp_destroy_nest_lock(
	omp_nest_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Waits for a simple lock and takes it.
 */
void
omp_set_lock(
	omp_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Takes a nestable lock, or nests once more in it when the caller owns it.
 */
void
omp_set_nest_lock(
	omp_nest_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Releases a simple lock.
 */
void
omp_unset_lock(
	omp_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Leaves one nesting level of a nestable lock, releasing it at the last.
 */
void
omp_unset_nest_lock(
	omp_nest_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Takes a simple lock if it is free and reports whether it did.
 */
int
omp_test_lock(
	omp_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}

/*
 * Takes or nests in a nestable lock if it can and reports the new nesting count.
 */
int
omp_test_nest_lock(
	omp_nest_lock_t *lock)
{
	UNUSED_PARAMETER(lock);

	ZOMP_STUB();
}
