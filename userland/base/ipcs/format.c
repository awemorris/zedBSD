/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Formats the MODE and time columns of the ipcs report.
 */

#include <stdio.h>
#include <time.h>

#include "format.h"

/*
 * The number of permission classes of a mode: owner, group and other.
 * Each takes three bits, the owner's the highest, so the shift of class
 * 0, 1 and 2 is 6, 3 and 0.
 */
#define IPCS_CLASS_COUNT	3

static void format_class(char *out, char kind, uint32_t bits);

/*
 * Writes the MODE column of one facility entry.
 *
 * The first character tells a sender waiting on a full message queue and
 * the second a receiver waiting on an empty one; neither exists for the
 * other facilities.  The next nine are the owner, group and other
 * permissions (read, write or alter, and a third that is always '-'), and
 * the last is the access-method character, a space.
 */
void
ipcs_format_mode(
	char out[IPCS_MODE_SIZE],
	char kind,
	uint32_t mode,
	uint32_t send_waiters,
	uint32_t receive_waiters)
{
	int class_index;
	uint32_t class_bits;
	int shift;

	/* A message queue with a blocked sender is marked 'S'. */
	out[0] = '-';
	if (kind == 'q' && send_waiters > 0U)
		out[0] = 'S';

	/* A message queue with a blocked receiver is marked 'R'. */
	out[1] = '-';
	if (kind == 'q' && receive_waiters > 0U)
		out[1] = 'R';

	/* Writes the owner, group and other permissions in that order. */
	for (class_index = 0;
	     class_index < IPCS_CLASS_COUNT;
	     class_index++) {
		shift = 6 - (3 * class_index);
		class_bits = (mode >> shift) & 7U;
		format_class(out + 2 + (3 * class_index), kind, class_bits);
	}

	/* The access method has no extra form, so it is a space. */
	out[11] = ' ';

	/* Ends the text. */
	out[12] = '\0';
}

/*
 * Writes the time of a report column.
 *
 * Zero is the value a facility entry keeps for an operation that never
 * happened, so it is written as the text the standard gives for it.
 */
void
ipcs_format_time(
	char *out,
	size_t size,
	int64_t seconds)
{
	time_t moment;
	struct tm broken_down;
	struct tm *converted;

	/* An operation that never happened has no time to show. */
	if (seconds == 0) {
		snprintf(out, size, " no-entry");
		return;
	}

	/* Converts the seconds to the local time of day. */
	moment = (time_t)seconds;
	converted = localtime_r(&moment, &broken_down);

	/* A time the calendar cannot represent is shown as unknown. */
	if (converted == NULL) {
		snprintf(out, size, "?:??:??");
		return;
	}

	/* Writes hours, minutes and seconds. */
	snprintf(out, size, "%d:%2.2d:%2.2d", broken_down.tm_hour,
		 broken_down.tm_min, broken_down.tm_sec);
}

/* Writes the three permission characters of one class. */
static void
format_class(
	char *out,
	char kind,
	uint32_t bits)
{
	/* The read bit is shown as 'r'. */
	out[0] = '-';
	if ((bits & 4U) != 0U)
		out[0] = 'r';

	/* The write bit is shown as 'w', and as 'a' (alter) for a semaphore set. */
	out[1] = '-';
	if ((bits & 2U) != 0U) {
		if (kind == 's')
			out[1] = 'a';
		else
			out[1] = 'w';
	}

	/* The third character has no meaning for these facilities. */
	out[2] = '-';
}
