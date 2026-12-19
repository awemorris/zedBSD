/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names of the time zones the system offers and the POSIX TZ text of
 * each.  There is no time zone database in the system yet, so a zone given
 * by name (Asia/Tokyo) is resolved here to the rule text that the TZ parser
 * of posix.c reads.  Each text is the footer of the zone's file in tzdata
 * 2026f, which is the rule the zone follows from now on.
 */

#include <stddef.h>
#include <string.h>

#include "timezone-internal.h"

/* One zone of the table: its name and its POSIX TZ text. */
struct timezone_entry {
	const char *name;
	const char *text;
};

/*
 * The zones that can be resolved by name, for the whole run.  The 30 zones
 * Settings offers and Etc/UTC.  A name that is not here is not a zone of
 * this system.
 */
static const struct timezone_entry timezone_table[] = {
	{ "Asia/Tokyo", "JST-9" },
	{ "Asia/Seoul", "KST-9" },
	{ "Asia/Shanghai", "CST-8" },
	{ "Asia/Taipei", "CST-8" },
	{ "Asia/Hong_Kong", "HKT-8" },
	{ "Asia/Singapore", "<+08>-8" },
	{ "Asia/Bangkok", "<+07>-7" },
	{ "Asia/Kolkata", "IST-5:30" },
	{ "Asia/Dubai", "<+04>-4" },
	{ "Europe/London", "GMT0BST,M3.5.0/1,M10.5.0" },
	{ "Europe/Paris", "CET-1CEST,M3.5.0,M10.5.0/3" },
	{ "Europe/Berlin", "CET-1CEST,M3.5.0,M10.5.0/3" },
	{ "Europe/Madrid", "CET-1CEST,M3.5.0,M10.5.0/3" },
	{ "Europe/Rome", "CET-1CEST,M3.5.0,M10.5.0/3" },
	{ "Europe/Moscow", "MSK-3" },
	{ "America/New_York", "EST5EDT,M3.2.0,M11.1.0" },
	{ "America/Chicago", "CST6CDT,M3.2.0,M11.1.0" },
	{ "America/Denver", "MST7MDT,M3.2.0,M11.1.0" },
	{ "America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0" },
	{ "America/Anchorage", "AKST9AKDT,M3.2.0,M11.1.0" },
	{ "Pacific/Honolulu", "HST10" },
	{ "America/Toronto", "EST5EDT,M3.2.0,M11.1.0" },
	{ "America/Mexico_City", "CST6" },
	{ "America/Sao_Paulo", "<-03>3" },
	{ "Australia/Sydney", "AEST-10AEDT,M10.1.0,M4.1.0/3" },
	{ "Australia/Perth", "AWST-8" },
	{ "Pacific/Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3" },
	{ "Africa/Cairo", "EET-2EEST,M4.5.5/0,M10.5.4/24" },
	{ "Africa/Johannesburg", "SAST-2" },
	{ "UTC", "UTC0" },
	{ "Etc/UTC", "UTC0" },
};

/*
 * Tells the POSIX TZ text of a zone by its name: the text, or NULL when the
 * name is not in the table.  The name must match exactly.
 */
const char *
__libc_timezone_lookup(
	const char *name)
{
	size_t i;

	/* Compares the name with each zone of the table. */
	for (i = 0; i < sizeof(timezone_table) / sizeof(timezone_table[0]); i++) {
		/* Handles a name that is the zone asked for. */
		if (strcmp(timezone_table[i].name, name) == 0)
			return timezone_table[i].text;
	}

	/* Returns that the name is not a zone of the table. */
	return NULL;
}
