/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hooks the runtime's host tests use to disturb and observe it.
 *
 * The test build compiles the runtime with ZOMP_TEST defined and links
 * zomp_test.c, which defines the hooks; ZOMP_TEST_JITTER (with ZOMP_TEST)
 * makes zomp_jitter yield at random.  A normal build defines neither: the
 * hooks are inline functions that do nothing or report 0, so the
 * production code calls them at no cost and has no test switch at run
 * time.
 */

#ifndef ZOMP_ZOMP_TEST_H
#define ZOMP_ZOMP_TEST_H

#include <stdint.h>

#ifdef ZOMP_TEST

/*
 * Gives up the processor at random (about one call in four calls
 * sched_yield) in the jitter build, and does nothing otherwise.  The
 * runtime calls it between the steps of the barrier, the fork and join, and
 * the worksharing attach, to shake out ordering assumptions.  Thread-safe;
 * the random state is per thread.
 */
void zomp_jitter(void);

/*
 * Reports whether the next worker creation of a fork is to fail as if
 * pthread_create had returned EAGAIN: 1 to fail, 0 to go on.  Each call
 * that reports 0 counts one creation; after the number set by
 * zomp_test_set_create_fail, every call reports 1.  The fork calls it once
 * before each worker it creates.
 */
int zomp_test_create_fail(void);

/*
 * Lets the next successes worker creations succeed and makes every one
 * after fail (zomp_test_create_fail); a negative value turns the failure
 * off (the default).
 */
void zomp_test_set_create_fail(int successes);

/*
 * Reports busy of the calling thread's current contention group (the
 * descriptor is made if needed).
 */
uint32_t zomp_test_cg_busy(void);

/*
 * Reports the pool's active count (workers in a team).
 */
uint32_t zomp_test_pool_active(void);

#else

/* Does nothing outside the test build. */
static inline void
zomp_jitter(void)
{
}

/* Never fails a creation outside the test build. */
static inline int
zomp_test_create_fail(void)
{
	/* Reports that the creation goes on. */
	return 0;
}

#endif

#endif
