/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the time of the long format of ls (ls_time of
 * userland/base/ls/main.c).
 *
 * The function is cut out of main.c and compiled here, with its call of
 * time() replaced by a fixed clock.  The host's localtime_r stands in for
 * the zedBSD one.  The test checks that the time is shown in the zone of TZ:
 * UTC and Asia/Tokyo for a recent and an old time, across the date line of
 * the zone, before 1970, and America/New_York in summer time and winter time.
 *
 * Build and run with tests/ls-time-host-test.sh.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LS_RECENT_SECONDS 15552000

static time_t fixed_now;

static time_t
test_time(
	time_t *where)
{
	if (where != NULL)
		*where = fixed_now;
	return fixed_now;
}

#define time test_time
#include LS_TIME_CUT_INC
#undef time

static int failures;

/* Shows one time in a zone and compares it with the expected text. */
static void
check(
	const char *zone,
	time_t value,
	time_t now,
	const char *expected)
{
	char out[32];

	setenv("TZ", zone, 1);
	tzset();
	fixed_now = now;
	memset(out, '?', sizeof(out));
	ls_time(value, out);
	if (strcmp(out, expected) != 0) {
		printf("FAIL TZ=%s time=%lld: got \"%s\", want \"%s\"\n", zone, (long long)value, out, expected);
		failures++;
	}
}

int
main(void)
{
	/* 2025-12-19 09:28 UTC, as the time and as now: the hour and minute are shown. */
	check("UTC", 1766136480, 1766136480, "Dec 19 09:28");
	check("Asia/Tokyo", 1766136480, 1766136480, "Dec 19 18:28");
	check("America/New_York", 1766136480, 1766136480, "Dec 19 04:28");

	/* 2025-07-04 03:30 UTC: the day before in New York, in summer time. */
	check("UTC", 1751599800, 1751599800, "Jul  4 03:30");
	check("America/New_York", 1751599800, 1751599800, "Jul  3 23:30");

	/* 2019-12-31 20:00 UTC, an old time: the year, and the next year in Tokyo. */
	check("UTC", 1577822400, 1766136480, "Dec 31  2019");
	check("Asia/Tokyo", 1577822400, 1766136480, "Jan  1  2020");

	/* 1969-12-31 23:00 UTC, before the epoch. */
	check("UTC", -3600, 1766136480, "Dec 31  1969");
	check("Asia/Tokyo", -3600, 1766136480, "Jan  1  1970");

	/* A time more than an hour ahead is not recent. */
	check("Asia/Tokyo", 1766136480 + 7200, 1766136480, "Dec 19  2025");

	/* A zone that is empty is UTC. */
	check("", 1766136480, 1766136480, "Dec 19 09:28");

	if (failures == 0)
		printf("ls-time-host-test: PASS\n");
	else
		printf("ls-time-host-test: FAIL (%d)\n", failures);
	return failures == 0 ? 0 : 1;
}
