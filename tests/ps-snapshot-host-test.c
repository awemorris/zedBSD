/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the snapshot ps takes of the processes
 * (userland/base/ps/snapshot.c): it holds every process however many there
 * are, in the order given, with what was given; a failure of the source of
 * the processes or of the space gives its error and leaves nothing held.
 * The expected values are worked out from the processes the fake source
 * gives, not taken from the code.
 *
 * snapshot.c is included, not linked, so that the check can replace the
 * function that gets the space.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude -Iuserland/base/ps \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ps-snapshot-host-test.c -o <out> && <out>
 *
 * The last line is "ps-snapshot-host-test: PASS".
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PS_SNAPSHOT_SOURCE
#define PS_SNAPSHOT_SOURCE "../userland/base/ps/snapshot.c"
#endif
#include PS_SNAPSHOT_SOURCE

/* The number of checks that failed. */
static unsigned failures;

/* The number of checks made. */
static unsigned checks;

/*
 * What the fake source of the processes does: how many processes it has,
 * which call fails (0 for none) and with what, and how many calls it saw.
 */
struct fake {
	size_t total;
	size_t fail_at;
	int fail_error;
	size_t calls;
};

/* How many times the replaced realloc is to succeed before it fails (-1: never fails). */
static long realloc_budget;

static void check_number(const char *what, uint64_t actual, uint64_t expected);
static int fake_next(void *context, int32_t after, struct ps_process *out);
static int32_t fake_pid(size_t index);
static void fake_arguments(size_t index, char *out, size_t size);
static void *limited_realloc(void *old, size_t size);
static void check_taken(size_t total);
static void check_failed(const char *what, struct fake *fake, int expected_error);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	static const size_t totals[] = { 0, 1, 255, 256, 257, 511, 512, 513, 1000, 5000 };
	struct ps_snapshot snapshot;
	struct fake fake;
	size_t index;

	/* Every count around the first space and its doublings is held whole. */
	for (index = 0; index < sizeof(totals) / sizeof(totals[0]); index++)
		check_taken(totals[index]);

	/* A failure of the source gives its error and holds nothing (ASan finds a leak). */
	memset(&fake, 0, sizeof(fake));
	fake.total = 1000;
	fake.fail_error = EIO;
	fake.fail_at = 1;
	check_failed("EIO at the first", &fake, EIO);
	fake.fail_at = 256;
	check_failed("EIO at 256", &fake, EIO);
	fake.fail_at = 257;
	check_failed("EIO at 257", &fake, EIO);
	fake.fail_at = 900;
	check_failed("EIO at 900", &fake, EIO);

	/* A failure that is not ENOENT is an error even where the end would be. */
	fake.total = 10;
	fake.fail_at = 11;
	check_failed("EIO at the end", &fake, EIO);

	/* A failure to get the first space gives ENOMEM and holds nothing. */
	ps_snapshot_realloc = limited_realloc;
	memset(&fake, 0, sizeof(fake));
	fake.total = 300;
	realloc_budget = 0;
	check_failed("no first space", &fake, ENOMEM);

	/* A failure to double gives ENOMEM and holds nothing. */
	realloc_budget = 1;
	check_failed("no second space", &fake, ENOMEM);

	/* A first space and one doubling are enough for fewer than 512 processes. */
	realloc_budget = 2;
	fake.total = 400;
	check_number("one doubling: result", (uint64_t)ps_snapshot_take(&snapshot, fake_next, &fake), 0);
	check_number("one doubling: count", snapshot.count, 400);
	ps_snapshot_free(&snapshot);
	check_number("free: items", snapshot.items == NULL, 1);
	check_number("free: count", snapshot.count, 0);
	ps_snapshot_realloc = realloc;

	/* Reports the result. */
	if (failures != 0) {
		printf("ps-snapshot-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}
	printf("ps-snapshot-host-test: PASS\n");
	return 0;
}

/* Counts one check of a number, and reports it when it is wrong. */
static void
check_number(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL %s: got %llu, expected %llu\n", what, (unsigned long long)actual,
		    (unsigned long long)expected);
	}
}

/* The process ID of the index'th fake process: ascending, with gaps. */
static int32_t
fake_pid(
	size_t index)
{
	return (int32_t)(index * 3U + 2U);
}

/* The command line of the index'th fake process. */
static void
fake_arguments(
	size_t index,
	char *out,
	size_t size)
{
	snprintf(out, size, "cmd-%zu --flag", index);
}

/* The fake source: the process after a given ID, or ENOENT at the end, or the error set. */
static int
fake_next(
	void *context,
	int32_t after,
	struct ps_process *out)
{
	struct fake *fake;
	size_t index;

	fake = context;
	fake->calls++;

	/* Fails the call asked for. */
	if (fake->fail_at != 0 && fake->calls == fake->fail_at)
		return fake->fail_error;

	/* Finds the process after the ID: the first is -1, then each is the one after its predecessor. */
	if (after == -1)
		index = 0;
	else
		index = ((size_t)after - 2U) / 3U + 1U;
	if (index >= fake->total)
		return ENOENT;
	out->info.pid = fake_pid(index);
	out->info.threads = (uint32_t)index;
	fake_arguments(index, out->arguments, sizeof(out->arguments));
	return 0;
}

/* The replaced realloc: succeeds realloc_budget times, then fails. */
static void *
limited_realloc(
	void *old,
	size_t size)
{
	if (realloc_budget == 0)
		return NULL;
	if (realloc_budget > 0)
		realloc_budget--;
	return realloc(old, size);
}

/* Takes a snapshot of total processes and checks each one is held, in order, whole. */
static void
check_taken(
	size_t total)
{
	struct ps_snapshot snapshot;
	struct fake fake;
	size_t index;
	size_t wrong;
	char expected[KERN_SYSTEM_PROCESS_ARGUMENTS_MAX];
	char what[64];

	memset(&fake, 0, sizeof(fake));
	fake.total = total;
	snprintf(what, sizeof(what), "N=%zu result", total);
	check_number(what, (uint64_t)ps_snapshot_take(&snapshot, fake_next, &fake), 0);
	snprintf(what, sizeof(what), "N=%zu count", total);
	check_number(what, snapshot.count, total);

	/* Every process is what the source gave, at its place. */
	wrong = 0;
	for (index = 0; index < snapshot.count && index < total; index++) {
		fake_arguments(index, expected, sizeof(expected));
		if (snapshot.items[index].info.pid != fake_pid(index) ||
		    snapshot.items[index].info.threads != (uint32_t)index ||
		    strcmp(snapshot.items[index].arguments, expected) != 0)
			wrong++;
	}
	snprintf(what, sizeof(what), "N=%zu wrong processes", total);
	check_number(what, wrong, 0);

	/* The source was asked once for each process and once for the end. */
	snprintf(what, sizeof(what), "N=%zu calls", total);
	check_number(what, fake.calls, total + 1U);
	ps_snapshot_free(&snapshot);
}

/* Takes a snapshot that is to fail, and checks its error and that it holds nothing. */
static void
check_failed(
	const char *what,
	struct fake *fake,
	int expected_error)
{
	struct ps_snapshot snapshot;
	char name[96];

	fake->calls = 0;
	snprintf(name, sizeof(name), "%s: error", what);
	check_number(name, (uint64_t)ps_snapshot_take(&snapshot, fake_next, fake), (uint64_t)expected_error);
	snprintf(name, sizeof(name), "%s: items", what);
	check_number(name, snapshot.items == NULL, 1);
	snprintf(name, sizeof(name), "%s: count", what);
	check_number(name, snapshot.count, 0);
}
