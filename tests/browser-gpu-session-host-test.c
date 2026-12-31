/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The process's table of GPU sessions (libbrowser/gpu/session.h): the places
 * taken and given back, the sites refused after a loss, the memory the
 * sessions may hold, and four threads taking and giving at once.  The table
 * lives as long as the process, so the checks run in the order below.
 */

#include "gpu/session.h"

#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The bytes of one and of 256 MiB, 1 GiB and 2 GiB. */
#define MIB		((uint64_t)1024U * 1024U)
#define LEAST		(256U * MIB)
#define GIB		(1024U * MIB)

/* The threads that contend, the rounds of each (100,000 in all), and the places each asks for at once. */
#define THREADS		4U
#define ROUNDS		25000U
#define HELD		3U

/* The sites a refusal table holds, and the length of an origin longer than the table keeps. */
#define RECORDS		64U
#define LONG_ORIGIN	300U

static unsigned failures;

/* Which thread has each place now; written only by the holder of the place, which the sanitizer of threads watches. */
static unsigned owner[GPU_SESSIONS];

static void check(int right, const char *what);
static void test_unthreaded(void);
static void test_places(void);
static void test_refusals(void);
static void test_records(void);
static void test_memory(void);
static void test_contention(void);
static void *contend(void *argument);

/* Runs the checks and prints the count of those that failed. */
int
main(
	void)
{
	int error;

	/* Before the program gave its threads. */
	test_unthreaded();

	/* The table with its lock. */
	error = browser_threads_set(browser_threads_posix());
	check(error == 0, "the threads are given");
	test_places();
	test_refusals();
	test_records();
	test_memory();
	test_contention();

	/* The end. */
	printf("failures: %u\n", failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all held. */
	return 0;
}

/* Counts and prints a check that did not hold. */
static void
check(
	int right,
	const char *what)
{
	/* One that held says nothing. */
	if (right)
		return;

	failures++;
	printf("FAIL: %s\n", what);
}

/* Without the program's threads no place is given and nothing is counted. */
static void
test_unthreaded(
	void)
{
	struct gpu_session_place place;
	int error;
	int refused;

	error = gpu_session_take("https://a.example", &place);
	check(error == ENOTSUP, "no place without threads");
	error = gpu_memory_charge(1U);
	check(error == ENOTSUP, "no count without threads");
	gpu_session_blame("https://a.example");
	refused = gpu_session_refused("https://a.example");
	check(refused == 0, "nothing is recorded without threads");
}

/* Sixteen places are taken, the seventeenth is refused, and a given one is taken again. */
static void
test_places(
	void)
{
	struct gpu_session_place places[GPU_SESSIONS];
	struct gpu_session_place extra;
	unsigned seen;
	unsigned index;
	int error;

	seen = 0U;
	for (index = 0U; index < GPU_SESSIONS; index++) {
		error = gpu_session_take("https://a.example", &places[index]);
		check(error == 0 && places[index].index < GPU_SESSIONS, "a place is taken");
		seen |= 1U << places[index].index;
	}
	check(seen == 0xffffU, "the sixteen places differ");
	error = gpu_session_take("https://b.example", &extra);
	check(error == EBUSY, "the seventeenth is EBUSY");

	gpu_session_give(&places[3]);
	error = gpu_session_take("https://b.example", &extra);
	check(error == 0 && extra.index == places[3].index, "a given place is taken again");
	places[3] = extra;

	for (index = 0U; index < GPU_SESSIONS; index++)
		gpu_session_give(&places[index]);
}

/* The first loss refuses until a reload, the second for good. */
static void
test_refusals(
	void)
{
	static char longer[LONG_ORIGIN + 1U];
	static char sharing[LONG_ORIGIN + 1U];
	static char different[LONG_ORIGIN + 1U];
	struct gpu_session_place places[GPU_SESSIONS];
	struct gpu_session_place place;
	unsigned index;
	int error;
	int refused;

	refused = gpu_session_refused("https://site.example");
	check(refused == 0, "a new site is not refused");
	gpu_session_forgive("https://site.example");

	gpu_session_blame("https://site.example");
	refused = gpu_session_refused("https://site.example");
	check(refused == 1, "one loss refuses");
	check(gpu_session_banned("https://site.example") == 0, "one loss is not for the process's life");
	error = gpu_session_take("https://site.example", &place);
	check(error == EPERM, "a refused site gets no place");
	refused = gpu_session_refused("https://other.example");
	check(refused == 0, "another site is not refused");

	gpu_session_forgive("https://site.example");
	refused = gpu_session_refused("https://site.example");
	check(refused == 0, "a reload lifts the first refusal");
	error = gpu_session_take("https://site.example", &place);
	check(error == 0, "the site gets a place after the reload");
	gpu_session_give(&place);

	gpu_session_blame("https://site.example");
	gpu_session_forgive("https://site.example");
	refused = gpu_session_refused("https://site.example");
	check(refused == 1, "a second loss is not forgiven");
	check(gpu_session_banned("https://site.example") == 1, "two losses are for the process's life");
	check(gpu_session_banned("https://other.example") == 0, "a site that lost nothing is not banned");

	/* A refused site is told so also when no place is free. */
	for (index = 0U; index < GPU_SESSIONS; index++) {
		error = gpu_session_take("https://other.example", &places[index]);
		check(error == 0, "the places fill");
	}
	error = gpu_session_take("https://site.example", &place);
	check(error == EPERM, "EPERM comes before EBUSY");
	for (index = 0U; index < GPU_SESSIONS; index++)
		gpu_session_give(&places[index]);

	/* An origin longer than is kept refuses those that share its first 255 bytes, and no other. */
	memset(longer, 'x', LONG_ORIGIN);
	memcpy(sharing, longer, sizeof(sharing));
	sharing[260] = 'y';
	memcpy(different, longer, sizeof(different));
	different[254] = 'y';
	gpu_session_blame(longer);
	refused = gpu_session_refused(sharing);
	check(refused == 1, "a long origin refuses by its first bytes");
	refused = gpu_session_refused(different);
	check(refused == 0, "a difference within the bytes kept is another site");
}

/* The table holds 64 sites; the oldest of the first losses goes first, and then the oldest of all. */
static void
test_records(
	void)
{
	static char longer[LONG_ORIGIN + 1U];
	char origin[64];
	unsigned index;
	int refused;

	/* Two records are in use: the site refused for good and the long origin's.  62 more fill the table. */
	memset(longer, 'x', LONG_ORIGIN);
	for (index = 0U; index < RECORDS - 2U; index++) {
		snprintf(origin, sizeof(origin), "https://%u.fill.example", index);
		gpu_session_blame(origin);
	}
	refused = gpu_session_refused(longer);
	check(refused == 1, "a full table keeps every record");

	/* One more pushes out the oldest first loss, the long origin, and not the older site refused for good. */
	gpu_session_blame("https://new.example");
	refused = gpu_session_refused(longer);
	check(refused == 0, "the oldest first loss is pushed out");
	refused = gpu_session_refused("https://site.example");
	check(refused == 1, "a second loss stays");
	refused = gpu_session_refused("https://0.fill.example");
	check(refused == 1, "a later first loss stays");
	gpu_session_blame("https://newer.example");
	refused = gpu_session_refused("https://0.fill.example");
	check(refused == 0, "the next oldest first loss goes next");

	/* All lose twice: then the record blamed longest ago, the first site, goes. */
	for (index = 1U; index < RECORDS - 2U; index++) {
		snprintf(origin, sizeof(origin), "https://%u.fill.example", index);
		gpu_session_blame(origin);
	}
	gpu_session_blame("https://new.example");
	gpu_session_blame("https://newer.example");
	gpu_session_blame("https://last.example");
	refused = gpu_session_refused("https://last.example");
	check(refused == 1, "the newest is recorded in a table of second losses");
	refused = gpu_session_refused("https://site.example");
	check(refused == 0, "the oldest of all goes");
	refused = gpu_session_refused("https://1.fill.example");
	check(refused == 1, "the others stay");
}

/* The bound of the memory: 256 MiB until a heap is told, then a quarter of the heap between 256 MiB and 2 GiB, the least told. */
static void
test_memory(
	void)
{
	int error;

	error = gpu_memory_charge(LEAST);
	check(error == 0, "256 MiB fit before a heap is told");
	error = gpu_memory_charge(1U);
	check(error == ENOMEM, "and one byte more does not");
	error = gpu_memory_charge(UINT64_MAX);
	check(error == ENOMEM, "a huge size does not wrap");
	gpu_memory_credit(LEAST);

	/* The ceiling of 2 GiB. */
	gpu_memory_limit(UINT64_MAX);
	error = gpu_memory_charge(2U * GIB + 1U);
	check(error == ENOMEM, "over the ceiling");
	error = gpu_memory_charge(2U * GIB);
	check(error == 0, "the ceiling exactly");
	error = gpu_memory_charge(1U);
	check(error == ENOMEM, "over the ceiling by one");
	gpu_memory_credit(2U * GIB);

	/* A quarter of a heap of 4 GiB; a larger heap told later does not raise it. */
	gpu_memory_limit(4U * GIB);
	gpu_memory_limit(16U * GIB);
	error = gpu_memory_charge(GIB + 1U);
	check(error == ENOMEM, "over a quarter of the smaller heap");
	error = gpu_memory_charge(GIB);
	check(error == 0, "a quarter exactly");

	/* A bound lowered below what is held leaves no room, and the floor is 256 MiB. */
	gpu_memory_limit(0U);
	error = gpu_memory_charge(1U);
	check(error == ENOMEM, "nothing fits over a lowered bound");
	gpu_memory_credit(GIB);
	error = gpu_memory_charge(LEAST + 1U);
	check(error == ENOMEM, "over the floor");
	error = gpu_memory_charge(LEAST);
	check(error == 0, "the floor exactly");

	/* More given back than was charged leaves nothing held. */
	gpu_memory_credit(UINT64_MAX);
	error = gpu_memory_charge(LEAST);
	check(error == 0, "the count stops at nothing");
	gpu_memory_credit(LEAST);
}

/* Four threads take and give the places and the memory at once. */
static void
test_contention(
	void)
{
	static unsigned numbers[THREADS];
	static unsigned wrong[THREADS];
	pthread_t threads[THREADS];
	unsigned index;
	unsigned total;
	void *result;
	int error;

	for (index = 0U; index < THREADS; index++) {
		numbers[index] = index + 1U;
		pthread_create(&threads[index], NULL, contend, &numbers[index]);
	}
	total = 0U;
	for (index = 0U; index < THREADS; index++) {
		pthread_join(threads[index], &result);
		wrong[index] = (unsigned)(uintptr_t)result;
		total += wrong[index];
	}
	check(total == 0U, "no place was held by two threads and no call failed");

	/* Every charge was credited, so the whole floor fits again. */
	error = gpu_memory_charge(LEAST);
	check(error == 0, "no charge was lost");
	error = gpu_memory_charge(1U);
	check(error == ENOMEM, "no credit was lost");
	gpu_memory_credit(LEAST);
}

/* One thread's rounds; reports how many calls or places were wrong. */
static void *
contend(
	void *argument)
{
	struct gpu_session_place places[HELD];
	unsigned number;
	unsigned round;
	unsigned held;
	unsigned index;
	unsigned wrong;
	int error;

	number = *(unsigned *)argument;
	wrong = 0U;
	for (round = 0U; round < ROUNDS; round++) {
		/* As many places as there are, up to three: with four threads some are EBUSY. */
		held = 0U;
		for (index = 0U; index < HELD; index++) {
			error = gpu_session_take("https://a.example", &places[held]);
			if (error == 0) {
				owner[places[held].index] = number;
				held++;
			} else if (error != EBUSY) {
				wrong++;
			}
		}

		/* A charge that always fits, given back at once. */
		error = gpu_memory_charge(MIB);
		if (error != 0)
			wrong++;
		else
			gpu_memory_credit(MIB);

		/* Every place still ours, then given back. */
		for (index = 0U; index < held; index++) {
			if (owner[places[index].index] != number)
				wrong++;
			gpu_session_give(&places[index]);
		}
	}

	/* How many went wrong. */
	return (void *)(uintptr_t)wrong;
}
