/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ISO C and XSI time additions.
 */

#include <time.h>

/*
 * Reads the current time of a clock into a timespec.
 *
 * Only TIME_UTC is known; it is read from the real-time clock.
 */
int
timespec_get(
	struct timespec *time,
	int base)
{
	int error;

	/* Refuses a time base other than UTC. */
	if (base != TIME_UTC)
		return 0;

	/* Reads the real-time clock. */
	error = clock_gettime(CLOCK_REALTIME, time);
	if (error != 0)
		return 0;

	/* Succeeded: the base that was read. */
	return base;
}
