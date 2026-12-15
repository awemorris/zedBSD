/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host measurement of reference timings of the runtime on the host (fork and join,
 * barrier, a static and a dynamic loop, the reduction lock).  The numbers
 * are printed, never judged: the only checks are that the measured work was
 * done (every iteration handed out once, every reduction step counted).
 *
 * Cases, each with its expected values derived by hand:
 *  1. Fork and join of an empty body, teams of 1 to 4: the body runs once
 *    on each of the team's threads.  Reported as the time of one fork.
 *  2. The explicit barrier, 20000 rounds inside one fork, teams of 1 to 4.
 *    Reported as the time of one barrier.
 *  3. A worksharing loop of 1024 iterations with an empty body, ended with
 *    its barrier, 4000 loops inside one fork, teams of 1 to 4: static
 *    (no chunk) and dynamic (chunk 8).  Over all threads the iterations
 *    handed out sum to 1024 for each loop.  Reported as the time of one
 *    loop, and for the dynamic loop also per chunk (128 chunks a loop).
 *  4. The reduction lock, 20000 enter and exit pairs a thread inside one
 *    fork, teams of 1 to 4: the shared counter the lock protects ends at
 *    rounds times the team size.  Reported as the time of one pair a thread
 *    (the whole fork's time over the rounds, so the team's contention is in
 *    it).
 *  Every measurement is repeated 5 times; the best and the median are
 *  printed.  Run by name only (run-host.sh bench).  The runner builds with
 *  the sanitizers, which slow every step; for numbers worth reading, compile
 *  the test and the runtime's sources by hand with -O2 -DZOMP_TEST and no
 *  sanitizer.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "../omp.h"
#include "../zomp.h"

/*
 * The most threads of a team of this measurement.
 */
#define TEAM_MAX 4

/*
 * How many times each measurement is repeated.
 */
#define REPEATS 5

/*
 * The forks of the fork and join measurement.
 */
#define FORK_ROUNDS 2000u

/*
 * The barriers inside one fork of the barrier measurement.
 */
#define BARRIER_ROUNDS 20000u

/*
 * The loops inside one fork of the loop measurement, the iterations of each
 * loop, and the chunk of the dynamic schedule.
 */
#define LOOP_ROUNDS 4000u
#define LOOP_COUNT 1024u
#define LOOP_CHUNK 8u

/*
 * The enter and exit pairs a thread makes inside one fork of the
 * reduction lock measurement.
 */
#define REDUCE_ROUNDS 20000u

/*
 * The seconds the watchdog allows one measurement.
 */
#define WATCHDOG_SECONDS 60

/*
 * What a body of a measurement reads and writes, shared by the team.
 *   rounds: how many times the body repeats its operation.
 *   schedule, chunk: the loop's schedule argument and chunk.
 *   threads: how many threads ran the body (atomic).
 *   handed: the iterations handed out to all threads (atomic).
 *   chunks: the chunks handed out to all threads (atomic).
 *   reduced: the counter the reduction lock protects (plain).
 */
struct work {
	uint32_t rounds;
	uint32_t schedule;
	uint64_t chunk;
	_Atomic uint32_t threads;
	_Atomic uint64_t handed;
	_Atomic uint64_t chunks;
	uint64_t reduced;
};

/* Forward declarations of the static functions. */
static uint64_t now_nanoseconds(void);
static void body_empty(void *context, int32_t thread_num);
static void body_count(void *context, int32_t thread_num);
static void body_barrier(void *context, int32_t thread_num);
static void body_loop(void *context, int32_t thread_num);
static void body_reduce(void *context, int32_t thread_num);
static uint64_t time_fork(zomp_body_fn body, struct work *work, int32_t team_size);
static void sort_times(uint64_t *times, int count);
static void report(const char *name, int32_t team_size, uint64_t *totals, uint64_t operations);
static void case_fork(void);
static void case_barrier(void);
static void case_loops(void);
static void case_reduce(void);

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Measures the fork and join. */
	case_fork();

	/* Measures the barrier. */
	case_barrier();

	/* Measures the static and the dynamic loop. */
	case_loops();

	/* Measures the reduction lock. */
	case_reduce();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_bench");
	return status;
}

/*
 * Reads the monotonic clock in nanoseconds.
 */
static uint64_t
now_nanoseconds(void)
{
	struct timespec now;

	/* Reads the clock; the seconds and the nanoseconds make one count. */
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

/*
 * The body of the fork and join measurement: does nothing.
 */
static void
body_empty(
	void *context,
	int32_t thread_num)
{
	/* Does nothing, so the time is the fork's and the join's. */
	(void)context;
	(void)thread_num;
}

/*
 * The body of the check of the fork: counts the thread.
 */
static void
body_count(
	void *context,
	int32_t thread_num)
{
	struct work *work;

	(void)thread_num;
	work = context;

	/* Counts this thread among those that ran the body. */
	atomic_fetch_add(&work->threads, 1);
}

/*
 * The body of the barrier measurement: waits at the barrier rounds times.
 */
static void
body_barrier(
	void *context,
	int32_t thread_num)
{
	struct work *work;
	uint32_t round;

	(void)thread_num;
	work = context;

	/* Waits at the team's barrier, every thread the same number of times. */
	for (round = 0;
	     round < work->rounds;
	     round++)
		__zomp_barrier();
}

/*
 * The body of the loop measurement: runs rounds loops of LOOP_COUNT
 * iterations with an empty body, each ended with its barrier.
 */
static void
body_loop(
	void *context,
	int32_t thread_num)
{
	struct work *work;
	uint32_t round;
	uint64_t begin;
	uint64_t end;
	uint64_t mine;
	uint64_t chunks;

	(void)thread_num;
	work = context;
	mine = 0;
	chunks = 0;

	/* Runs the loops, each a start, the chunks this thread gets, and the end. */
	for (round = 0;
	     round < work->rounds;
	     round++) {
		__zomp_ws_loop(LOOP_COUNT, work->schedule, work->chunk);
		while (__zomp_ws_next(&begin, &end) != 0) {
			mine += end - begin;
			chunks++;
		}
		__zomp_ws_end(0);
	}

	/* Adds this thread's share to the team's totals, outside the timed loops' steps. */
	atomic_fetch_add(&work->handed, mine);
	atomic_fetch_add(&work->chunks, chunks);
}

/*
 * The body of the reduction lock measurement: enters and leaves the
 * lock rounds times, adding 1 to the counter it protects.
 */
static void
body_reduce(
	void *context,
	int32_t thread_num)
{
	struct work *work;
	uint32_t round;

	(void)thread_num;
	work = context;

	/* Takes the lock, adds to the shared counter, and gives the lock back. */
	for (round = 0;
	     round < work->rounds;
	     round++) {
		__zomp_reduce_enter();
		work->reduced++;
		__zomp_reduce_exit();
	}
}

/*
 * Forks a team of team_size on body and returns the nanoseconds the fork
 * took (the fork, the body and the join).
 */
static uint64_t
time_fork(
	zomp_body_fn body,
	struct work *work,
	int32_t team_size)
{
	uint64_t start;
	uint64_t finish;

	/* Re-arms the watchdog: each measurement has its own allowance. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Times one fork from the encountering thread. */
	start = now_nanoseconds();
	__zomp_fork(body, work, team_size, 0);
	finish = now_nanoseconds();
	return finish - start;
}

/*
 * Sorts count times in increasing order (insertion sort, count is small).
 */
static void
sort_times(
	uint64_t *times,
	int count)
{
	int index;
	int other;
	uint64_t held;

	/* Moves each time down past the larger ones before it. */
	for (index = 1;
	     index < count;
	     index++) {
		held = times[index];
		other = index;
		while (other > 0 && times[other - 1] > held) {
			times[other] = times[other - 1];
			other--;
		}
		times[other] = held;
	}
}

/*
 * Prints the best and the median of REPEATS measurements as the time of one
 * operation, operations being how many operations each measurement did.
 */
static void
report(
	const char *name,
	int32_t team_size,
	uint64_t *totals,
	uint64_t operations)
{
	/* Orders the measurements; the first is the best. */
	sort_times(totals, REPEATS);

	/* Prints one line a measurement, in nanoseconds (the numbers are for reading, not judging). */
	printf("bench: %-24s threads=%d best=%lu ns median=%lu ns\n", name, (int)team_size,
	       (unsigned long)(totals[0] / operations), (unsigned long)(totals[REPEATS / 2] / operations));
}

/*
 * Case 1: the fork and join of an empty body.
 */
static void
case_fork(void)
{
	struct work work;
	int32_t team_size;
	int repeat;
	uint32_t round;
	uint64_t totals[REPEATS];
	uint64_t start;
	uint64_t finish;

	/* Measures each team size. */
	for (team_size = 1;
	     team_size <= TEAM_MAX;
	     team_size++) {
		/* Checks once that the body runs on every thread of the team. */
		atomic_store(&work.threads, 0);
		__zomp_fork(body_count, &work, team_size, 0);
		CHECK_U64(atomic_load(&work.threads), (uint64_t)team_size);
		CHECK_I64(__zomp_team_size(), 1);

		/* Warms up: the first fork makes the team's worker threads. */
		for (round = 0;
		     round < 10;
		     round++)
			__zomp_fork(body_empty, NULL, team_size, 0);

		/* Times FORK_ROUNDS forks, REPEATS times. */
		for (repeat = 0;
		     repeat < REPEATS;
		     repeat++) {
			check_watchdog(WATCHDOG_SECONDS);
			start = now_nanoseconds();
			for (round = 0;
			     round < FORK_ROUNDS;
			     round++)
				__zomp_fork(body_empty, NULL, team_size, 0);
			finish = now_nanoseconds();
			totals[repeat] = finish - start;
		}
		report("fork and join", team_size, totals, FORK_ROUNDS);
	}
}

/*
 * Case 2: the explicit barrier.
 */
static void
case_barrier(void)
{
	struct work work;
	int32_t team_size;
	int repeat;
	uint64_t totals[REPEATS];

	/* Measures each team size. */
	for (team_size = 1;
	     team_size <= TEAM_MAX;
	     team_size++) {
		/* Times BARRIER_ROUNDS barriers inside one fork, REPEATS times. */
		work.rounds = BARRIER_ROUNDS;
		for (repeat = 0;
		     repeat < REPEATS;
		     repeat++)
			totals[repeat] = time_fork(body_barrier, &work, team_size);
		report("barrier", team_size, totals, BARRIER_ROUNDS);
	}
}

/*
 * Case 3: the static and the dynamic worksharing loop.
 */
static void
case_loops(void)
{
	struct work work;
	int32_t team_size;
	int repeat;
	int dynamic;
	uint64_t totals[REPEATS];
	uint64_t expected;
	const char *name;

	/* Measures each team size, the static loop and then the dynamic one. */
	for (team_size = 1;
	     team_size <= TEAM_MAX;
	     team_size++) {
		for (dynamic = 0;
		     dynamic < 2;
		     dynamic++) {
			work.rounds = LOOP_ROUNDS;
			work.schedule = ZOMP_SCHED_STATIC;
			work.chunk = 0;
			name = "static loop";
			if (dynamic != 0) {
				work.schedule = ZOMP_SCHED_DYNAMIC;
				work.chunk = LOOP_CHUNK;
				name = "dynamic loop";
			}

			/* Times LOOP_ROUNDS loops inside one fork, REPEATS times. */
			for (repeat = 0;
			     repeat < REPEATS;
			     repeat++) {
				atomic_store(&work.handed, 0);
				atomic_store(&work.chunks, 0);
				totals[repeat] = time_fork(body_loop, &work, team_size);

				/* Every iteration of every loop was handed out once over the team. */
				expected = (uint64_t)LOOP_ROUNDS * LOOP_COUNT;
				CHECK_U64(atomic_load(&work.handed), expected);
			}

			/* The dynamic loop hands out LOOP_COUNT / LOOP_CHUNK chunks a loop. */
			if (dynamic != 0) {
				expected = (uint64_t)LOOP_ROUNDS * (LOOP_COUNT / LOOP_CHUNK);
				CHECK_U64(atomic_load(&work.chunks), expected);
			}
			report(name, team_size, totals, LOOP_ROUNDS);
			if (dynamic != 0)
				report("dynamic loop, a chunk", team_size, totals, (uint64_t)LOOP_ROUNDS * (LOOP_COUNT / LOOP_CHUNK));
		}
	}
}

/*
 * Case 4: the reduction lock.
 */
static void
case_reduce(void)
{
	struct work work;
	int32_t team_size;
	int repeat;
	uint64_t totals[REPEATS];

	/* Measures each team size. */
	for (team_size = 1;
	     team_size <= TEAM_MAX;
	     team_size++) {
		/* Times REDUCE_ROUNDS pairs a thread inside one fork, REPEATS times. */
		work.rounds = REDUCE_ROUNDS;
		for (repeat = 0;
		     repeat < REPEATS;
		     repeat++) {
			work.reduced = 0;
			totals[repeat] = time_fork(body_reduce, &work, team_size);

			/* Every thread added 1 under the lock each round, so no add was lost. */
			CHECK_U64(work.reduced, (uint64_t)REDUCE_ROUNDS * (uint64_t)team_size);
		}
		report("reduction lock", team_size, totals, REDUCE_ROUNDS);
	}
}
