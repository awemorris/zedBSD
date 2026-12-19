/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host's own time zone conversion, for tests/timezone-system-host-test.c
 * to compare with.  It is a file of its own so that the names of the host's
 * localtime_r and tzset are not changed here.
 */

#define _GNU_SOURCE

#include <stdlib.h>
#include <string.h>
#include <time.h>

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
