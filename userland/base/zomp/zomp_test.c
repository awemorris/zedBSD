/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test hooks of the runtime, linked only into the host test build
 * (compiled with ZOMP_TEST, and ZOMP_TEST_JITTER for the jitter build).
 */

#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>

#include "zomp_test.h"
#include "zomp_thr.h"

/*
 * The worker creations that may still succeed before every one fails, or
 * a negative value when creation never fails on purpose.  Set by
 * zomp_test_set_create_fail; counted down by zomp_test_create_fail.
 */
static _Atomic int test_create_successes = -1;

#ifdef ZOMP_TEST_JITTER
/*
 * The calling thread's state of the jitter's pseudo-random sequence; 0
 * until the thread first jitters.
 */
static _Thread_local uint32_t test_jitter_state;
#endif

/*
 * Gives up the processor at random in the jitter build.
 */
void
zomp_jitter(void)
{
#ifdef ZOMP_TEST_JITTER
	uint32_t state;

	/* Seeds the thread's sequence from the address of its state, which differs per thread. */
	state = test_jitter_state;
	if (state == 0)
		state = (uint32_t)(uintptr_t)&test_jitter_state | 1u;

	/* Advances the sequence one xorshift step. */
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	test_jitter_state = state;

	/* Yields on about one call in four. */
	if ((state & 3u) == 0)
		sched_yield();
#endif
}

/*
 * Reports whether the next worker creation is to fail.
 */
int
zomp_test_create_fail(void)
{
	int successes;
	int exchanged;

	/* Counts one success off the allowance, unless the failure is off or the allowance is used up. */
	successes = atomic_load(&test_create_successes);
	for (;;) {
		/* Lets every creation succeed while the failure is off. */
		if (successes < 0)
			return 0;

		/* Fails every creation once the allowed successes are used. */
		if (successes == 0)
			return 1;

		/* Takes one success; another thread's change makes the loop read again. */
		exchanged = atomic_compare_exchange_weak(&test_create_successes, &successes, successes - 1);
		if (exchanged)
			break;
	}

	/* Lets this creation succeed. */
	return 0;
}

/*
 * Sets how many worker creations succeed before every one fails.
 */
void
zomp_test_set_create_fail(
	int successes)
{
	/* Records the count; a negative value turns the failure off. */
	if (successes < 0)
		successes = -1;

	atomic_store(&test_create_successes, successes);
}

/*
 * Reports busy of the calling thread's contention group.
 */
uint32_t
zomp_test_cg_busy(void)
{
	struct zomp_thread *self;
	uint32_t busy;

	/* Finds the calling thread's current contention group. */
	self = zomp_self_get();

	/* Reads how many threads of the group run. */
	busy = atomic_load_explicit(&self->cur.cg->busy, memory_order_relaxed);

	/* Reports the count. */
	return busy;
}

/*
 * Reports how many pool workers are in a team.
 */
uint32_t
zomp_test_pool_active(void)
{
	uint32_t active;

	/* Reads the pool's estimate of its workers in teams. */
	active = atomic_load_explicit(&zomp_pool.active, memory_order_relaxed);

	/* Reports the count. */
	return active;
}
