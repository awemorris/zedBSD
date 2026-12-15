/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lock routines of the OpenMP API: simple and nestable locks.
 */

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "omp.h"
#include "zomp_icv.h"
#include "zomp_sync.h"
#include "zomp_thr.h"

/* Forward declarations of the static functions. */
static pthread_mutex_t *mutex_make(void);
static struct zomp_nest_lock *nest_lock_make(void);

/*
 * Makes a simple lock, unlocked.
 *
 * Procedure referenced: [OMP52] 18.9.1 (omp_init_lock).
 */
void
omp_init_lock(
	omp_lock_t *lock)
{
	/* Makes the mutex the lock stands for, and the reserved word is left 0. */
	lock->_zomp[0] = mutex_make();
	lock->_zomp[1] = NULL;
}

/*
 * Makes a nestable lock, unlocked.
 *
 * Procedure referenced: [OMP52] 18.9.1 (omp_init_nest_lock).
 */
void
omp_init_nest_lock(
	omp_nest_lock_t *lock)
{
	/* Makes the object the lock stands for, and the reserved words are left 0. */
	lock->_zomp[0] = nest_lock_make();
	lock->_zomp[1] = NULL;
	lock->_zomp[2] = NULL;
	lock->_zomp[3] = NULL;
}

/*
 * Makes a simple lock, unlocked, ignoring the hint.
 *
 * Procedure referenced: [OMP52] 18.9.2 (omp_init_lock_with_hint).
 */
void
omp_init_lock_with_hint(
	omp_lock_t *lock,
	omp_sync_hint_t hint)
{
	UNUSED_PARAMETER(hint);

	/* Makes the lock the same way whatever the hint says. */
	omp_init_lock(lock);
}

/*
 * Makes a nestable lock, unlocked, ignoring the hint.
 *
 * Procedure referenced: [OMP52] 18.9.2 (omp_init_nest_lock_with_hint).
 */
void
omp_init_nest_lock_with_hint(
	omp_nest_lock_t *lock,
	omp_sync_hint_t hint)
{
	UNUSED_PARAMETER(hint);

	/* Makes the lock the same way whatever the hint says. */
	omp_init_nest_lock(lock);
}

/*
 * Releases what a simple lock holds.
 *
 * Procedure referenced: [OMP52] 18.9.3 (omp_destroy_lock).
 */
void
omp_destroy_lock(
	omp_lock_t *lock)
{
	pthread_mutex_t *mutex;
	int error;

	mutex = lock->_zomp[0];

	/* Destroys the mutex and frees it. */
	error = pthread_mutex_destroy(mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_destroy of an OpenMP lock failed: %d", error);
	free(mutex);

	/* Leaves the lock uninitialized. */
	lock->_zomp[0] = NULL;
}

/*
 * Releases what a nestable lock holds.
 *
 * Procedure referenced: [OMP52] 18.9.3 (omp_destroy_nest_lock).
 */
void
omp_destroy_nest_lock(
	omp_nest_lock_t *lock)
{
	struct zomp_nest_lock *nest;
	int error;

	nest = lock->_zomp[0];

	/* Destroys the mutex and frees the object. */
	error = pthread_mutex_destroy(&nest->mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_destroy of an OpenMP lock failed: %d", error);
	free(nest);

	/* Leaves the lock uninitialized. */
	lock->_zomp[0] = NULL;
}

/*
 * Waits for a simple lock and takes it.
 *
 * Procedure referenced: [OMP52] 18.9.4 (omp_set_lock).
 */
void
omp_set_lock(
	omp_lock_t *lock)
{
	int error;

	/* Waits until the lock is free and takes it; the acquire implies the flush. */
	error = pthread_mutex_lock(lock->_zomp[0]);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of an OpenMP lock failed: %d", error);
}

/*
 * Takes a nestable lock, or nests once more in it when the caller owns it.
 *
 * Procedure referenced: [OMP52] 18.9.4 (omp_set_nest_lock).
 */
void
omp_set_nest_lock(
	omp_nest_lock_t *lock)
{
	struct zomp_nest_lock *nest;
	struct zomp_thread *self;
	int error;

	nest = lock->_zomp[0];

	/* Reads this thread's descriptor, which names the owner, before the lock. */
	self = zomp_self_get();

	/* Nests once more when the caller owns the lock already: only the owner can see its own descriptor here. */
	if (atomic_load_explicit(&nest->owner, memory_order_relaxed) == (void *)self) {
		nest->count++;
		return;
	}

	/* Waits until the lock is free and takes it. */
	error = pthread_mutex_lock(&nest->mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of an OpenMP lock failed: %d", error);

	/* Records the caller as the owner at the first level. */
	atomic_store_explicit(&nest->owner, self, memory_order_relaxed);
	nest->count = 1;
}

/*
 * Releases a simple lock.
 *
 * Procedure referenced: [OMP52] 18.9.5 (omp_unset_lock).
 */
void
omp_unset_lock(
	omp_lock_t *lock)
{
	int error;

	/* Releases the lock; the release implies the flush. */
	error = pthread_mutex_unlock(lock->_zomp[0]);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of an OpenMP lock failed: %d", error);
}

/*
 * Leaves one nesting level of a nestable lock, releasing it at the last.
 *
 * Procedure referenced: [OMP52] 18.9.5 (omp_unset_nest_lock).
 */
void
omp_unset_nest_lock(
	omp_nest_lock_t *lock)
{
	struct zomp_nest_lock *nest;
	int error;

	nest = lock->_zomp[0];

	/* Takes one level away. */
	nest->count--;

	/* Keeps the lock while an outer level of the owner is left. */
	if (nest->count != 0)
		return;

	/* Clears the owner, then releases the mutex so another thread can take it. */
	atomic_store_explicit(&nest->owner, NULL, memory_order_relaxed);
	error = pthread_mutex_unlock(&nest->mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of an OpenMP lock failed: %d", error);
}

/*
 * Takes a simple lock if it is free and reports whether it did.
 *
 * Procedure referenced: [OMP52] 18.9.6 (omp_test_lock).
 */
int
omp_test_lock(
	omp_lock_t *lock)
{
	int error;

	/* Takes the lock without waiting. */
	error = pthread_mutex_trylock(lock->_zomp[0]);

	/* Reports that the lock was taken. */
	if (error == 0)
		return 1;

	/* Reports that another thread holds it. */
	if (error == EBUSY)
		return 0;

	zomp_fatal("pthread_mutex_trylock of an OpenMP lock failed: %d", error);
}

/*
 * Takes or nests in a nestable lock if it can and reports the new nesting count.
 *
 * Procedure referenced: [OMP52] 18.9.6 (omp_test_nest_lock).
 */
int
omp_test_nest_lock(
	omp_nest_lock_t *lock)
{
	struct zomp_nest_lock *nest;
	struct zomp_thread *self;
	int error;

	nest = lock->_zomp[0];

	/* Reads this thread's descriptor, which names the owner. */
	self = zomp_self_get();

	/* Nests once more when the caller owns the lock already, and reports the new count. */
	if (atomic_load_explicit(&nest->owner, memory_order_relaxed) == (void *)self) {
		nest->count++;
		return (int)nest->count;
	}

	/* Takes the lock without waiting. */
	error = pthread_mutex_trylock(&nest->mutex);

	/* Reports that another thread holds the lock. */
	if (error == EBUSY)
		return 0;
	if (error != 0)
		zomp_fatal("pthread_mutex_trylock of an OpenMP lock failed: %d", error);

	/* Records the caller as the owner at the first level and reports it. */
	atomic_store_explicit(&nest->owner, self, memory_order_relaxed);
	nest->count = 1;
	return 1;
}

/*
 * Allocates and initializes the mutex of a simple lock.
 */
static pthread_mutex_t *
mutex_make(void)
{
	pthread_mutex_t *mutex;
	int error;

	/* Allocates the mutex. */
	mutex = malloc(sizeof(*mutex));
	if (mutex == NULL)
		zomp_fatal("cannot allocate an OpenMP lock: out of memory");

	/* Initializes it as an ordinary mutex. */
	error = pthread_mutex_init(mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of an OpenMP lock failed: %d", error);

	return mutex;
}

/*
 * Allocates and initializes the object of a nestable lock: unlocked, no owner.
 */
static struct zomp_nest_lock *
nest_lock_make(void)
{
	struct zomp_nest_lock *nest;
	int error;

	/* Allocates the object. */
	nest = malloc(sizeof(*nest));
	if (nest == NULL)
		zomp_fatal("cannot allocate an OpenMP lock: out of memory");

	/* Makes the mutex, the owner and the count the state of an unlocked lock. */
	error = pthread_mutex_init(&nest->mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of an OpenMP lock failed: %d", error);
	atomic_init(&nest->owner, NULL);
	nest->count = 0;

	return nest;
}
