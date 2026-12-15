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
 * The mutex that guards the process-wide table of critical names.
 *
 * Statically initialized, so it is usable before any setup and a fork()
 * handler can take it whether or not a critical construct has ever run.
 * The fork() prepare handler takes it right after the pool's list mutex;
 * the child initializes it again.
 */
static pthread_mutex_t crit_table_mutex = PTHREAD_MUTEX_INITIALIZER;

/*
 * The mutex that makes an atomic construct atomic when the target has no
 * lock-free instruction for its type.
 *
 * Statically initialized for the same reason as the table's mutex.  The
 * fork() prepare handler takes it last; the child initializes it again.
 */
static pthread_mutex_t atomic_mutex = PTHREAD_MUTEX_INITIALIZER;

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
	int error;

	/* Takes the table's mutex first, so no thread is changing the table while the process is copied. */
	error = pthread_mutex_lock(&crit_table_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of the critical table failed: %d", error);

	/* Takes the atomic lock second, so no thread is inside a lock-based atomic while the process is copied. */
	error = pthread_mutex_lock(&atomic_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of the atomic lock failed: %d", error);
}

/*
 * Releases this module's process-wide locks in the parent after fork().
 */
void
zomp_sync_fork_parent(void)
{
	int error;

	/* Releases the atomic lock first, the reverse of the order they were taken in. */
	error = pthread_mutex_unlock(&atomic_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of the atomic lock failed: %d", error);

	/* Releases the table's mutex last. */
	error = pthread_mutex_unlock(&crit_table_mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of the critical table failed: %d", error);
}

/*
 * Makes this module's process-wide locks usable in the child after fork().
 */
void
zomp_sync_fork_child(void)
{
	int error;

	/*
	 * Makes the table's mutex usable again.  The copy of the process
	 * holds it locked by the parent's forking thread; initializing it
	 * only writes its fields and reads no thread-local storage, which
	 * the child must not touch here.
	 */
	error = pthread_mutex_init(&crit_table_mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of the critical table failed: %d", error);

	/* Makes the atomic lock usable again, the same way. */
	error = pthread_mutex_init(&atomic_mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of the atomic lock failed: %d", error);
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
