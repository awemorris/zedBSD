/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host's own time zone conversion, for tests/timezone-system-host-test.c
 * to compare with.  It is a file of its own so that the names of the host's
 * localtime_r, mktime and tzset are not changed here.
 */

#define _GNU_SOURCE

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Whether getenv answers TZ from thread_tz, and what it answers then. */
static int thread_mode;
static const char *volatile thread_tz;

/*
 * Gives the offset east of UTC, the abbreviation and the daylight flag the
 * host has for a time in the zone of the given name.
 */
int
ref_zone(
	const char *name,
	time_t when,
	long *offset,
	char *abbr,
	int *isdst)
{
	struct tm result;

	setenv("TZ", name, 1);
	tzset();
	memset(&result, 0, sizeof(result));
	localtime_r(&when, &result);
	*offset = result.tm_gmtoff;
	strcpy(abbr, result.tm_zone);
	*isdst = result.tm_isdst;
	return 0;
}

/* Makes the host's zone the one of the given name, until the next call. */
void
ref_select(
	const char *name)
{
	setenv("TZ", name, 1);
	tzset();
}

/* Gives what the host's zone has for a time, without selecting the zone again. */
void
ref_local(
	time_t when,
	long *offset,
	char *abbr,
	int *isdst)
{
	struct tm result;

	memset(&result, 0, sizeof(result));
	localtime_r(&when, &result);
	*offset = result.tm_gmtoff;
	strcpy(abbr, result.tm_zone);
	*isdst = result.tm_isdst;
}

/* The host's mktime of a copy of a broken-down time. */
time_t
ref_mktime(
	const struct tm *value)
{
	struct tm copy;

	copy = *value;
	return mktime(&copy);
}

/*
 * The getenv of the cut-out functions.  In thread mode TZ is answered from a
 * pointer that a test thread swaps, so that no host environment is written
 * while another thread reads it.
 */
char *
ref_getenv(
	const char *name)
{
	if (thread_mode && strcmp(name, "TZ") == 0)
		return (char *)__atomic_load_n(&thread_tz, __ATOMIC_ACQUIRE);
	return getenv(name);
}

/* Turns thread mode on with a TZ value, or changes the value; NULL turns it off. */
void
ref_thread_tz(
	const char *value)
{
	if (value == NULL) {
		thread_mode = 0;
		return;
	}
	__atomic_store_n(&thread_tz, value, __ATOMIC_RELEASE);
	thread_mode = 1;
}
