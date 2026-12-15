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

/* Forward declarations of the static functions. */
static void barrier_lock(struct zomp_barrier *bar);
static void barrier_unlock(struct zomp_barrier *bar);
static void barrier_wake(struct zomp_barrier *bar);
static void barrier_block(struct zomp_barrier *bar, uint32_t sense);

/*
 * Initializes a barrier object once.
 */
void
zomp_barrier_init(
	struct zomp_barrier *bar)
{
	int error;

	/* Makes the mutex of the blocking hand-off; the runtime cannot go on without it. */
	error = pthread_mutex_init(&bar->mutex, NULL);
	if (error != 0)
		zomp_fatal("pthread_mutex_init of a barrier failed: %d", error);

	/* Makes the condition variable the blocked threads wait on. */
	error = pthread_cond_init(&bar->cond, NULL);
	if (error != 0)
		zomp_fatal("pthread_cond_init of a barrier failed: %d", error);

	/* Starts a team of one, in sense 0, with nobody blocked. */
	bar->size = 1;
	atomic_store_explicit(&bar->remaining, 1, memory_order_relaxed);
	atomic_store_explicit(&bar->sense, 0, memory_order_relaxed);
	atomic_store_explicit(&bar->sleepers, 0, memory_order_relaxed);
}

/*
 * Prepares a barrier for a team of the given size.
 */
uint32_t
zomp_barrier_reset(
	struct zomp_barrier *bar,
	uint32_t size)
{
	uint32_t sense;

	/*
	 * Makes the next round wait for size arrivals.  No thread is inside
	 * the barrier, so relaxed stores are enough: the caller publishes
	 * them with the store that starts the members.
	 */
	bar->size = size;
	atomic_store_explicit(&bar->remaining, size, memory_order_relaxed);

	/* Reads the sense the members' own senses must start with. */
	sense = atomic_load_explicit(&bar->sense, memory_order_relaxed);

	/* Reports the sense every member starts with. */
	return sense;
}

/*
 * Waits until every thread of the team has arrived at the barrier.
 *
 * Procedure referenced: the centralized sense-reversing barrier ([MCS91]
 * Mellor-Crummey and Scott, ACM TOCS 9(1) 1991, the centralized barrier;
 * [HS08] Herlihy and Shavit, The Art of Multiprocessor Programming, 17.3);
 * the implied flush of [OMP52] 15.8.6; the order of the hand-off, [C11]
 * 7.17.3.
 */
void
zomp_barrier_wait(
	struct zomp_barrier *bar,
	uint32_t *local_sense,
	uint32_t spin_limit)
{
	uint32_t sense;
	uint32_t old_remaining;
	uint32_t seen;
	uint32_t poll;

	/* A team of one has nobody to wait for and keeps its sense. */
	if (bar->size == 1)
		return;

	/* Flips the caller's own sense: this is the sense the round ends with. */
	if (*local_sense == 0)
		sense = 1;
	else
		sense = 0;
	*local_sense = sense;
	zomp_jitter();

	/* Counts the caller off; acq_rel makes every arrival's earlier writes visible to the last one. */
	old_remaining = atomic_fetch_sub_explicit(&bar->remaining, 1, memory_order_acq_rel);
	zomp_jitter();

	/* The last arrival starts the next round and releases the others. */
	if (old_remaining == 1) {
		/* Resets the count before the sense changes: nobody arrives for the next round until it does. */
		atomic_store_explicit(&bar->remaining, bar->size, memory_order_relaxed);
		zomp_jitter();

		/* Publishes the new sense; seq_cst pairs with a blocking waiter's count of sleepers. */
		atomic_store_explicit(&bar->sense, sense, memory_order_seq_cst);
		zomp_jitter();

		/* Wakes the blocked waiters, if any announced themselves. */
		seen = atomic_load_explicit(&bar->sleepers, memory_order_seq_cst);
		if (seen != 0)
			barrier_wake(bar);

		/* Leaves: the last arrival never waits. */
		return;
	}

	/* Polls for the release a limited number of times before blocking. */
	for (poll = 0;
	     poll < spin_limit;
	     poll++) {
		seen = atomic_load_explicit(&bar->sense, memory_order_acquire);
		if (seen == sense)
			return;

		/* Gives way to other threads now and then. */
		zomp_spin_hint(poll);
		zomp_jitter();
	}

	/* Blocks until the last arrival publishes the sense and wakes the sleepers. */
	zomp_jitter();
	barrier_block(bar, sense);
}

/*
 * Takes the mutex of the blocking hand-off.
 */
static void
barrier_lock(
	struct zomp_barrier *bar)
{
	int error;

	/* Takes the mutex; a failure here means the barrier is corrupt. */
	error = pthread_mutex_lock(&bar->mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_lock of a barrier failed: %d", error);
}

/*
 * Releases the mutex of the blocking hand-off.
 */
static void
barrier_unlock(
	struct zomp_barrier *bar)
{
	int error;

	/* Releases the mutex; a failure here means the barrier is corrupt. */
	error = pthread_mutex_unlock(&bar->mutex);
	if (error != 0)
		zomp_fatal("pthread_mutex_unlock of a barrier failed: %d", error);
}

/*
 * Wakes every thread blocked on the barrier.
 */
static void
barrier_wake(
	struct zomp_barrier *bar)
{
	int error;

	/*
	 * Broadcasts with the mutex held: a waiter either has not yet checked
	 * the sense under the mutex (and will see it) or is already in
	 * cond_wait (and is woken).  Several threads wait on one condition
	 * variable, so a single signal would not do.
	 */
	barrier_lock(bar);
	error = pthread_cond_broadcast(&bar->cond);
	if (error != 0)
		zomp_fatal("pthread_cond_broadcast of a barrier failed: %d", error);
	barrier_unlock(bar);
}

/*
 * Blocks the caller until the barrier's sense becomes the given one.
 */
static void
barrier_block(
	struct zomp_barrier *bar,
	uint32_t sense)
{
	uint32_t seen;
	int error;

	/*
	 * Announces the caller as a sleeper and then reads the sense, both
	 * sequentially consistent: if the read sees the old sense, the
	 * releaser's later read of the sleepers sees this announcement and
	 * broadcasts, and the caller is then in cond_wait with the mutex
	 * released (or has not yet taken it, and sees the new sense).
	 */
	barrier_lock(bar);
	atomic_fetch_add_explicit(&bar->sleepers, 1, memory_order_seq_cst);
	zomp_jitter();
	seen = atomic_load_explicit(&bar->sense, memory_order_seq_cst);

	/* Waits for the release, checking the sense again after every wake-up. */
	while (seen != sense) {
		error = pthread_cond_wait(&bar->cond, &bar->mutex);
		if (error != 0)
			zomp_fatal("pthread_cond_wait of a barrier failed: %d", error);
		seen = atomic_load_explicit(&bar->sense, memory_order_seq_cst);
	}

	/* Withdraws from the sleepers; nothing is ordered after this, so relaxed is enough. */
	atomic_fetch_sub_explicit(&bar->sleepers, 1, memory_order_relaxed);
	barrier_unlock(bar);
}
