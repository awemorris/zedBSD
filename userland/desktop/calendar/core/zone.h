/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's time zone lookup and civil-time conversion (zone.c).
 *
 * Knows the built-in IANA time zones, Windows time zone names, the system's
 * current time zone, and custom zones built from iCalendar VTIMEZONE
 * observances.  Depends only on the C library.
 */

#ifndef CALENDAR_CORE_ZONE_H
#define CALENDAR_CORE_ZONE_H

#include <stddef.h>
#include <stdint.h>

/*
 * How a local clock reading maps to a UTC instant in a time zone: once in
 * ordinary time, skipped when the clock jumps forward, or shown twice when
 * the clock moves back.
 */
#define CE_CLOCK_ONCE 0U
#define CE_CLOCK_SKIPPED 1U
#define CE_CLOCK_TWICE 2U

/*
 * A wall-clock date and time reading without an offset or zone attached.
 */
struct ce_time {
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
};

/*
 * An opaque time zone handle.  Built-in zones and the system zone stay valid
 * for the whole run; zones created by ce_zone_new are owned by the caller
 * and released with ce_zone_free.
 */
struct ce_zone;

/*
 * One STANDARD or DAYLIGHT observance used to construct a custom time zone
 * with ce_zone_new.  from and to are offsets east of UTC in seconds; rule is
 * an RRULE value string or NULL.
 */
struct ce_observance {
	int daylight;
	int from;
	int to;
	struct ce_time start;
	const char *rule;
	const struct ce_time *dates;
	size_t date_count;
};

const struct ce_zone *ce_zone_utc(void);
const struct ce_zone *ce_zone_named(const char *name);
const struct ce_zone *ce_zone_of_windows(const char *name);
const char *ce_zone_name(const struct ce_zone *zone);
const char *ce_zone_windows(const char *name);
int64_t ce_zone_instant(const struct ce_zone *zone, const struct ce_time *clock, unsigned *how);
void ce_zone_clock(const struct ce_zone *zone, int64_t instant, struct ce_time *clock, int *east);
int64_t ce_days(int year, int month, int day);
void ce_days_date(int64_t days, int *year, int *month, int *day);
int ce_time_valid(const struct ce_time *clock);

const struct ce_zone *ce_zone_system(void);
int ce_zone_system_again(void);
int ce_zone_new(const char *name, const struct ce_observance *list, size_t count, struct ce_zone **zone);
void ce_zone_free(struct ce_zone *zone);
int ce_zone_component(const struct ce_zone *zone, int64_t from, char **text, size_t *length);

#endif
