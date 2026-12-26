/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the C library files share about the time zone state kept in posix.c.
 */

#ifndef ZEDBSD_LIBC_TIMEZONE_INTERNAL_H
#define ZEDBSD_LIBC_TIMEZONE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/*
 * Brings the time zone up to date with TZ and copies the names of the
 * standard and the daylight zone into two buffers of the given size, under
 * the lock that tzset takes.  Reading tzname directly would race with a
 * tzset of another thread.
 */
void __libc_timezone_names(char *standard, char *daylight, size_t size);

/*
 * Converts a time for a line of the system log: as localtime_r does, but a
 * set-user-ID or set-group-ID program gets the system's zone whatever TZ is.
 */
struct tm *__libc_timezone_log_localtime(const time_t *value, struct tm *result);

/*
 * One kind of local time a zone has had: the offset east of UTC, the
 * abbreviation (an offset into __libc_tz_text) and whether it is daylight
 * saving time.
 */
struct zed_tz_kind {
	int32_t east;
	uint16_t abbr;
	uint8_t isdst;
	uint8_t reserved;
};

/*
 * One zone of the table.  From the epoch until the first of its changes
 * (the count changes that start at first in __libc_tz_instant) the kind
 * first_kind holds; each change leads to the kind that __libc_tz_change
 * names; from rule_from on, the POSIX TZ string at offset rule of
 * __libc_tz_text governs.  rule_std and rule_dst are the offsets of its
 * two abbreviations (the same offset when the zone has no daylight saving
 * time), as strings that stay valid for the whole run.
 */
struct zed_tz_zone {
	uint32_t rule_from;
	uint16_t first;
	uint16_t count;
	uint16_t rule;
	uint16_t rule_std;
	uint16_t rule_dst;
	uint8_t first_kind;
	uint8_t reserved;
};

/*
 * One name a zone is asked for by (an alias is a name too): the offset of
 * the name in __libc_tz_text and the index of the zone it stands for.
 */
struct zed_tz_name {
	uint16_t name;
	uint16_t zone;
};

/*
 * The generated tables of timezone-data.c.  Every offset is into
 * __libc_tz_text.  __libc_tz_name is sorted by the byte order of the names.
 */
extern const char __libc_tz_text[];
extern const struct zed_tz_kind __libc_tz_kind[];
extern const uint32_t __libc_tz_instant[];
extern const uint8_t __libc_tz_change[];
extern const struct zed_tz_zone __libc_tz_zone[];
extern const struct zed_tz_name __libc_tz_name[];
extern const unsigned int __libc_tz_zone_count;
extern const unsigned int __libc_tz_name_count;

#endif
