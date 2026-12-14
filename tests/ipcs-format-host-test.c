/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the ipcs report's text (userland/base/ipcs/format.c):
 * the MODE column of each facility and the time columns, against the
 * forms the ipcs utility's STDOUT section gives.  The expected strings
 * are worked out from that section, not taken from the program.
 *
 * cc -std=c11 -Wall -Wextra -Werror \
 *    tests/ipcs-format-host-test.c userland/base/ipcs/format.c \
 *    -D_POSIX_C_SOURCE=200809L -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../userland/base/ipcs/format.h"

/* How many checks have failed. */
static int failures;

static void check_mode(const char *what, char kind, uint32_t mode, uint32_t send_waiters, uint32_t receive_waiters, const char *expected);
static void check_time(const char *what, int64_t seconds, const char *expected);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	/* The times are shown in the local zone, so the check fixes it. */
	setenv("TZ", "UTC0", 1);
	tzset();

	/* A message queue with a blocked sender shows 'S'. */
	check_mode("queue, sender waiting", 'q', 0640U, 1U, 0U, "S-rw-r----- ");

	/* A message queue with a blocked receiver shows 'R'. */
	check_mode("queue, receiver waiting", 'q', 0600U, 0U, 2U, "-Rrw------- ");

	/* A semaphore set shows 'a' (alter) where the others show 'w'. */
	check_mode("semaphore set", 's', 0660U, 0U, 0U, "--ra-ra---- ");

	/* A shared memory segment does not look at the waiters. */
	check_mode("shared memory ignores waiters", 'm', 0644U, 5U, 5U, "--rw-r--r-- ");

	/* A time of zero is the entry for an operation that never happened. */
	check_time("zero time", 0, " no-entry");

	/* A time shows hours without a leading zero, then minutes and seconds. */
	check_time("one hour two minutes three seconds", 3723, "1:02:03");

	/* The last second of a day shows the largest of each field. */
	check_time("last second of the day", 86399, "23:59:59");

	/* Reports the result of the checks. */
	if (failures != 0) {
		printf("FAIL: %d check(s) failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/* Checks the MODE text of one case. */
static void
check_mode(
	const char *what,
	char kind,
	uint32_t mode,
	uint32_t send_waiters,
	uint32_t receive_waiters,
	const char *expected)
{
	char out[IPCS_MODE_SIZE];
	int difference;

	/* Asks for the MODE text. */
	memset(out, 'x', sizeof(out));
	ipcs_format_mode(out, kind, mode, send_waiters, receive_waiters);

	/* Compares the text with the expected one. */
	difference = strcmp(out, expected);
	if (difference != 0) {
		printf("FAIL: %s: got \"%s\", want \"%s\"\n", what, out, expected);
		failures++;
	}
}

/* Checks the time text of one case. */
static void
check_time(
	const char *what,
	int64_t seconds,
	const char *expected)
{
	char out[32];
	int difference;

	/* Asks for the time text. */
	memset(out, 'x', sizeof(out));
	ipcs_format_time(out, sizeof(out), seconds);

	/* Compares the text with the expected one. */
	difference = strcmp(out, expected);
	if (difference != 0) {
		printf("FAIL: %s: got \"%s\", want \"%s\"\n", what, out, expected);
		failures++;
	}
}
