/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The barrier of a team.
 *
 * Each arriving thread flips its own sense and counts itself off; the last
 * to arrive resets the count and publishes the new sense, which releases
 * the others.  A waiting thread polls a limited number of times and then
 * blocks on a condition variable.  The blocking hand-off cannot lose a
 * wake-up: the waiter's "add to sleepers, then read sense" and the
 * releaser's "write sense, then read sleepers" are all sequentially
 * consistent, so one of the two sees the other's write ([C11] 7.17.3).
 *
 * Every word that takes part in that hand-off is a 32-bit atomic, because
 * 64-bit atomics are library calls on the 32-bit targets.  The 32-bit
 * operations are meant to be inline instructions on every target but i386
 * without 486 features (whose library calls keep the order, through a
 * lock word taken and released with xchg); the compiler that builds the
 * package decides, so the build of each 32-bit target checks the
 * disassembly.
 */

#ifndef ZOMP_ZOMP_BAR_H
#define ZOMP_ZOMP_BAR_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

/*
 * One barrier, used by the threads of one team over and over.
 *
 * Lives inside its team object; initialized once by zomp_barrier_init when
 * the team object is made, and prepared for a team by zomp_barrier_reset
 * each time the team object is used for a new team.  Never destroyed (team
 * objects live as long as the process).
 *   remaining: threads of this round that have not arrived yet; size at
 *     the start of a round.
 *   sense: 0 or 1, flipped by the last arrival of each round; a waiter is
 *     released when it equals the waiter's own sense.
 *   sleepers: threads blocked on cond.
 *   size: the team's size, written only while no thread of the team is
 *     in the barrier (by zomp_barrier_reset).
 *   mutex, cond: the blocking hand-off; cond is broadcast with mutex held.
 */
struct zomp_barrier {
	_Atomic uint32_t remaining;
	_Atomic uint32_t sense;
	_Atomic uint32_t sleepers;
	uint32_t size;
	pthread_mutex_t mutex;
	pthread_cond_t cond;
};

/*
 * Initializes a barrier object once: the mutex and the condition
 * variable, sense 0, size and remaining 1, sleepers 0.
 *
 * bar: never NULL, not in use.  A failing pthread_mutex_init or
 * pthread_cond_init stops the program (zomp_fatal).  Never called twice on
 * the same object (a late worker may still touch the mutex).
 */
void zomp_barrier_init(struct zomp_barrier *bar);

/*
 * Prepares an initialized barrier for a team of size threads and returns
 * the sense value every member's own sense must start with.
 *
 * bar: never NULL; no thread is inside it.  size: 1 or more.  Writes size
 * and remaining = size (relaxed); keeps sense.  The caller publishes the
 * writes to the members with the sequentially consistent store that
 * starts them.
 */
uint32_t zomp_barrier_reset(struct zomp_barrier *bar, uint32_t size);

/*
 * Waits at the barrier until every thread of the team has arrived.
 *
 * bar: never NULL, reset for the team.  local_sense: the calling thread's
 * own sense for this team, never NULL; flipped by the call.  spin_limit:
 * the polls before blocking (zomp_global.spin_limit; 0 blocks at once).
 * A barrier of size 1 returns at once and leaves local_sense alone.
 * Every write before the call by any member is visible to every member
 * after the call ([OMP52] 15.8.6: the barrier implies a flush), through
 * the acq_rel decrement and the acquire read of sense.
 * Steps:
 *   0. size 1: return.
 *   1. s = !*local_sense; *local_sense = s.
 *   2. old = fetch_sub(remaining, 1, acq_rel).
 *   3. old == 1 (last): store(remaining, size, relaxed); store(sense, s,
 *      seq_cst); if load(sleepers, seq_cst) != 0, broadcast cond under
 *      mutex.  Return.
 *   4. Otherwise poll load(sense, acquire) == s up to spin_limit times
 *      (zomp_spin_hint between polls); return when it holds.
 *   5. Block: lock mutex; fetch_add(sleepers, 1, seq_cst); while
 *      load(sense, seq_cst) != s wait on cond; fetch_sub(sleepers, 1,
 *      relaxed); unlock.
 * Calls zomp_jitter between the steps in the jitter test build.
 *
 * Procedure referenced: the centralized sense-reversing barrier ([MCS91]
 * Mellor-Crummey and Scott, ACM TOCS 9(1) 1991, the centralized barrier;
 * [HS08] Herlihy and Shavit, The Art of Multiprocessor Programming, 17.3).
 */
void zomp_barrier_wait(struct zomp_barrier *bar, uint32_t *local_sense, uint32_t spin_limit);

#endif
