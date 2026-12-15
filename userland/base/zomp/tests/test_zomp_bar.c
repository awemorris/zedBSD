/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the barrier (zomp_bar.h) on teams the test forms by hand with
 * pthreads.
 *
 * Cases, each with its expected values derived from the specification or
 * by hand ([OMP52] 15.3.1: no thread passes the barrier before all have
 * arrived; 15.8.6: the barrier flushes):
 *  1. Teams of 1 to 4 threads, 10^5 rounds: in each round every thread
 *    writes its slot, waits, checks every slot of the round, and waits
 *    again (so no next round's write comes before the last read).  Every
 *    slot must hold the round number; the sense of every thread flips twice
 *    a round, so it ends where it began.
 *  2. The same with spin_limit 0 (blocking at once), the default and the
 *    active policy.
 *  2b. The same with one thread arriving late each time (the others have
 *    to wait, and to block when the limit is 0).
 *  3. A barrier of size 1 returns and leaves the sense alone.
 *  4. Reset for another size after a run (4, then 2, then 3), then run
 *    again, 10^3 rounds each; reset keeps the sense.
 *  4b. The state after init, after reset, and after an odd number of waits.
 *  4c. zomp_spin_hint returns for every iteration, the multiples of the
 *    yield interval and the largest value included (it has no visible
 *    effect to check beyond that).
 *  5. The watchdog catches a lost wake-up (a hang ends the program by
 *    SIGALRM, which the runner reports as a failure); the jitter build
 *    reruns all of it.
 */

#define CHECK_IMPLEMENTATION
#include "check.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#include "../omp.h"
#include "../zomp.h"
#include "../zomp_bar.h"
#include "../zomp_icv.h"
#include "../zomp_test.h"
#include "../zomp_thr.h"

/*
 * The most threads of a team of this test.
 */
#define TEAM_MAX 4

/*
 * The rounds of the long runs.
 */
#define ROUNDS_LONG 100000u

/*
 * The rounds of the runs that arrive late or reset the size.
 */
#define ROUNDS_SHORT 1000u

/*
 * The seconds the watchdog allows one run, and the same under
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
 * How many microseconds a late thread sleeps before it arrives.
 */
#define LATE_MICROSECONDS 200

/*
 * One team of this test: the barrier, the slots the members write each
 * round, and the parameters of the run.
 */
struct team {
	struct zomp_barrier bar;
	uint32_t slots[TEAM_MAX];
	uint32_t size;
	uint32_t spin_limit;
	uint32_t rounds;
	uint32_t late_every;
	uint32_t start_sense;
};

/*
 * One member of a team: its own sense and what it counted wrong.
 */
struct member {
	struct team *team;
	uint32_t index;
	uint32_t local_sense;
	uint32_t mismatches;
	pthread_t thread;
};

/* Forward declarations of the static functions. */
static void *member_main(void *argument);
static void *member_wait_once(void *argument);
static uint32_t run_team(struct team *team, uint32_t size, uint32_t spin_limit, uint32_t rounds, uint32_t late_every);
static void check_run(struct team *team, uint32_t size, uint32_t spin_limit, uint32_t rounds, uint32_t late_every);
static void case_rounds(void);
static void case_late(void);
static void case_size_one(void);
static void case_reset(void);
static void case_state(void);
static void case_spin_hint(void);

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Stops the program if a case hangs. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Runs teams of 1 to 4 under each wait policy. */
	case_rounds();

	/* Runs teams in which one member arrives late each round. */
	case_late();

	/* Runs the barrier of a team of one. */
	case_size_one();

	/* Runs one barrier through several team sizes. */
	case_reset();

	/* Looks at the barrier's words after init, reset and an odd number of waits. */
	case_state();

	/* Calls the spin hint over a range of iteration numbers. */
	case_spin_hint();

	/* Reports the summary line the runner reads. */
	status = check_report("test_zomp_bar");
	return status;
}

/*
 * Runs one member of a team: the rounds of case 1.
 */
static void *
member_main(
	void *argument)
{
	struct member *member;
	struct team *team;
	uint32_t round;
	uint32_t other;
	uint32_t seen;
	struct timespec pause;

	member = argument;
	team = member->team;

	/* The sleep of a late member: LATE_MICROSECONDS. */
	pause.tv_sec = 0;
	pause.tv_nsec = LATE_MICROSECONDS * 1000L;

	/* Runs every round of the run. */
	for (round = 1;
	     round <= team->rounds;
	     round++) {
		/* Arrives late in the rounds the run chose, one member by turns. */
		if (team->late_every != 0) {
			if (round % team->late_every == 0 && (round / team->late_every) % team->size == member->index)
				nanosleep(&pause, NULL);
		}

		/* Writes this member's slot for the round with a plain store. */
		team->slots[member->index] = round;

		/* Waits until every member has written its slot. */
		zomp_barrier_wait(&team->bar, &member->local_sense, team->spin_limit);

		/* Reads every slot of the round: the barrier made them visible. */
		for (other = 0;
		     other < team->size;
		     other++) {
			seen = team->slots[other];
			if (seen != round)
				member->mismatches++;
		}

		/* Waits until every member has read, before anyone writes the next round. */
		zomp_barrier_wait(&team->bar, &member->local_sense, team->spin_limit);
	}

	/* Ends the member. */
	return NULL;
}

/*
 * Runs one member that waits at the barrier once.
 */
static void *
member_wait_once(
	void *argument)
{
	struct member *member;

	member = argument;

	/* Waits once: the sense flips once, and every member leaves together. */
	zomp_barrier_wait(&member->team->bar, &member->local_sense, member->team->spin_limit);

	/* Ends the member. */
	return NULL;
}

/*
 * Runs the team on the barrier it holds and returns the mismatches found.
 */
static uint32_t
run_team(
	struct team *team,
	uint32_t size,
	uint32_t spin_limit,
	uint32_t rounds,
	uint32_t late_every)
{
	struct member members[TEAM_MAX];
	uint32_t index;
	uint32_t sense;
	uint32_t mismatches;
	int error;

	/* Prepares the barrier for the size and takes the sense the members start with. */
	sense = zomp_barrier_reset(&team->bar, size);
	team->start_sense = sense;
	team->size = size;
	team->spin_limit = spin_limit;
	team->rounds = rounds;
	team->late_every = late_every;

	/* Starts the members, each with the sense reset reported. */
	for (index = 0;
	     index < size;
	     index++) {
		members[index].team = team;
		members[index].index = index;
		members[index].local_sense = sense;
		members[index].mismatches = 0;
		team->slots[index] = 0;
	}
	for (index = 0;
	     index < size;
	     index++) {
		error = pthread_create(&members[index].thread, NULL, member_main, &members[index]);
		CHECK_I64(error, 0);
		if (error != 0)
			zomp_fatal("the test cannot create a thread: %d", error);
	}

	/* Waits for every member and adds up what they found wrong. */
	mismatches = 0;
	for (index = 0;
	     index < size;
	     index++) {
		error = pthread_join(members[index].thread, NULL);
		CHECK_I64(error, 0);
		mismatches += members[index].mismatches;

		/* Two waits a round flip the sense an even number of times: it ends where it began. */
		CHECK_U64(members[index].local_sense, sense);
	}

	/* Reports what the members found wrong. */
	return mismatches;
}

/*
 * Runs a team and checks the outcome the barrier must leave.
 */
static void
check_run(
	struct team *team,
	uint32_t size,
	uint32_t spin_limit,
	uint32_t rounds,
	uint32_t late_every)
{
	uint32_t mismatches;
	uint32_t sense_before;
	uint32_t sense_after;
	uint32_t remaining;
	uint32_t sleepers;

	/* Re-arms the watchdog: each run has its own allowance. */
	check_watchdog(WATCHDOG_SECONDS);

	/* Remembers the sense the barrier had, which an even number of waits keeps. */
	sense_before = atomic_load(&team->bar.sense);

	/* Runs the team. */
	mismatches = run_team(team, size, spin_limit, rounds, late_every);

	/* Every slot of every round held the round number, so no member saw a stale one. */
	CHECK_U64(mismatches, 0);

	/* The barrier ends a run as it began: sense unchanged, count back to the size, nobody blocked. */
	sense_after = atomic_load(&team->bar.sense);
	remaining = atomic_load(&team->bar.remaining);
	sleepers = atomic_load(&team->bar.sleepers);
	CHECK_U64(sense_after, sense_before);
	CHECK_U64(remaining, size);
	CHECK_U64(sleepers, 0);
}

/*
 * Case 1 and 2: teams of 1 to 4 under each wait policy.
 */
static void
case_rounds(void)
{
	static const uint32_t limits[3] = {
		0,
		ZOMP_SPIN_DEFAULT,
		ZOMP_SPIN_ACTIVE
	};
	static struct team team;
	uint32_t size;
	uint32_t limit_index;

	/* Makes the barrier once; each run resets it for its size. */
	zomp_barrier_init(&team.bar);

	/* Runs every size under every limit. */
	for (size = 1;
	     size <= TEAM_MAX;
	     size++) {
		for (limit_index = 0;
		     limit_index < 3;
		     limit_index++)
			check_run(&team, size, limits[limit_index], ROUNDS_LONG, 0);
	}
}

/*
 * Case 2b: one member arrives late now and then.
 */
static void
case_late(void)
{
	static const uint32_t limits[3] = {
		0,
		ZOMP_SPIN_DEFAULT,
		ZOMP_SPIN_ACTIVE
	};
	static struct team team;
	uint32_t size;
	uint32_t limit_index;

	/* Makes the barrier. */
	zomp_barrier_init(&team.bar);

	/* Makes a member sleep before arriving in one round of ten: the others must block or poll. */
	for (size = 2;
	     size <= TEAM_MAX;
	     size++) {
		for (limit_index = 0;
		     limit_index < 3;
		     limit_index++)
			check_run(&team, size, limits[limit_index], ROUNDS_SHORT, 10);
	}
}

/*
 * Case 3: a team of one passes and keeps its sense.
 */
static void
case_size_one(void)
{
	struct zomp_barrier bar;
	uint32_t local_sense;
	uint32_t sense;
	uint32_t remaining;
	uint32_t index;

	/* Makes a barrier for a team of one and gets the starting sense. */
	zomp_barrier_init(&bar);
	sense = zomp_barrier_reset(&bar, 1);
	CHECK_U64(sense, 0);

	/* Passes the barrier many times, with each starting sense and each policy. */
	for (index = 0;
	     index < 8;
	     index++) {
		local_sense = index & 1u;
		zomp_barrier_wait(&bar, &local_sense, 0);
		CHECK_U64(local_sense, index & 1u);
		zomp_barrier_wait(&bar, &local_sense, ZOMP_SPIN_DEFAULT);
		CHECK_U64(local_sense, index & 1u);
		zomp_barrier_wait(&bar, &local_sense, ZOMP_SPIN_ACTIVE);
		CHECK_U64(local_sense, index & 1u);
	}

	/* Left the barrier's own words alone as well. */
	sense = atomic_load(&bar.sense);
	remaining = atomic_load(&bar.remaining);
	CHECK_U64(sense, 0);
	CHECK_U64(remaining, 1);
	CHECK_U64(bar.size, 1);
	CHECK_U64(atomic_load(&bar.sleepers), 0);
}

/*
 * Case 4: one barrier through the sizes 4, 2 and 3.
 */
static void
case_reset(void)
{
	static const uint32_t sizes[3] = {
		4,
		2,
		3
	};
	static struct team team;
	uint32_t index;

	/* Makes the barrier once. */
	zomp_barrier_init(&team.bar);

	/* Resets it for each size in turn and runs it with each policy of interest. */
	for (index = 0;
	     index < 3;
	     index++) {
		check_run(&team, sizes[index], 0, ROUNDS_SHORT, 0);
		check_run(&team, sizes[index], ZOMP_SPIN_DEFAULT, ROUNDS_SHORT, 0);
	}
}

/*
 * Case 4b: the barrier's words after init, after reset and after waits.
 */
static void
case_state(void)
{
	static struct team team;
	struct member members[3];
	uint32_t sense;
	uint32_t index;
	int error;

	/* After init: a team of one in sense 0, nobody blocked. */
	zomp_barrier_init(&team.bar);
	CHECK_U64(team.bar.size, 1);
	CHECK_U64(atomic_load(&team.bar.remaining), 1);
	CHECK_U64(atomic_load(&team.bar.sense), 0);
	CHECK_U64(atomic_load(&team.bar.sleepers), 0);

	/* After reset for 3: the size and count are 3 and the sense is kept (0). */
	sense = zomp_barrier_reset(&team.bar, 3);
	CHECK_U64(sense, 0);
	CHECK_U64(team.bar.size, 3);
	CHECK_U64(atomic_load(&team.bar.remaining), 3);
	CHECK_U64(atomic_load(&team.bar.sense), 0);

	/* Makes three members wait once each: one wait flips the sense once, to 1. */
	team.size = 3;
	team.spin_limit = ZOMP_SPIN_DEFAULT;
	team.rounds = 0;
	team.late_every = 0;
	for (index = 0;
	     index < 3;
	     index++) {
		members[index].team = &team;
		members[index].index = index;
		members[index].local_sense = sense;
		members[index].mismatches = 0;
		error = pthread_create(&members[index].thread, NULL, member_wait_once, &members[index]);
		CHECK_I64(error, 0);
	}
	for (index = 0;
	     index < 3;
	     index++) {
		error = pthread_join(members[index].thread, NULL);
		CHECK_I64(error, 0);
		CHECK_U64(members[index].local_sense, 1);
	}
	CHECK_U64(atomic_load(&team.bar.sense), 1);
	CHECK_U64(atomic_load(&team.bar.remaining), 3);
	CHECK_U64(atomic_load(&team.bar.sleepers), 0);

	/* Reset for 2 keeps the sense, 1, and reports it as the starting sense. */
	sense = zomp_barrier_reset(&team.bar, 2);
	CHECK_U64(sense, 1);
	CHECK_U64(team.bar.size, 2);
	CHECK_U64(atomic_load(&team.bar.remaining), 2);
	CHECK_U64(atomic_load(&team.bar.sense), 1);
}

/*
 * Case 4c: the spin hint returns for any iteration number.
 */
static void
case_spin_hint(void)
{
	uint32_t iteration;
	uint32_t calls;

	/* Calls it for the first 1000 iterations, which cover a few yield intervals. */
	calls = 0;
	for (iteration = 0;
	     iteration < 1000;
	     iteration++) {
		zomp_spin_hint(iteration);
		calls++;
	}

	/* Calls it at the largest iteration number, where iteration + 1 wraps to 0. */
	zomp_spin_hint(UINT32_MAX);
	calls++;

	/* Every call returned: the count is the number of calls made. */
	CHECK_U64(calls, 1001);
}
