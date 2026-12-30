/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the CPU time of a thread (include/kern/cpu-time.h).
 *
 * First the order of starts, stops and reads is checked with chosen counter
 * values: what a finished run adds, what a run under way adds, a stop with
 * no start, and a counter that reads behind the start of the run.  Then one
 * thread switches the structure in and out a million times while two others
 * read it, against a counter only the writer advances; no read may fall
 * below the one before it or pass the counter.  The structure starts just
 * below a 32-bit boundary, so that a read made of two halves of different
 * writes shows on a 32-bit build.
 *
 * sh tests/cpu-time-host-test.sh
 *
 * The last line is "cpu-time-host-test: PASS (N checks)".
 */

#include <kern/cpu-time.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

/* Where the counter and the counted time begin, just below a 32-bit boundary. */
#define TEST_BEGIN		0x00000001fffffff0ULL

/* The runs the writer makes, and the counter's steps in each run and each rest. */
#define TEST_RUNS		1000000U
#define TEST_STEPS		3U

/* The threads that read while the writer switches. */
#define TEST_READERS		2U

/*
 * What one reader saw: how many reads it made, how many went back below the
 * one before, and how many passed the counter.
 */
struct reader {
	pthread_t thread;
	uint64_t reads;
	uint64_t backward;
	uint64_t ahead;
};

/* The number of checks that failed. */
static unsigned failures;

/* The number of checks made. */
static unsigned checks;

/* The structure the writer switches and the readers read. */
static struct cpu_time shared_time;

/* The counter: only the writer advances it, by one at a time. */
static uint64_t shared_counter;

/* Set by the writer after its last run, so that the readers stop. */
static int writer_done;

static void check_value(const char *name, uint64_t got, uint64_t expected);
static uint64_t counter_step(void);
static void test_order(void);
static void test_parallel(void);
static void *write_runs(void *argument);
static void *read_runs(void *argument);

/*
 * Runs every check and reports the result.
 */
int
main(void)
{
	/* The values one thread at a time sees. */
	test_order();

	/* The values readers see while a writer switches. */
	test_parallel();

	/* Reports a failure of any check. */
	if (failures != 0U) {
		printf("cpu-time-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("cpu-time-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Counts a check and reports a value that differs. */
static void
check_value(
	const char *name,
	uint64_t got,
	uint64_t expected)
{
	checks++;

	/* Says which check saw what. */
	if (got != expected) {
		printf("FAIL %s: %llu, expected %llu\n", name, (unsigned long long)got, (unsigned long long)expected);
		failures++;
	}
}

/* Advances the shared counter by one step and reports its new value. */
static uint64_t
counter_step(void)
{
	uint64_t value;

	/* Only the writer adds, after the writes the value follows. */
	value = __atomic_add_fetch(&shared_counter, 1U, __ATOMIC_RELEASE);

	/* Reports the counter now. */
	return value;
}

/* Checks the values of starts, stops and reads at chosen counter values. */
static void
test_order(void)
{
	struct cpu_time time = { 0, 0, 0, 0 };
	struct cpu_time unstarted = { 0, 0, 0, 0 };
	struct cpu_time behind = { 0, 0, 0, 0 };
	uint64_t value;

	/* A run under way counts up to now. */
	cpu_time_start(&time, 100U);
	value = cpu_time_read(&time, 150U);
	check_value("read of a run under way", value, 50U);

	/* A finished run counts to its stop, whatever the later counter. */
	cpu_time_stop(&time, 160U);
	value = cpu_time_read(&time, 999U);
	check_value("read after a stop", value, 60U);

	/* The next run adds to the finished one. */
	cpu_time_start(&time, 1000U);
	cpu_time_stop(&time, 1010U);
	value = cpu_time_read(&time, 2000U);
	check_value("read after two runs", value, 70U);

	/* A stop with no start adds nothing. */
	cpu_time_stop(&unstarted, 500U);
	value = cpu_time_read(&unstarted, 900U);
	check_value("stop with no start", value, 0U);

	/* A counter behind the start adds nothing, in a read and in a stop. */
	cpu_time_start(&behind, 300U);
	value = cpu_time_read(&behind, 200U);
	check_value("read behind the start", value, 0U);
	cpu_time_stop(&behind, 200U);
	value = cpu_time_read(&behind, 400U);
	check_value("stop behind the start", value, 0U);
}

/* Switches one structure in and out while two threads read it. */
static void
test_parallel(void)
{
	struct reader readers[TEST_READERS];
	pthread_t writer;
	uint64_t value;
	uint64_t expected;
	unsigned index;
	int error;

	/* The structure and the counter begin at the same value. */
	shared_counter = TEST_BEGIN;
	shared_time.counts = TEST_BEGIN;
	shared_time.since = TEST_BEGIN;

	/* Starts the readers before the writer, so that they watch from the first run. */
	for (index = 0U; index < TEST_READERS; index++) {
		readers[index].reads = 0U;
		readers[index].backward = 0U;
		readers[index].ahead = 0U;
		error = pthread_create(&readers[index].thread, NULL, read_runs, &readers[index]);
		check_value("reader created", (uint64_t)error, 0U);
	}

	/* Runs the writer and waits for every thread. */
	error = pthread_create(&writer, NULL, write_runs, NULL);
	check_value("writer created", (uint64_t)error, 0U);
	error = pthread_join(writer, NULL);
	check_value("writer joined", (uint64_t)error, 0U);
	for (index = 0U; index < TEST_READERS; index++) {
		error = pthread_join(readers[index].thread, NULL);
		check_value("reader joined", (uint64_t)error, 0U);
	}

	/* No reader may have seen the time go back or pass the counter. */
	for (index = 0U; index < TEST_READERS; index++) {
		check_value("reads that went back", readers[index].backward, 0U);
		check_value("reads past the counter", readers[index].ahead, 0U);
		if (readers[index].reads == 0U)
			printf("FAIL reader %u made no read\n", index);
		check_value("reader read", (uint64_t)(readers[index].reads != 0U), 1U);
	}

	/* Every run counted its steps. */
	expected = TEST_BEGIN + (uint64_t)TEST_RUNS * TEST_STEPS;
	value = cpu_time_read(&shared_time, shared_counter);
	check_value("time after every run", value, expected);
}

/*
 * The writer: a rest and a run of the same length, over and over.  A run
 * stops at the counter's value then, before the counter moves again, as a
 * CPU reads the counter once when it switches.
 */
static void *
write_runs(
	void *argument)
{
	uint64_t now;
	unsigned run;
	unsigned step;

	(void)argument;

	/* Makes every run, with a rest before it. */
	for (run = 0U; run < TEST_RUNS; run++) {
		now = 0U;
		for (step = 0U; step < TEST_STEPS; step++)
			now = counter_step();

		cpu_time_start(&shared_time, now);
		for (step = 0U; step < TEST_STEPS; step++)
			now = counter_step();

		cpu_time_stop(&shared_time, now);
	}

	/* Tells the readers to stop. */
	__atomic_store_n(&writer_done, 1, __ATOMIC_RELEASE);

	return NULL;
}

/* A reader: reads until the writer is done, and counts what was wrong. */
static void *
read_runs(
	void *argument)
{
	struct reader *reader;
	uint64_t previous;
	uint64_t now;
	uint64_t value;
	uint64_t after;
	int done;

	reader = argument;
	previous = 0U;

	/* Reads once more after the writer is done, then stops. */
	do {
		done = __atomic_load_n(&writer_done, __ATOMIC_ACQUIRE);
		now = __atomic_load_n(&shared_counter, __ATOMIC_ACQUIRE);
		value = cpu_time_read(&shared_time, now);
		after = __atomic_load_n(&shared_counter, __ATOMIC_ACQUIRE);
		reader->reads++;
		if (value < previous)
			reader->backward++;
		if (value > after)
			reader->ahead++;
		previous = value;
	} while (done == 0);

	return NULL;
}
