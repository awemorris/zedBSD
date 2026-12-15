/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/fatal-guard.h: which CPU owns a fatal stop.
 *
 * The first CPU to take the guard owns the stop; the same CPU coming back
 * is handed over again up to a limit and then only halts; any other CPU
 * halts at once.  A CPU whose value is not known never counts as the owner
 * again, and no value can make the stored owner 0, which means untaken.
 * G1 to G9 run on one thread.  G10 starts four threads on a guard
 * together, many times, and requires that exactly one of them wins each
 * time.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude -pthread \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/hal-fatal-guard-host-test.c -o build/hal-fatal-guard-host-test && \
 *     ./build/hal-fatal-guard-host-test
 *
 * The last line is "PASS" or "FAIL".  The expected values follow from the
 * rules in the header: the stored owner is the CPU value plus one, the
 * unknown value is UINT_MAX - 1, and the limit of AGAIN entries is 4.
 */

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../src/hal/fatal-guard.h"

/* How many threads race for the guard in G10. */
#define RACE_THREADS 4

/* How many rounds G10 runs. */
#define RACE_ROUNDS 200000

/* The longest G10 may take, in seconds. */
#define RACE_SECONDS 120

/*
 * What the racing threads share.
 *
 * round is the number of the round the main thread has released; a thread
 * runs round N when it sees round == N.  done counts the threads that have
 * finished the round.  entry holds what each thread's enter() reported.
 */
struct race_state {
	struct hal_fatal_guard guard;
	volatile unsigned round;
	volatile unsigned done;
	volatile unsigned stop;
	enum hal_fatal_entry entry[RACE_THREADS];
};

/* What one racing thread is told when it starts. */
struct race_thread {
	struct race_state *state;
	unsigned index;
};

static void expect(int condition, const char *what);
static void test_new_guard(void);
static void test_same_cpu_again(void);
static void test_cpu_zero_is_not_untaken(void);
static void test_largest_known_value(void);
static void test_other_owner_value(void);
static void test_unknown_cpu(void);
static void test_value_above_unknown(void);
static void test_again_limit(void);
static void test_entered_twice(void);
static void test_race(void);
static void *race_thread_main(void *argument);

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_new_guard();
	test_same_cpu_again();
	test_cpu_zero_is_not_untaken();
	test_largest_known_value();
	test_other_owner_value();
	test_unknown_cpu();
	test_value_above_unknown();
	test_again_limit();
	test_entered_twice();
	test_race();

	/* Reports the outcome on the last line. */
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/*
 * Counts a check that did not hold.
 */
static void
expect(
	int condition,
	const char *what)
{
	if (condition)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/*
 * G1: a new guard has not handed over; the mark turns it on.
 */
static void
test_new_guard(void)
{
	struct hal_fatal_guard guard;

	/* Storage of static duration starts at zero; this is the same state. */
	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_hands_over(&guard) == 0, "G1 a new guard does not hand over");

	/* The boot CPU marks that kernel_entry() is about to be called. */
	hal_fatal_guard_kernel_entered(&guard);
	expect(hal_fatal_guard_hands_over(&guard) == 1, "G1 the mark makes it hand over");
}

/*
 * G2: the first entry owns the guard; the same value is handed over again;
 * another value halts and leaves the guard as it was.
 */
static void
test_same_cpu_again(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, 0U) == HAL_FATAL_ENTRY_FIRST, "G2 CPU 0 is first");
	expect(guard.owner == 1U, "G2 the owner is stored plus one");
	expect(guard.again == 0U, "G2 the first entry does not count as again");

	expect(hal_fatal_guard_enter(&guard, 0U) == HAL_FATAL_ENTRY_AGAIN, "G2 CPU 0 again is AGAIN");
	expect(guard.owner == 1U, "G2 AGAIN leaves the owner");
	expect(guard.again == 1U, "G2 AGAIN counts one");

	expect(hal_fatal_guard_enter(&guard, 3U) == HAL_FATAL_ENTRY_OTHER, "G2 CPU 3 is OTHER");
	expect(guard.owner == 1U, "G2 OTHER leaves the owner");
	expect(guard.again == 1U, "G2 OTHER leaves the count");
}

/*
 * G3: CPU 0 is not taken for "untaken" when another CPU owns the guard.
 */
static void
test_cpu_zero_is_not_untaken(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, 5U) == HAL_FATAL_ENTRY_FIRST, "G3 CPU 5 is first");
	expect(guard.owner == 6U, "G3 the owner is 6");

	expect(hal_fatal_guard_enter(&guard, 0U) == HAL_FATAL_ENTRY_OTHER, "G3 CPU 0 is OTHER");
	expect(guard.owner == 6U, "G3 a losing entry leaves the owner");
}

/*
 * G4: the largest value that is not the unknown one still works as a name.
 */
static void
test_largest_known_value(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, UINT_MAX - 2U) == HAL_FATAL_ENTRY_FIRST, "G4 the largest known value is first");
	expect(guard.owner == UINT_MAX - 1U, "G4 the owner is the value plus one");

	expect(hal_fatal_guard_enter(&guard, UINT_MAX - 2U) == HAL_FATAL_ENTRY_AGAIN, "G4 it is the owner again");
}

/*
 * G5: a guard owned by value 6 (stored 7) is the owner's only.
 */
static void
test_other_owner_value(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 7U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, 6U) == HAL_FATAL_ENTRY_AGAIN, "G5 value 6 owns a guard stored as 7");
	expect(hal_fatal_guard_enter(&guard, 7U) == HAL_FATAL_ENTRY_OTHER, "G5 value 7 does not");
}

/*
 * G6: the unknown CPU can own the stop but is never the owner again.
 */
static void
test_unknown_cpu(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, HAL_FATAL_GUARD_CPU_UNKNOWN) == HAL_FATAL_ENTRY_FIRST, "G6 the unknown CPU is first");
	expect(guard.owner == UINT_MAX, "G6 the owner is not 0");

	expect(hal_fatal_guard_enter(&guard, HAL_FATAL_GUARD_CPU_UNKNOWN) == HAL_FATAL_ENTRY_OTHER, "G6 the unknown CPU again is OTHER");
	expect(hal_fatal_guard_enter(&guard, UINT_MAX) == HAL_FATAL_ENTRY_OTHER, "G6 a value above it is OTHER");
	expect(hal_fatal_guard_enter(&guard, 0U) == HAL_FATAL_ENTRY_OTHER, "G6 CPU 0 is OTHER");
	expect(guard.again == 0U, "G6 nothing was counted");
}

/*
 * G7: UINT_MAX is the unknown value; adding one to it must not make the
 * guard look untaken.
 */
static void
test_value_above_unknown(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, UINT_MAX) == HAL_FATAL_ENTRY_FIRST, "G7 UINT_MAX is first");
	expect(guard.owner == UINT_MAX, "G7 the owner is the unknown value plus one");

	expect(hal_fatal_guard_enter(&guard, 4U) == HAL_FATAL_ENTRY_OTHER, "G7 the guard stays taken");
}

/*
 * G8: the owner is handed over again four times and then only halts.
 */
static void
test_again_limit(void)
{
	struct hal_fatal_guard guard;
	unsigned entry_number;

	guard.owner = 0U;
	guard.again = 0U;
	guard.kernel_ready = 0U;

	expect(hal_fatal_guard_enter(&guard, 2U) == HAL_FATAL_ENTRY_FIRST, "G8 CPU 2 is first");

	/* Four more entries by the owner are handed over, counted 1 to 4. */
	for (entry_number = 1U; entry_number <= 4U; entry_number++) {
		expect(hal_fatal_guard_enter(&guard, 2U) == HAL_FATAL_ENTRY_AGAIN, "G8 an entry within the limit is AGAIN");
		expect(guard.again == entry_number, "G8 the count follows the entries");
	}

	/* The fifth and sixth entries only halt, and the count stays. */
	expect(hal_fatal_guard_enter(&guard, 2U) == HAL_FATAL_ENTRY_HALT, "G8 the fifth entry halts");
	expect(guard.again == 4U, "G8 HALT leaves the count at the limit");
	expect(hal_fatal_guard_enter(&guard, 2U) == HAL_FATAL_ENTRY_HALT, "G8 the sixth entry halts");
	expect(guard.again == 4U, "G8 the count stays at the limit");

	/* Another CPU still halts as OTHER. */
	expect(hal_fatal_guard_enter(&guard, 9U) == HAL_FATAL_ENTRY_OTHER, "G8 another CPU is OTHER");
}

/*
 * G9: the mark is idempotent and reading it changes nothing.
 */
static void
test_entered_twice(void)
{
	struct hal_fatal_guard guard;

	guard.owner = 3U;
	guard.again = 2U;
	guard.kernel_ready = 0U;

	hal_fatal_guard_kernel_entered(&guard);
	hal_fatal_guard_kernel_entered(&guard);
	expect(hal_fatal_guard_hands_over(&guard) == 1, "G9 marking twice still hands over");
	expect(hal_fatal_guard_hands_over(&guard) == 1, "G9 reading does not clear the mark");
	expect(guard.owner == 3U, "G9 the mark and the read leave the owner");
	expect(guard.again == 2U, "G9 the mark and the read leave the count");
}

/*
 * G10: four threads take the guard together, many times; one wins each time.
 */
static void
test_race(void)
{
	struct race_state state;
	struct race_thread threads[RACE_THREADS];
	pthread_t handles[RACE_THREADS];
	unsigned round;
	unsigned index;
	unsigned winners;
	unsigned others;
	unsigned winner_index;
	unsigned bad_rounds;
	time_t started;
	time_t now;
	int created;
	int error;

	/* Sets up the shared state: an untaken guard and nothing released. */
	state.guard.owner = 0U;
	state.guard.again = 0U;
	state.guard.kernel_ready = 0U;
	state.round = 0U;
	state.done = 0U;
	state.stop = 0U;
	for (index = 0U; index < RACE_THREADS; index++)
		state.entry[index] = HAL_FATAL_ENTRY_HALT;

	/* Starts the racing threads; each waits for round 1. */
	created = 0;
	for (index = 0U; index < RACE_THREADS; index++) {
		threads[index].state = &state;
		threads[index].index = index;
		error = pthread_create(&handles[index], NULL, race_thread_main, &threads[index]);
		if (error != 0) {
			expect(0, "G10 a thread could not be started");
			break;
		}
		created++;
	}
	if (created != RACE_THREADS) {
		/* Frees the threads that did start. */
		__atomic_store_n(&state.stop, 1U, __ATOMIC_RELEASE);
		for (index = 0U; index < (unsigned)created; index++)
			pthread_join(handles[index], NULL);
		return;
	}

	/* Runs the rounds: reset, release all four at once, wait for all four, check. */
	bad_rounds = 0U;
	started = time(NULL);
	for (round = 1U; round <= RACE_ROUNDS; round++) {
		/* Leaves the guard untaken for this round. */
		state.guard.owner = 0U;
		__atomic_store_n(&state.done, 0U, __ATOMIC_RELEASE);

		/* Lets every thread go. */
		__atomic_store_n(&state.round, round, __ATOMIC_RELEASE);

		/* Waits until every thread has reported. */
		while (__atomic_load_n(&state.done, __ATOMIC_ACQUIRE) != RACE_THREADS)
			;

		/* Counts the winners; exactly one thread may be first. */
		winners = 0U;
		others = 0U;
		winner_index = 0U;
		for (index = 0U; index < RACE_THREADS; index++) {
			if (state.entry[index] == HAL_FATAL_ENTRY_FIRST) {
				winners++;
				winner_index = index;
			} else if (state.entry[index] == HAL_FATAL_ENTRY_OTHER) {
				others++;
			}
		}
		if (winners != 1U || others != RACE_THREADS - 1U) {
			bad_rounds++;
			continue;
		}

		/* The guard must name the winner. */
		if (state.guard.owner != 10U + winner_index + 1U) {
			bad_rounds++;
			continue;
		}

		/* Keeps G10 within its time limit. */
		if ((round % 4096U) == 0U) {
			now = time(NULL);
			if (now - started > RACE_SECONDS) {
				expect(0, "G10 ran out of time");
				break;
			}
		}
	}
	expect(bad_rounds == 0U, "G10 exactly one thread wins every round");
	if (bad_rounds != 0U)
		printf("G10: %u of %u rounds had no single winner\n", bad_rounds, (unsigned)RACE_ROUNDS);

	/* Stops the threads and waits for them. */
	__atomic_store_n(&state.stop, 1U, __ATOMIC_RELEASE);
	__atomic_store_n(&state.round, RACE_ROUNDS + 1U, __ATOMIC_RELEASE);
	for (index = 0U; index < RACE_THREADS; index++)
		pthread_join(handles[index], NULL);
}

/*
 * One racing thread: takes the guard as CPU 10 + index in every round.
 */
static void *
race_thread_main(
	void *argument)
{
	struct race_thread *thread;
	struct race_state *state;
	unsigned seen;
	unsigned round;
	enum hal_fatal_entry entry;

	thread = (struct race_thread *)argument;
	state = thread->state;
	seen = 0U;

	/* Takes part in every round until told to stop. */
	for (;;) {
		/* Waits for the main thread to release the next round. */
		do {
			round = __atomic_load_n(&state->round, __ATOMIC_ACQUIRE);
			if (__atomic_load_n(&state->stop, __ATOMIC_ACQUIRE) != 0U)
				return NULL;
		} while (round == seen);
		seen = round;

		/* Takes the guard and records what it was told. */
		entry = hal_fatal_guard_enter(&state->guard, 10U + thread->index);
		state->entry[thread->index] = entry;

		/* Tells the main thread this thread is done with the round. */
		(void)__atomic_add_fetch(&state->done, 1U, __ATOMIC_RELEASE);
	}
}
