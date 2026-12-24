/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lock, unlock and consistent operations of a robust mutex.
 *
 * A robust mutex keeps its owner's thread ID in its lock word, together
 * with the flags the kernel and this file agree on (uapi/thread.h).  Every
 * thread registers a list head with the kernel; the entry of a held mutex is
 * the owner and count fields of the mutex, so the kernel can find the lock
 * word of each mutex the thread holds when the thread ends, mark it
 * owner-died and wake a sleeper.  The decisions are in pthread-robust-logic.c.
 *
 * The owner and count fields are the list entry, so the mutex keeps its
 * recursion depth above the low byte of its robust field instead.
 */

#include "src/libc/pthread-robust.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <uapi/thread.h>

/* The bit where the recursion depth starts in the robust field of a mutex. */
#define ROBUST_DEPTH_SHIFT	8U

/* The deepest recursion that fits in the bits above the robust kind. */
#define ROBUST_DEPTH_MAX	(UINT_MAX >> ROBUST_DEPTH_SHIFT)

/* Forward declarations. */
static void pending_set(struct kern_robust_head *head, pthread_mutex_t *m);
static void pending_clear(struct kern_robust_head *head);

/*
 * Locks a robust mutex.
 *
 * The thread names the mutex in the pending slot of its list head before it
 * tries to take the lock word, so a thread that ends between taking the word
 * and linking the mutex still has the mutex marked.  The lock sleeps on the
 * word with the waiter flag set, and a thread that has slept takes the word
 * with the flag still set, because another sleeper may be behind it.
 */
int
__pthread_robust_lock(
	pthread_mutex_t *m,
	const struct timespec *absolute,
	clockid_t clock,
	unsigned try)
{
	struct kern_robust_head *head;
	uint32_t self;
	uint32_t seen;
	uint32_t expected;
	uint32_t next;
	unsigned outcome;
	unsigned slept;
	unsigned depth;
	int stored;
	int error;

	/* Reads who the caller is and what the word holds. */
	self = (uint32_t)pthread_self();
	seen = __atomic_load_n(&m->locked, __ATOMIC_RELAXED);

	/*
	 * Handles a thread that already holds the mutex.  Only the recursive
	 * type may lock it again.  The other types would sleep forever, so
	 * they fail with EDEADLK, which XSH pthread_mutex_lock allows for the
	 * normal type too; a trylock is told the mutex is busy.
	 */
	if ((seen & KERN_ROBUST_TID_MASK) == self) {
		/* Counts one more level of a recursive lock. */
		if (m->type == PTHREAD_MUTEX_RECURSIVE) {
			depth = m->robust >> ROBUST_DEPTH_SHIFT;
			if (depth >= ROBUST_DEPTH_MAX)
				return EAGAIN;

			/* Counts the level in the bits above the robust kind. */
			m->robust += 1U << ROBUST_DEPTH_SHIFT;

			/* Reports that the level was counted. */
			return 0;
		}

		/* Tells a trylock that the mutex is busy. */
		if (try != 0U)
			return EBUSY;

		/* Refuses to wait for a mutex the caller itself holds. */
		return EDEADLK;
	}

	/* Registers the list head with the kernel when this is the first lock. */
	head = __pthread_robust_head();
	if (head == NULL)
		return EAGAIN;

	/* Names the mutex as the one being taken. */
	pending_set(head, m);

	/* Tries to take the lock word until it is taken, refused or given up. */
	slept = 0U;
	for (;;) {
		seen = __atomic_load_n(&m->locked, __ATOMIC_RELAXED);
		outcome = __robust_take_word(seen, self, slept, &next);

		/* Stores the word that makes this thread the owner. */
		if (outcome == ROBUST_TAKEN || outcome == ROBUST_TAKEN_DIED) {
			expected = seen;
			stored = __atomic_compare_exchange_n(&m->locked,
							     &expected,
							     next,
							     0,
							     __ATOMIC_ACQUIRE,
							     __ATOMIC_RELAXED);
			if (stored != 0)
				break;

			continue;
		}

		/* Refuses a mutex that can never be locked again. */
		if (outcome == ROBUST_UNRECOVERABLE) {
			pending_clear(head);
			return ENOTRECOVERABLE;
		}

		/* Refuses to sleep when the caller only tries. */
		if (try != 0U) {
			pending_clear(head);
			return EBUSY;
		}

		/* Sets the waiter flag so that the owner's unlock wakes someone. */
		if ((seen & KERN_ROBUST_WAITERS) == 0U) {
			expected = seen;
			stored = __atomic_compare_exchange_n(&m->locked,
							     &expected,
							     seen | KERN_ROBUST_WAITERS,
							     0,
							     __ATOMIC_RELAXED,
							     __ATOMIC_RELAXED);
			if (stored == 0)
				continue;

			/* Sleeps on the word as it now stands. */
			seen |= KERN_ROBUST_WAITERS;
		}

		/* Sleeps until the word changes, a time limit or a signal. */
		error = __pthread_robust_wait(&m->locked,
					      seen,
					      absolute,
					      clock,
					      (int)m->pshared);

		/*
		 * Gives up on a time limit or a failure.  A changed word and a
		 * signal are not failures: lock never reports EINTR, so the
		 * attempt starts again.
		 */
		if (error != 0 && error != EAGAIN && error != EINTR) {
			pending_clear(head);
			return error;
		}

		/* Remembers the sleep, so that the take keeps the waiter flag. */
		slept = 1U;
	}

	/* Links the mutex into the list the kernel walks, then drops the name. */
	__robust_list_push(head, &m->owner);
	pending_clear(head);

	/* Starts the recursion depth of the new owner at one. */
	m->robust = (m->robust & 0xffU) | (1U << ROBUST_DEPTH_SHIFT);

	/*
	 * Tells the caller it holds a mutex whose owner ended.  The owner-died
	 * flag stays in the word until pthread_mutex_consistent(); if this
	 * owner ends first, the kernel marks the mutex again.
	 */
	if (outcome == ROBUST_TAKEN_DIED)
		return EOWNERDEAD;

	/* Reports that the caller holds a consistent mutex. */
	return 0;
}

/*
 * Unlocks a robust mutex.
 *
 * The mutex is named in the pending slot while it leaves the list and the
 * word is released, so a thread that ends in between is not mistaken for
 * the owner of a mutex somebody else has taken.
 */
int
__pthread_robust_unlock(
	pthread_mutex_t *m)
{
	struct kern_robust_head *head;
	uint32_t self;
	uint32_t seen;
	uint32_t next;
	uint32_t old;
	unsigned wake_all;
	unsigned depth;
	int pshared;

	/* Reads who the caller is and what the word holds. */
	self = (uint32_t)pthread_self();
	seen = __atomic_load_n(&m->locked, __ATOMIC_RELAXED);

	/* Refuses a thread that does not hold the mutex, of every type. */
	if ((seen & KERN_ROBUST_TID_MASK) != self)
		return EPERM;

	/* Gives back one level of a recursive lock. */
	if (m->type == PTHREAD_MUTEX_RECURSIVE) {
		depth = m->robust >> ROBUST_DEPTH_SHIFT;
		if (depth > 1U) {
			m->robust -= 1U << ROBUST_DEPTH_SHIFT;

			/* Reports that the level was given back. */
			return 0;
		}
	}

	/* Names the mutex as the one being released and takes it off the list. */
	head = __pthread_robust_head();
	if (head != NULL) {
		pending_set(head, m);
		(void)__robust_list_remove(head, &m->owner);
	}

	/* Forgets the recursion depth, which ends with the lock. */
	m->robust &= 0xffU;

	/*
	 * Frees the word, or makes it unrecoverable when the state was never
	 * made consistent.  The owner-died flag cannot change while this
	 * thread holds the mutex, so the word is computed before the store.
	 * Another thread may destroy the mutex at once after it, so only the
	 * address is used from there on.
	 */
	pshared = (int)m->pshared;
	next = __robust_release_word(seen, &wake_all);
	old = __atomic_exchange_n(&m->locked, next, __ATOMIC_RELEASE);

	/* Wakes one sleeper, or all of them when nobody may lock again. */
	if (wake_all != 0U) {
		__pthread_robust_wake(&m->locked, UINT32_MAX, pshared);
	} else if ((old & KERN_ROBUST_WAITERS) != 0U) {
		__pthread_robust_wake(&m->locked, 1U, pshared);
	}

	/* Drops the name now that the word is released. */
	if (head != NULL)
		pending_clear(head);

	/* Reports that the mutex was released. */
	return 0;
}

/*
 * Marks the state a robust mutex protects as consistent again.
 *
 * Only the owner of a mutex whose owner-died flag is set may do this.
 */
int
__pthread_robust_consistent(
	pthread_mutex_t *m)
{
	uint32_t self;
	uint32_t seen;

	/* Reads who the caller is and what the word holds. */
	self = (uint32_t)pthread_self();
	seen = __atomic_load_n(&m->locked, __ATOMIC_RELAXED);

	/* Refuses a caller that does not hold the mutex. */
	if ((seen & KERN_ROBUST_TID_MASK) != self)
		return EINVAL;

	/* Refuses a mutex whose state is not marked inconsistent. */
	if ((seen & KERN_ROBUST_OWNER_DIED) == 0U)
		return EINVAL;

	/* Clears the flag, which only this owner may do. */
	(void)__atomic_fetch_and(&m->locked,
				 ~KERN_ROBUST_OWNER_DIED,
				 __ATOMIC_RELAXED);

	/* Reports that the state is consistent. */
	return 0;
}

/*
 * Names the mutex whose entry is in flight.  The kernel reads the slot only
 * when this thread ends, so the compiler must not move the store across the
 * lock word access that follows.
 */
static void
pending_set(
	struct kern_robust_head *head,
	pthread_mutex_t *m)
{
	*(volatile uint64_t *)&head->pending = (uint64_t)(uintptr_t)&m->owner;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
}

/* Clears the in-flight slot once the entry is on the list or gone. */
static void
pending_clear(
	struct kern_robust_head *head)
{
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	*(volatile uint64_t *)&head->pending = 0U;
}
