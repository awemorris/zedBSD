/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the lock routines of <omp.h>.
 *
 * Cases, each with its expected values derived from the specification or
 * by hand:
 *  1. Simple locks: init, set, unset, test (1 when free, 0 when another
 *    thread holds it), a thread that sets a held lock waits until it is
 *    unset, destroy and init again; mutual exclusion counted under
 *    contention (a team of 4, 10^5 turns each, a plain counter).
 *  2. Nestable locks: the count reported by omp_test_nest_lock (4 after
 *    three sets), nesting by the owner, exclusion of other threads until
 *    the count is 0, a lock set again after a full release belongs to the
 *    new owner; mutual exclusion counted under contention with each turn
 *    nested twice.
 *  3. The with_hint forms with every hint.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The seconds the watchdog allows the whole program, and the same under
 * ThreadSanitizer, which runs several times slower.
 */
#if defined(__SANITIZE_THREAD__)
#define WATCHDOG_SECONDS 300
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WATCHDOG_SECONDS 300
#endif
#endif
#ifndef WATCHDOG_SECONDS
#define WATCHDOG_SECONDS 60
#endif

/*
 * The turns each thread takes in a counting case, and the threads of a team.
 */
#define TURNS 100000
#define THREADS 4

/*
 * The milliseconds the test waits to see whether a thread that must be
 * blocked gets through.
 */
#define BLOCK_WAIT_MS 30

/*
 * What a team's threads share in a counting case: the lock, the counter (a
 * plain variable, protected only by the lock under test).
 */
struct counting {
	omp_lock_t *lock;
	omp_nest_lock_t *nest;
	long counter;
};

/*
 * What the helper thread of a case does with a lock and what it found.
 *   mode: what to do (the OTHER_ values).
 *   result: what the test routine returned.
 *   got: 1 once a set returned.
 */
struct other {
	omp_lock_t *lock;
	omp_nest_lock_t *nest;
	int mode;
	int result;
	atomic_int got;
};

/*
 * The modes of the helper thread: test a simple lock, test a nestable
 * lock (and unset it when taken), set a simple lock and unset it, set a
 * nestable lock and unset it.
 */
#define OTHER_TEST 1
#define OTHER_TEST_NEST 2
#define OTHER_SET 3
#define OTHER_SET_NEST 4

/* Forward declarations of the static functions. */
static void counting_body(void *ctx, int32_t num);
static void counting_nest_body(void *ctx, int32_t num);
static void *other_main(void *argument);
static void nap(long milliseconds);
static int other_test(omp_lock_t *lock);
static int other_test_nest(omp_nest_lock_t *nest);
static void case_simple(void);
static void case_nest(void);
static void case_hints(void);

/*
 * Sleeps for some milliseconds.
 */
static void
nap(
	long milliseconds)
{
	struct timespec duration;

	/* Sleeps. */
	duration.tv_sec = milliseconds / 1000;
	duration.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&duration, NULL);
}

/*
 * The body of a team in the simple-lock counting case.
 */
static void
counting_body(
	void *ctx,
	int32_t num)
{
	struct counting *counting;
	int turn;

	UNUSED_PARAMETER(num);

	counting = ctx;

	/* Adds to the counter under the lock. */
	for (turn = 0;
	     turn < TURNS;
	     turn++) {
		omp_set_lock(counting->lock);
		counting->counter++;
		omp_unset_lock(counting->lock);
	}
}

/*
 * The body of a team in the nestable-lock counting case: each turn sets
 * the lock twice and unsets it twice.
 */
static void
counting_nest_body(
	void *ctx,
	int32_t num)
{
	struct counting *counting;
	int turn;

	UNUSED_PARAMETER(num);

	counting = ctx;

	/* Adds to the counter under the nested lock. */
	for (turn = 0;
	     turn < TURNS;
	     turn++) {
		omp_set_nest_lock(counting->nest);
		omp_set_nest_lock(counting->nest);
		counting->counter++;
		omp_unset_nest_lock(counting->nest);
		omp_unset_nest_lock(counting->nest);
	}
}

/*
 * The main function of the helper thread: does what its mode says.
 */
static void *
other_main(
	void *argument)
{
	struct other *other;

	other = argument;

	/* Tries a simple lock once. */
	if (other->mode == OTHER_TEST) {
		other->result = omp_test_lock(other->lock);
		if (other->result != 0)
			omp_unset_lock(other->lock);
	}

	/* Tries a nestable lock once, and gives it back when it got it. */
	if (other->mode == OTHER_TEST_NEST) {
		other->result = omp_test_nest_lock(other->nest);
		if (other->result != 0)
			omp_unset_nest_lock(other->nest);
	}

	/* Waits for a simple lock. */
	if (other->mode == OTHER_SET) {
		omp_set_lock(other->lock);
		atomic_store(&other->got, 1);
		omp_unset_lock(other->lock);
	}

	/* Waits for a nestable lock. */
	if (other->mode == OTHER_SET_NEST) {
		omp_set_nest_lock(other->nest);
		atomic_store(&other->got, 1);
		omp_unset_nest_lock(other->nest);
	}

	/* Ends the thread. */
	return NULL;
}

/*
 * Runs omp_test_lock on a lock in another thread and reports its answer.
 */
static int
other_test(
	omp_lock_t *lock)
{
	struct other other;
	pthread_t thread;
	int error;

	/* Runs the test in a thread of its own. */
	other.lock = lock;
	other.nest = NULL;
	other.mode = OTHER_TEST;
	other.result = -1;
	atomic_init(&other.got, 0);
	error = pthread_create(&thread, NULL, other_main, &other);
	CHECK_I64(error, 0);
	pthread_join(thread, NULL);

	/* Reports what the thread found. */
	return other.result;
}

/*
 * Runs omp_test_nest_lock on a lock in another thread and reports its answer.
 */
static int
other_test_nest(
	omp_nest_lock_t *nest)
{
	struct other other;
	pthread_t thread;
	int error;

	/* Runs the test in a thread of its own. */
	other.lock = NULL;
	other.nest = nest;
	other.mode = OTHER_TEST_NEST;
	other.result = -1;
	atomic_init(&other.got, 0);
	error = pthread_create(&thread, NULL, other_main, &other);
	CHECK_I64(error, 0);
	pthread_join(thread, NULL);

	/* Reports what the thread found. */
	return other.result;
}

/*
 * Case 1: simple locks.
 */
static void
case_simple(void)
{
	struct counting counting;
	struct other other;
	omp_lock_t lock;
	pthread_t thread;
	int result;
	int error;

	/* Init makes a lock whose first word is its object and whose second is 0. */
	omp_init_lock(&lock);
	CHECK(lock._zomp[0] != NULL);
	CHECK(lock._zomp[1] == NULL);

	/* A free lock is taken by test (1), then held: another thread's test reports 0. */
	result = omp_test_lock(&lock);
	CHECK_I64(result, 1);
	result = other_test(&lock);
	CHECK_I64(result, 0);

	/* A thread that sets the held lock waits until it is unset. */
	other.lock = &lock;
	other.nest = NULL;
	other.mode = OTHER_SET;
	other.result = -1;
	atomic_init(&other.got, 0);
	error = pthread_create(&thread, NULL, other_main, &other);
	CHECK_I64(error, 0);
	nap(BLOCK_WAIT_MS);
	CHECK_I64(atomic_load(&other.got), 0);
	omp_unset_lock(&lock);
	pthread_join(thread, NULL);
	CHECK_I64(atomic_load(&other.got), 1);

	/* Unset made the lock free for the other thread's test (1). */
	result = other_test(&lock);
	CHECK_I64(result, 1);

	/* Set and unset by the same thread leave it free again. */
	omp_set_lock(&lock);
	result = other_test(&lock);
	CHECK_I64(result, 0);
	omp_unset_lock(&lock);
	result = other_test(&lock);
	CHECK_I64(result, 1);

	/* Destroy makes it uninitialized, and init makes a new, free lock in the same object. */
	omp_destroy_lock(&lock);
	CHECK(lock._zomp[0] == NULL);
	omp_init_lock(&lock);
	CHECK(lock._zomp[0] != NULL);
	result = omp_test_lock(&lock);
	CHECK_I64(result, 1);
	omp_unset_lock(&lock);

	/* Exclusion: a team of 4 adds 4 * TURNS times. */
	counting.lock = &lock;
	counting.nest = NULL;
	counting.counter = 0;
	__zomp_fork(counting_body, &counting, THREADS, 0);
	CHECK_I64(counting.counter, (long)THREADS * TURNS);
	omp_destroy_lock(&lock);
}

/*
 * Case 2: nestable locks.
 */
static void
case_nest(void)
{
	struct counting counting;
	struct other other;
	omp_nest_lock_t nest;
	pthread_t thread;
	int result;
	int error;

	/* Init makes a lock whose first word is its object and whose other words are 0. */
	omp_init_nest_lock(&nest);
	CHECK(nest._zomp[0] != NULL);
	CHECK(nest._zomp[1] == NULL);
	CHECK(nest._zomp[2] == NULL);
	CHECK(nest._zomp[3] == NULL);

	/* The owner's three sets make a count of 3, and test makes it 4. */
	omp_set_nest_lock(&nest);
	omp_set_nest_lock(&nest);
	omp_set_nest_lock(&nest);
	result = omp_test_nest_lock(&nest);
	CHECK_I64(result, 4);

	/* Another thread's test reports 0 while the count is above 0. */
	result = other_test_nest(&nest);
	CHECK_I64(result, 0);
	omp_unset_nest_lock(&nest);
	omp_unset_nest_lock(&nest);
	omp_unset_nest_lock(&nest);
	result = other_test_nest(&nest);
	CHECK_I64(result, 0);

	/* A thread that sets the held lock waits until the last unset. */
	other.lock = NULL;
	other.nest = &nest;
	other.mode = OTHER_SET_NEST;
	other.result = -1;
	atomic_init(&other.got, 0);
	error = pthread_create(&thread, NULL, other_main, &other);
	CHECK_I64(error, 0);
	nap(BLOCK_WAIT_MS);
	CHECK_I64(atomic_load(&other.got), 0);
	omp_unset_nest_lock(&nest);
	pthread_join(thread, NULL);
	CHECK_I64(atomic_load(&other.got), 1);

	/* Free again: another thread's test reports 1, and the owner's own test also reports 1 on a free lock. */
	result = other_test_nest(&nest);
	CHECK_I64(result, 1);
	result = omp_test_nest_lock(&nest);
	CHECK_I64(result, 1);
	result = omp_test_nest_lock(&nest);
	CHECK_I64(result, 2);
	omp_unset_nest_lock(&nest);
	omp_unset_nest_lock(&nest);

	/* A lock set again after a full release (and a release by another thread) belongs to the new owner: the others find it held. */
	omp_set_nest_lock(&nest);
	omp_unset_nest_lock(&nest);
	result = other_test_nest(&nest);
	CHECK_I64(result, 1);
	omp_set_nest_lock(&nest);
	result = other_test_nest(&nest);
	CHECK_I64(result, 0);
	omp_unset_nest_lock(&nest);

	/* Destroy makes it uninitialized, and init makes a new, free lock in the same object. */
	omp_destroy_nest_lock(&nest);
	CHECK(nest._zomp[0] == NULL);
	omp_init_nest_lock(&nest);
	CHECK(nest._zomp[0] != NULL);
	result = omp_test_nest_lock(&nest);
	CHECK_I64(result, 1);
	omp_unset_nest_lock(&nest);

	/* Exclusion: a team of 4 adds 4 * TURNS times, each turn nested twice. */
	counting.lock = NULL;
	counting.nest = &nest;
	counting.counter = 0;
	__zomp_fork(counting_nest_body, &counting, THREADS, 0);
	CHECK_I64(counting.counter, (long)THREADS * TURNS);
	omp_destroy_nest_lock(&nest);
}

/*
 * Case 3: the with_hint forms with every hint (and some combinations).
 */
static void
case_hints(void)
{
	static const omp_sync_hint_t hints[] = {
		omp_sync_hint_none,
		omp_sync_hint_uncontended,
		omp_sync_hint_contended,
		omp_sync_hint_nonspeculative,
		omp_sync_hint_speculative,
		(omp_sync_hint_t)(omp_sync_hint_uncontended | omp_sync_hint_nonspeculative),
		(omp_sync_hint_t)(omp_sync_hint_contended | omp_sync_hint_speculative)
	};
	omp_lock_t lock;
	omp_nest_lock_t nest;
	unsigned int index;
	int result;

	/* Each hint makes a lock that works as an ordinary one. */
	for (index = 0;
	     index < sizeof(hints) / sizeof(hints[0]);
	     index++) {
		omp_init_lock_with_hint(&lock, hints[index]);
		CHECK(lock._zomp[0] != NULL);
		result = omp_test_lock(&lock);
		CHECK_I64(result, 1);
		result = other_test(&lock);
		CHECK_I64(result, 0);
		omp_unset_lock(&lock);
		omp_set_lock(&lock);
		omp_unset_lock(&lock);
		omp_destroy_lock(&lock);

		omp_init_nest_lock_with_hint(&nest, hints[index]);
		CHECK(nest._zomp[0] != NULL);
		CHECK(nest._zomp[3] == NULL);
		omp_set_nest_lock(&nest);
		omp_set_nest_lock(&nest);
		result = omp_test_nest_lock(&nest);
		CHECK_I64(result, 3);
		result = other_test_nest(&nest);
		CHECK_I64(result, 0);
		omp_unset_nest_lock(&nest);
		omp_unset_nest_lock(&nest);
		omp_unset_nest_lock(&nest);
		result = other_test_nest(&nest);
		CHECK_I64(result, 1);
		omp_destroy_nest_lock(&nest);
	}
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Runs the cases. */
	case_simple();
	case_nest();
	case_hints();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_lock");
	return status;
}
