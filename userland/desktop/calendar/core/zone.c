/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's time zone lookup, civil-time conversion, system zone
 * tracking, and iCalendar VTIMEZONE parsing and generation (zone.h).
 *
 * Wraps the C library's generated time zone tables (zone-data.c) and the
 * CLDR Windows-to-IANA name tables (windows-zones.c) behind an immutable
 * lookup interface, evaluates POSIX TZ rules past rule_from, constructs
 * custom zones from VTIMEZONE observances over 1970..2100, and formats
 * folded RFC 5545 VTIMEZONE components.
 */

#include "zone.h"

#include "windows-zones.h"
#include "zone-table.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Default path naming the system time zone when TZ is unset. */
#ifndef CE_TIMEZONE_FILE
#define CE_TIMEZONE_FILE "/etc/timezone"
#endif

/* Maximum built-in table names held in static storage before falling back to calloc. */
#define CE_BUILTIN_STATIC_MAX 256U

/* Limits for system zone key caching and /etc/timezone line validation. */
#define CE_TZ_FILE_NAME_MAX 64U
#define CE_SYS_KEY_CAP 128U

/* Seconds in one solar day and the two-day probe span used by ce_zone_instant. */
#define CE_SECONDS_PER_DAY 86400
#define CE_PROBE_SPAN (2 * CE_SECONDS_PER_DAY)

/* Range limits for civil dates, offsets, and VTIMEZONE observances. */
#define CE_YEAR_MIN 1
#define CE_YEAR_MAX 9999
#define CE_POSIX_OFFSET_MAX_HOURS 24
#define CE_POSIX_RULE_MAX_HOURS 167
#define CE_OFFSET_LIMIT (25 * 3600)
#define CE_OBSERVANCE_MAX 64U
#define CE_RDATE_MAX 512U
#define CE_CUSTOM_END_YEAR 2101
#define CE_ICS_FOLD_LIMIT 75U

/*
 * Kind of a ce_zone handle, deciding how offsets are resolved and whether
 * ce_zone_free owns its memory.
 */
enum ce_zone_kind {
	CE_ZONE_UTC = 0,
	CE_ZONE_TABLE,
	CE_ZONE_SYSTEM_UNNAMED,
	CE_ZONE_CUSTOM
};

/*
 * Form of one transition date in a POSIX TZ rule: Julian 1..365 without leap
 * day (Jn), zero-based day 0..365 with leap day (n), or month/week/weekday
 * (Mm.w.d).
 */
enum ce_posix_rule_kind {
	CE_POSIX_JULIAN = 0,
	CE_POSIX_DAY,
	CE_POSIX_MONTH
};

/*
 * Supported yearly RRULE day-selection shape inside a VTIMEZONE observance.
 */
enum ce_vz_rule_kind {
	CE_VZ_RULE_NONE = 0,
	CE_VZ_RULE_BYDAY,
	CE_VZ_RULE_MONTHDAY,
	CE_VZ_RULE_WEEK_WINDOW
};

/*
 * One transition date and time within a POSIX TZ rule.
 */
struct ce_posix_rule {
	enum ce_posix_rule_kind kind;
	int first;
	int second;
	int third;
	int seconds;
};

/*
 * Parsed POSIX TZ rule governing a built-in table zone from rule_from onward.
 */
struct ce_posix_tz {
	int std_east;
	int dst_east;
	int has_dst;
	struct ce_posix_rule start;
	struct ce_posix_rule end;
};

/*
 * One sorted transition inside a custom zone created by ce_zone_new.
 */
struct ce_transition {
	int64_t instant;
	int east;
	int daylight;
	size_t order;
};

/*
 * Internal representation of a time zone.  Built-in, UTC, and unnamed system
 * handles are static and live for the whole run; custom handles own
 * owned_name and transitions and are released by ce_zone_free.
 */
struct ce_zone {
	enum ce_zone_kind kind;
	const char *name;
	const struct zed_tz_zone *table;
	unsigned int table_index;
	struct ce_posix_tz posix;
	int posix_ok;
	char *owned_name;
	int initial_east;
	int initial_daylight;
	struct ce_transition *transitions;
	size_t transition_count;
};

/*
 * Parsed VTIMEZONE observance RRULE restricted to the yearly forms accepted
 * by ce_zone_new.
 */
struct ce_vz_rule {
	enum ce_vz_rule_kind kind;
	int month;
	int byday_ord;
	int byday_wday;
	int monthdays[7];
	int monthday_count;
	int has_count;
	int count;
	int has_until;
	int64_t until_instant;
};

/*
 * Growable transition collector used while building a custom zone in
 * ce_zone_new.
 */
struct ce_trans_list {
	struct ce_transition *items;
	size_t count;
	size_t capacity;
	int has_pre;
	int64_t pre_instant;
	int pre_east;
	int pre_daylight;
};

/*
 * Grouped transitions sharing one (daylight, from_east, to_east) tuple while
 * formatting a VTIMEZONE component.
 */
struct ce_comp_group {
	int daylight;
	int from_east;
	int to_east;
	int64_t *instants;
	size_t count;
	size_t capacity;
};

/*
 * Growable NUL-terminated byte buffer used to assemble VTIMEZONE text.
 */
struct ce_buf {
	char *data;
	size_t length;
	size_t capacity;
};

/*
 * Constant handle for Coordinated Universal Time, returned by ce_zone_utc
 * and by UTC alias lookups.
 */
static const struct ce_zone ce_utc_zone = {
	CE_ZONE_UTC,
	"UTC",
	NULL,
	0U,
	{ 0, 0, 0, { CE_POSIX_MONTH, 3, 2, 0, 7200 }, { CE_POSIX_MONTH, 11, 1, 0, 7200 } },
	1,
	NULL,
	0,
	0,
	NULL,
	0U
};

/*
 * Constant handle for a system time zone whose name is not in the built-in
 * table (such as a bare POSIX TZ string); conversions delegate to libc.
 */
static const struct ce_zone ce_system_unnamed_zone = {
	CE_ZONE_SYSTEM_UNNAMED,
	"",
	NULL,
	0U,
	{ 0, 0, 0, { CE_POSIX_MONTH, 3, 2, 0, 7200 }, { CE_POSIX_MONTH, 11, 1, 0, 7200 } },
	0,
	NULL,
	0,
	0,
	NULL,
	0U
};

/*
 * Built-in table zone wrappers initialized once by ce_builtin_init under
 * ce_builtin_once.  ce_builtin_storage avoids heap allocation for the
 * standard table size; ce_builtin_zones points to it or to a larger calloc
 * array if the table ever grows past CE_BUILTIN_STATIC_MAX names.
 */
static pthread_once_t ce_builtin_once = PTHREAD_ONCE_INIT;
static struct ce_zone ce_builtin_storage[CE_BUILTIN_STATIC_MAX];
static struct ce_zone *ce_builtin_zones;

/*
 * Cached system time zone selection and its source key ("E"+TZ, "F"+file,
 * or "U" for UTC).  Protected by ce_system_lock; initialized lazily on the
 * first ce_zone_system or ce_zone_system_again call.
 */
static pthread_mutex_t ce_system_lock = PTHREAD_MUTEX_INITIALIZER;
static int ce_system_ready;
static char ce_system_key[CE_SYS_KEY_CAP];
static const struct ce_zone *ce_system_zone;

static int ce_ascii_lower(unsigned char ch);
static int ce_strcasecmp_ascii(const char *left, const char *right);
static int ce_strncasecmp_ascii(const char *left, const char *right, size_t length);
static int ce_is_leap_year(int year);
static int ce_month_days(int year, int month);
static int ce_weekday_of(int64_t days);
static int64_t ce_floor_div(int64_t value, int64_t divisor);
static int64_t ce_clock_to_sec(const struct ce_time *clock);
static void ce_sec_to_clock(int64_t local_sec, struct ce_time *clock);
static int ce_clocks_equal(const struct ce_time *left, const struct ce_time *right);
static const char *ce_parse_uint(const char *text, int max_value, int *number);
static int ce_parse_fixed_digits(const char *text, size_t count, int *number);
static const char *ce_parse_posix_name(const char *text);
static const char *ce_parse_posix_hms(const char *text, int max_hours, int *total_seconds);
static const char *ce_parse_posix_rule(const char *text, struct ce_posix_rule *rule);
static int ce_posix_parse(const char *text, struct ce_posix_tz *parsed);
static int ce_posix_prefix_valid(const char *text);
static int ce_posix_rule_yday(int year, const struct ce_posix_rule *rule);
static int ce_posix_offset_at(const struct ce_posix_tz *parsed, int64_t instant, int *isdst);
static void ce_builtin_init(void);
static int ce_is_utc_alias(const char *name);
static const struct ce_zone *ce_lookup_plain(const char *name, unsigned int *zone_index_out);
static const struct ce_zone *ce_lookup_name(const char *name, unsigned int *zone_index_out);
static const char *ce_windows_table_find(const struct ce_windows_zone_row *rows, size_t count, const char *key);
static int ce_zone_offset_at(const struct ce_zone *zone, int64_t instant, int *isdst);
static int ce_tz_file_name_valid(const char *name);
static void ce_tz_file_read(char *name, size_t capacity);
static void ce_system_resolve(char *key, size_t key_cap, const struct ce_zone **zone_out);
static int ce_parse_weekday_name(const char *text, size_t length, int *wday);
static int ce_parse_signed_int(const char *text, size_t length, int max_abs, int *value);
static int ce_parse_until_utc(const char *text, size_t length, int64_t *instant);
static int ce_parse_byday(const char *text, size_t length, int *has_ord, int *ord, int *wday);
static int ce_parse_bymonthday(const char *text, size_t length, int days[7], int *count);
static int ce_parse_vz_rule(const char *text, struct ce_vz_rule *rule);
static int ce_vz_rule_day(int year, const struct ce_vz_rule *rule);
static int ce_trans_record(struct ce_trans_list *list, int64_t instant, int east, int daylight, int64_t range_end);
static int ce_trans_compare(const void *left, const void *right);
static int ce_expand_observance(struct ce_trans_list *list, const struct ce_observance *obs, int64_t range_end);
static int ce_buf_reserve(struct ce_buf *buf, size_t extra);
static int ce_buf_append_raw(struct ce_buf *buf, const char *bytes, size_t length);
static int ce_buf_append_line(struct ce_buf *buf, const char *line, size_t length);
static int ce_buf_append_str_line(struct ce_buf *buf, const char *line);
static void ce_format_offset(int offset, char *out, size_t cap);
static void ce_format_clock(const struct ce_time *clock, char *out, size_t cap);
static void ce_comp_groups_free(struct ce_comp_group *groups, size_t count);
static int ce_comp_groups_add(struct ce_comp_group **groups_ptr, size_t *count_ptr, int daylight, int from_east, int to_east, int64_t instant);
static int ce_emit_group(struct ce_buf *buf, const struct ce_comp_group *group);
static int ce_emit_posix_rrule(struct ce_buf *buf, const struct ce_posix_rule *rule, int daylight, int from_east, int to_east, int64_t min_instant);
static int ce_posix_rrule_eligible(const struct ce_posix_tz *posix);

/*
 * Returns the static UTC time zone handle.
 */
const struct ce_zone *
ce_zone_utc(
	void)
{
	/* Succeeded: returns the constant UTC zone. */
	return &ce_utc_zone;
}

/*
 * Looks up a built-in time zone by IANA name, UTC alias, or leading-slash
 * TZID suffix, comparing ASCII letters without regard to case.
 */
const struct ce_zone *
ce_zone_named(
	const char *name)
{
	const struct ce_zone *found;
	unsigned int zone_index;

	/* Rejects empty or missing names. */
	if (name == NULL || name[0] == '\0')
		return NULL;

	/* Searches the built-in table and UTC aliases. */
	found = ce_lookup_name(name, &zone_index);
	if (found == NULL)
		return NULL;

	/* Succeeded: returns the matching immutable zone handle. */
	return found;
}

/*
 * Looks up a built-in time zone by its CLDR Windows time zone name.
 */
const struct ce_zone *
ce_zone_of_windows(
	const char *name)
{
	const char *iana;
	const struct ce_zone *found;

	/* Rejects empty or missing names. */
	if (name == NULL || name[0] == '\0')
		return NULL;

	/* Maps the Windows name to its primary CLDR territory-001 IANA name. */
	iana = ce_windows_table_find(ce_windows_to_iana,
				     ce_windows_to_iana_count,
				     name);
	if (iana == NULL)
		return NULL;

	/* Resolves the IANA name against the built-in zone table. */
	found = ce_zone_named(iana);
	if (found == NULL)
		return NULL;

	/* Succeeded: returns the built-in zone handle for the Windows name. */
	return found;
}

/*
 * Returns the zone's identifier string, or the empty string for an unnamed
 * zone.
 */
const char *
ce_zone_name(
	const struct ce_zone *zone)
{
	/* Returns an empty name when the handle is missing or unnamed. */
	if (zone == NULL || zone->name == NULL)
		return "";

	/* Succeeded: returns the zone's stored name. */
	return zone->name;
}

/*
 * Maps an IANA time zone name to its CLDR Windows time zone name, falling
 * back to sibling names that share the same built-in table zone.
 */
const char *
ce_zone_windows(
	const char *name)
{
	const char *windows;
	const struct ce_zone *found;
	unsigned int zone_index;
	unsigned int i;
	const char *sibling;

	/* Rejects empty or missing names. */
	if (name == NULL || name[0] == '\0')
		return NULL;

	/* Checks the CLDR IANA-to-Windows table directly first. */
	windows = ce_windows_table_find(ce_iana_to_windows,
					ce_iana_to_windows_count,
					name);
	if (windows != NULL)
		return windows;

	/* Resolves the name in the built-in table to find sibling aliases. */
	found = ce_lookup_name(name, &zone_index);
	if (found == NULL)
		return NULL;

	/* Maps UTC aliases directly to the Windows UTC name. */
	if (found->kind == CE_ZONE_UTC)
		return "UTC";

	/* Searches every built-in alias pointing to the same table zone. */
	for (i = 0U; i < ce_tz_name_count; i++) {
		if (ce_tz_name[i].zone != zone_index)
			continue;

		sibling = ce_tz_text + ce_tz_name[i].name;
		windows = ce_windows_table_find(ce_iana_to_windows,
						ce_iana_to_windows_count,
						sibling);
		if (windows != NULL)
			return windows;
	}

	/* No Windows name is known for this zone. */
	return NULL;
}

/*
 * Converts a wall-clock reading in a zone to a UTC instant, reporting whether
 * the clock showed that reading once, skipped it, or showed it twice.
 */
int64_t
ce_zone_instant(
	const struct ce_zone *zone,
	const struct ce_time *clock,
	unsigned *how)
{
	int64_t local_sec;
	int probe_east[3];
	int unique_east[3];
	int unique_count;
	int64_t matches[3];
	int match_count;
	int64_t candidate;
	int64_t earliest;
	struct ce_time check;
	int check_east;
	int i;
	int j;
	int seen;
	int equal;

	/* Defaults missing zone handles to UTC and missing clocks to epoch. */
	if (zone == NULL)
		zone = &ce_utc_zone;
	if (clock == NULL) {
		if (how != NULL)
			*how = CE_CLOCK_ONCE;

		/* Rejects a null clock without dereferencing it. */
		return 0;
	}

	/* Converts the wall-clock reading to seconds as if it were UTC. */
	local_sec = ce_clock_to_sec(clock);

	/* Handles UTC directly without probing offsets. */
	if (zone->kind == CE_ZONE_UTC) {
		if (how != NULL)
			*how = CE_CLOCK_ONCE;

		/* Succeeded: UTC has zero offset. */
		return local_sec;
	}

	/* Samples the offsets in use two days before, at, and two days after. */
	ce_zone_clock(zone, local_sec - CE_PROBE_SPAN, NULL, &probe_east[0]);
	ce_zone_clock(zone, local_sec, NULL, &probe_east[1]);
	ce_zone_clock(zone, local_sec + CE_PROBE_SPAN, NULL, &probe_east[2]);

	/* Collects the distinct offsets from the three probes in order. */
	unique_count = 0;
	for (i = 0; i < 3; i++) {
		seen = 0;
		for (j = 0; j < unique_count; j++) {
			if (unique_east[j] == probe_east[i]) {
				seen = 1;
				break;
			}
		}

		if (!seen) {
			unique_east[unique_count] = probe_east[i];
			unique_count++;
		}
	}

	/* Checks which candidate instants round-trip back to the requested clock. */
	match_count = 0;
	for (i = 0; i < unique_count; i++) {
		candidate = local_sec - (int64_t)unique_east[i];
		ce_zone_clock(zone, candidate, &check, &check_east);
		equal = ce_clocks_equal(&check, clock);
		if (equal) {
			matches[match_count] = candidate;
			match_count++;
		}
	}

	/* Uses the pre-change offset when the local clock skipped this reading. */
	if (match_count == 0) {
		if (how != NULL)
			*how = CE_CLOCK_SKIPPED;

		/* Succeeded: skipped reading interpreted with offset before the gap. */
		return local_sec - (int64_t)probe_east[0];
	}

	/* Returns the unique matching instant directly. */
	if (match_count == 1) {
		if (how != NULL)
			*how = CE_CLOCK_ONCE;

		/* Succeeded: clock reading maps to one instant. */
		return matches[0];
	}

	/* Selects the earliest instant when the clock showed the reading twice. */
	earliest = matches[0];
	for (i = 1; i < match_count; i++) {
		if (matches[i] < earliest)
			earliest = matches[i];
	}

	if (how != NULL)
		*how = CE_CLOCK_TWICE;

	/* Succeeded: repeated reading resolves to its first occurrence. */
	return earliest;
}

/*
 * Converts a UTC instant to a wall-clock reading and east-of-UTC offset in a
 * time zone.
 */
void
ce_zone_clock(
	const struct ce_zone *zone,
	int64_t instant,
	struct ce_time *clock,
	int *east)
{
	time_t sys_time;
	struct tm tm_val;
	struct tm *tm_ok;
	struct ce_time resolved;
	int offset;
	int isdst;
	int64_t local_sec;

	/* Defaults a missing zone handle to UTC. */
	if (zone == NULL)
		zone = &ce_utc_zone;

	/* Delegates unnamed system zones to libc's localtime_r. */
	if (zone->kind == CE_ZONE_SYSTEM_UNNAMED) {
		sys_time = (time_t)instant;
		tm_ok = localtime_r(&sys_time, &tm_val);
		if (tm_ok != NULL) {
			resolved.year = tm_val.tm_year + 1900;
			resolved.month = tm_val.tm_mon + 1;
			resolved.day = tm_val.tm_mday;
			resolved.hour = tm_val.tm_hour;
			resolved.minute = tm_val.tm_min;
			resolved.second = tm_val.tm_sec;
			if (resolved.second > 59)
				resolved.second = 59;

			local_sec = ce_clock_to_sec(&resolved);
			offset = (int)(local_sec - instant);
			if (clock != NULL)
				*clock = resolved;
			if (east != NULL)
				*east = offset;
			return;
		}

		/* Falls back to UTC if localtime_r rejects an out-of-range instant. */
		if (east != NULL)
			*east = 0;
		if (clock != NULL)
			ce_sec_to_clock(instant, clock);
		return;
	}

	/* Resolves the east-of-UTC offset at the given instant. */
	offset = ce_zone_offset_at(zone, instant, &isdst);
	if (east != NULL)
		*east = offset;

	/* Converts the offset-adjusted seconds into civil date and clock fields. */
	if (clock != NULL) {
		local_sec = instant + (int64_t)offset;
		ce_sec_to_clock(local_sec, clock);
	}
}

/*
 * Computes the count of days from 1970-01-01 to the Gregorian civil date.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), days_from_civil,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 */
int64_t
ce_days(
	int year,
	int month,
	int day)
{
	int64_t adj_year;
	int64_t era;
	unsigned int year_of_era;
	unsigned int adj_month;
	unsigned int day_of_year;
	unsigned int day_of_era;
	int64_t days;

	/* Shifts January and February into the end of the preceding year. */
	adj_year = (int64_t)year;
	if (month <= 2) {
		adj_year--;
		adj_month = (unsigned int)(month + 9);
	} else {
		adj_month = (unsigned int)(month - 3);
	}

	/* Splits the shifted year into 400-year Gregorian eras. */
	era = ce_floor_div(adj_year, 400);
	year_of_era = (unsigned int)(adj_year - era * 400);
	day_of_year = (153U * adj_month + 2U) / 5U + (unsigned int)day - 1U;
	day_of_era = year_of_era * 365U + year_of_era / 4U -
		     year_of_era / 100U + day_of_year;
	days = era * 146097 + (int64_t)day_of_era - 719468;

	/* Succeeded: returns signed days since 1970-01-01. */
	return days;
}

/*
 * Converts a count of days since 1970-01-01 into a Gregorian civil date.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), civil_from_days,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 */
void
ce_days_date(
	int64_t days,
	int *year,
	int *month,
	int *day)
{
	int64_t shifted;
	int64_t era;
	unsigned int day_of_era;
	unsigned int year_of_era;
	int64_t civil_year;
	unsigned int day_of_year;
	unsigned int month_prime;
	unsigned int civil_day;
	unsigned int civil_month;

	/* Maps the day count into 400-year Gregorian eras from year 0. */
	shifted = days + 719468;
	era = ce_floor_div(shifted, 146097);
	day_of_era = (unsigned int)(shifted - era * 146097);
	year_of_era = (day_of_era - day_of_era / 1460U + day_of_era / 36524U -
		       day_of_era / 146096U) / 365U;
	civil_year = (int64_t)year_of_era + era * 400;
	day_of_year = day_of_era - (365U * year_of_era + year_of_era / 4U -
				    year_of_era / 100U);
	month_prime = (5U * day_of_year + 2U) / 153U;
	civil_day = day_of_year - (153U * month_prime + 2U) / 5U + 1U;
	if (month_prime < 10U) {
		civil_month = month_prime + 3U;
	} else {
		civil_month = month_prime - 9U;
	}

	if (civil_month <= 2U)
		civil_year++;

	/* Writes each requested output component. */
	if (year != NULL)
		*year = (int)civil_year;
	if (month != NULL)
		*month = (int)civil_month;
	if (day != NULL)
		*day = (int)civil_day;
}

/*
 * Validates that a wall-clock reading has a real calendar date in years 1 to
 * 9999 and a time of day with seconds 0 to 59.
 */
int
ce_time_valid(
	const struct ce_time *clock)
{
	int max_day;

	/* Rejects null pointers and out-of-range years or months. */
	if (clock == NULL)
		return 0;
	if (clock->year < CE_YEAR_MIN || clock->year > CE_YEAR_MAX)
		return 0;
	if (clock->month < 1 || clock->month > 12)
		return 0;

	/* Checks the day of month against the Gregorian month length. */
	max_day = ce_month_days(clock->year, clock->month);
	if (clock->day < 1 || clock->day > max_day)
		return 0;

	/* Checks clock time fields, rejecting leap second 60. */
	if (clock->hour < 0 || clock->hour > 23)
		return 0;
	if (clock->minute < 0 || clock->minute > 59)
		return 0;
	if (clock->second < 0 || clock->second > 59)
		return 0;

	/* Succeeded: all civil date and time fields are valid. */
	return 1;
}

/*
 * Returns the cached system time zone, resolving TZ and /etc/timezone on the
 * first call in the same order as libc's tzset.
 */
const struct ce_zone *
ce_zone_system(
	void)
{
	char key[CE_SYS_KEY_CAP];
	const struct ce_zone *resolved;

	/* Reads or lazily initializes the cached system time zone under the lock. */
	(void)pthread_mutex_lock(&ce_system_lock);

	if (!ce_system_ready) {
		ce_system_resolve(key, sizeof(key), &resolved);
		memcpy(ce_system_key, key, sizeof(ce_system_key));
		ce_system_zone = resolved;
		ce_system_ready = 1;
		tzset();
	}

	resolved = ce_system_zone;

	(void)pthread_mutex_unlock(&ce_system_lock);

	/* Succeeded: returns the active system time zone handle. */
	return resolved;
}

/*
 * Re-reads TZ and /etc/timezone and reports 1 if the system time zone changed
 * since the previous check.
 */
int
ce_zone_system_again(
	void)
{
	char key[CE_SYS_KEY_CAP];
	const struct ce_zone *resolved;
	int changed;
	int cmp;

	/* Refreshes the cached system zone and detects any change under the lock. */
	(void)pthread_mutex_lock(&ce_system_lock);

	ce_system_resolve(key, sizeof(key), &resolved);
	changed = 0;
	if (!ce_system_ready) {
		memcpy(ce_system_key, key, sizeof(ce_system_key));
		ce_system_zone = resolved;
		ce_system_ready = 1;
		tzset();
	} else {
		if (resolved != ce_system_zone || key[0] == '\0') {
			changed = 1;
		} else {
			cmp = strcmp(key, ce_system_key);
			if (cmp != 0)
				changed = 1;
		}

		if (changed) {
			memcpy(ce_system_key, key, sizeof(ce_system_key));
			ce_system_zone = resolved;
			tzset();
		}
	}

	(void)pthread_mutex_unlock(&ce_system_lock);

	/* Succeeded: reports whether the system zone changed. */
	return changed;
}

/*
 * Builds a custom time zone from iCalendar VTIMEZONE observances, expanding
 * transitions over 1970 through 2100 and computing the 1970-01-01 baseline.
 */
int
ce_zone_new(
	const char *name,
	const struct ce_observance *list,
	size_t count,
	struct ce_zone **zone)
{
	struct ce_trans_list collected;
	struct ce_zone *created;
	int64_t range_end;
	size_t name_len;
	size_t i;
	size_t write_pos;
	int error;
	int found_standard;

	/* Clears the output handle before validating arguments. */
	if (zone == NULL)
		return EINVAL;
	*zone = NULL;
	if (list == NULL || count == 0U)
		return EINVAL;
	if (count > CE_OBSERVANCE_MAX)
		return EMSGSIZE;

	/* Rejects line breaks in the zone identifier. */
	if (name != NULL) {
		for (i = 0U; name[i] != '\0'; i++) {
			if (name[i] == '\r' || name[i] == '\n')
				return EINVAL;
		}
	}

	/* Expands every observance into pre-1970 state and 1970..2100 transitions. */
	memset(&collected, 0, sizeof(collected));
	range_end = ce_days(CE_CUSTOM_END_YEAR, 1, 1) * CE_SECONDS_PER_DAY;
	for (i = 0U; i < count; i++) {
		error = ce_expand_observance(&collected, &list[i], range_end);
		if (error != 0) {
			free(collected.items);
			return error;
		}
	}

	/* Sorts the 1970..2100 transitions in time order and deduplicates ties. */
	if (collected.count > 1U) {
		qsort(collected.items,
		      collected.count,
		      sizeof(collected.items[0]),
		      ce_trans_compare);
	}

	write_pos = 0U;
	for (i = 0U; i < collected.count; i++) {
		if (write_pos > 0U &&
		    collected.items[write_pos - 1U].instant == collected.items[i].instant) {
			collected.items[write_pos - 1U] = collected.items[i];
		} else {
			collected.items[write_pos] = collected.items[i];
			write_pos++;
		}
	}
	collected.count = write_pos;

	/* Allocates the zone handle and copies its optional identifier. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL) {
		free(collected.items);
		return ENOMEM;
	}

	if (name != NULL && name[0] != '\0') {
		name_len = strlen(name);
		created->owned_name = malloc(name_len + 1U);
		if (created->owned_name == NULL) {
			free(created);
			free(collected.items);
			return ENOMEM;
		}

		memcpy(created->owned_name, name, name_len + 1U);
		created->name = created->owned_name;
	} else {
		created->name = "";
	}

	/* Sets the 1970-01-01 initial offset per the pre-1970 onset rule. */
	created->kind = CE_ZONE_CUSTOM;
	created->transitions = collected.items;
	created->transition_count = collected.count;
	if (collected.has_pre) {
		created->initial_east = collected.pre_east;
		created->initial_daylight = collected.pre_daylight;
	} else {
		found_standard = 0;
		for (i = 0U; i < count; i++) {
			if (!list[i].daylight) {
				created->initial_east = list[i].to;
				created->initial_daylight = 0;
				found_standard = 1;
				break;
			}
		}

		if (!found_standard) {
			created->initial_east = list[0].from;
			created->initial_daylight = 0;
		}
	}

	*zone = created;

	/* Succeeded: caller now owns *zone and releases it with ce_zone_free. */
	return 0;
}

/*
 * Releases a custom time zone created by ce_zone_new.
 */
void
ce_zone_free(
	struct ce_zone *zone)
{
	/* Ignores null pointers and static non-custom zone handles. */
	if (zone == NULL || zone->kind != CE_ZONE_CUSTOM)
		return;

	/* Releases owned transitions, name copy, and handle storage. */
	free(zone->transitions);
	free(zone->owned_name);
	free(zone);
}

/*
 * Formats an iCalendar VTIMEZONE component valid from the given instant
 * through the end of 2100, using CRLF endings and 75-octet folding.
 */
int
ce_zone_component(
	const struct ce_zone *zone,
	int64_t from,
	char **text,
	size_t *length)
{
	struct ce_buf buf;
	struct ce_comp_group *groups;
	size_t group_count;
	const char *zone_name;
	size_t zone_name_len;
	char *tzid_line;
	size_t tzid_len;
	char line[128];
	char off_str[16];
	int base_east;
	int base_dst;
	int prev_east;
	int next_east;
	int next_dst;
	int64_t range_end;
	int64_t inst;
	int64_t rule_floor;
	int64_t floor_days;
	int64_t t_dst;
	int64_t t_std;
	int start_year;
	int year;
	int month;
	int day;
	int start_yday;
	int end_yday;
	int64_t year_start;
	int rrule_ok;
	const struct zed_tz_zone *table;
	const struct zed_tz_kind *kind;
	unsigned int ti;
	size_t i;
	int error;

	/* Clears output pointers and validates arguments. */
	if (text != NULL)
		*text = NULL;
	if (length != NULL)
		*length = 0U;
	if (zone == NULL || text == NULL)
		return EINVAL;

	/* Refuses unnamed zones because VTIMEZONE requires a TZID. */
	zone_name = ce_zone_name(zone);
	if (zone_name[0] == '\0')
		return ENOENT;

	memset(&buf, 0, sizeof(buf));
	groups = NULL;
	group_count = 0U;
	zone_name_len = strlen(zone_name);

	/* Emits the VTIMEZONE opening and TZID line (folded if needed). */
	error = ce_buf_append_str_line(&buf, "BEGIN:VTIMEZONE");
	if (error != 0)
		goto cleanup;

	error = ce_buf_reserve(&buf, zone_name_len + 16U);
	if (error != 0)
		goto cleanup;

	/* Assembles the TZID line using a heap copy only when it exceeds line[]. */
	if (zone_name_len + 6U <= sizeof(line)) {
		(void)snprintf(line, sizeof(line), "TZID:%s", zone_name);
		error = ce_buf_append_str_line(&buf, line);
	} else {
		tzid_len = 5U + zone_name_len;
		tzid_line = malloc(tzid_len + 1U);
		if (tzid_line == NULL) {
			error = ENOMEM;
			goto cleanup;
		}

		memcpy(tzid_line, "TZID:", 5U);
		memcpy(tzid_line + 5U, zone_name, zone_name_len + 1U);
		error = ce_buf_append_line(&buf, tzid_line, tzid_len);
		free(tzid_line);
	}

	if (error != 0)
		goto cleanup;

	/* Emits observance (1): the active offset at from, starting 1970-01-01. */
	base_east = ce_zone_offset_at(zone, from, &base_dst);
	ce_format_offset(base_east, off_str, sizeof(off_str));
	if (base_dst) {
		error = ce_buf_append_str_line(&buf, "BEGIN:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(&buf, "BEGIN:STANDARD");
	}

	if (error != 0)
		goto cleanup;

	error = ce_buf_append_str_line(&buf, "DTSTART:19700101T000000");
	if (error != 0)
		goto cleanup;

	(void)snprintf(line, sizeof(line), "TZOFFSETFROM:%s", off_str);
	error = ce_buf_append_str_line(&buf, line);
	if (error != 0)
		goto cleanup;

	(void)snprintf(line, sizeof(line), "TZOFFSETTO:%s", off_str);
	error = ce_buf_append_str_line(&buf, line);
	if (error != 0)
		goto cleanup;

	if (base_dst) {
		error = ce_buf_append_str_line(&buf, "END:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(&buf, "END:STANDARD");
	}

	if (error != 0)
		goto cleanup;

	/* Collects historical and non-RRULE transitions after from into groups. */
	range_end = ce_days(CE_CUSTOM_END_YEAR, 1, 1) * CE_SECONDS_PER_DAY;
	rrule_ok = 0;
	if (zone->kind == CE_ZONE_TABLE) {
		table = zone->table;
		kind = &ce_tz_kind[table->first_kind];
		prev_east = (int)kind->east;

		/* Groups table transitions occurring after from by (daylight, from, to). */
		for (ti = 0U; ti < table->count; ti++) {
			inst = (int64_t)ce_tz_instant[table->first + ti];
			kind = &ce_tz_kind[ce_tz_change[table->first + ti]];
			next_east = (int)kind->east;
			next_dst = (int)kind->isdst;
			if (inst > from && next_east != prev_east) {
				error = ce_comp_groups_add(&groups,
							   &group_count,
							   next_dst,
							   prev_east,
							   next_east,
							   inst);
				if (error != 0)
					goto cleanup;
			}

			prev_east = next_east;
		}

		/* Expands non-RRULE POSIX DST transitions through 2100 into the same groups. */
		if (zone->posix.has_dst) {
			rrule_ok = ce_posix_rrule_eligible(&zone->posix);
			if (!rrule_ok) {
				if (from >= (int64_t)table->rule_from) {
					rule_floor = from + 1;
				} else {
					rule_floor = (int64_t)table->rule_from;
				}

				floor_days = ce_floor_div(rule_floor, CE_SECONDS_PER_DAY);
				ce_days_date(floor_days, &start_year, &month, &day);
				if (start_year > CE_YEAR_MIN)
					start_year--;

				for (year = start_year; year <= CE_CUSTOM_END_YEAR; year++) {
					year_start = ce_days(year, 1, 1) * CE_SECONDS_PER_DAY;
					start_yday = ce_posix_rule_yday(year, &zone->posix.start);
					t_dst = year_start +
						(int64_t)start_yday * CE_SECONDS_PER_DAY +
						(int64_t)zone->posix.start.seconds -
						(int64_t)zone->posix.std_east;
					if (t_dst >= rule_floor && t_dst < range_end) {
						error = ce_comp_groups_add(&groups,
									   &group_count,
									   1,
									   zone->posix.std_east,
									   zone->posix.dst_east,
									   t_dst);
						if (error != 0)
							goto cleanup;
					}

					end_yday = ce_posix_rule_yday(year, &zone->posix.end);
					t_std = year_start +
						(int64_t)end_yday * CE_SECONDS_PER_DAY +
						(int64_t)zone->posix.end.seconds -
						(int64_t)zone->posix.dst_east;
					if (t_std >= rule_floor && t_std < range_end) {
						error = ce_comp_groups_add(&groups,
									   &group_count,
									   0,
									   zone->posix.dst_east,
									   zone->posix.std_east,
									   t_std);
						if (error != 0)
							goto cleanup;
					}
				}
			}
		}
	} else if (zone->kind == CE_ZONE_CUSTOM) {
		prev_east = zone->initial_east;

		/* Groups custom-zone transitions occurring after from. */
		for (i = 0U; i < zone->transition_count; i++) {
			inst = zone->transitions[i].instant;
			next_east = zone->transitions[i].east;
			next_dst = zone->transitions[i].daylight;
			if (inst > from && next_east != prev_east) {
				error = ce_comp_groups_add(&groups,
							   &group_count,
							   next_dst,
							   prev_east,
							   next_east,
							   inst);
				if (error != 0)
					goto cleanup;
			}

			prev_east = next_east;
		}
	}

	/* Emits one observance per grouped transition tuple. */
	for (i = 0U; i < group_count; i++) {
		error = ce_emit_group(&buf, &groups[i]);
		if (error != 0)
			goto cleanup;
	}

	/* Emits the two RRULE observances when both POSIX rules are RRULE-eligible. */
	if (rrule_ok) {
		table = zone->table;
		if (from >= (int64_t)table->rule_from) {
			rule_floor = from + 1;
		} else {
			rule_floor = (int64_t)table->rule_from;
		}

		error = ce_emit_posix_rrule(&buf,
					    &zone->posix.start,
					    1,
					    zone->posix.std_east,
					    zone->posix.dst_east,
					    rule_floor);
		if (error != 0)
			goto cleanup;

		error = ce_emit_posix_rrule(&buf,
					    &zone->posix.end,
					    0,
					    zone->posix.dst_east,
					    zone->posix.std_east,
					    rule_floor);
		if (error != 0)
			goto cleanup;
	}

	/* Closes the VTIMEZONE component. */
	error = ce_buf_append_str_line(&buf, "END:VTIMEZONE");
	if (error != 0)
		goto cleanup;

	ce_comp_groups_free(groups, group_count);
	*text = buf.data;
	if (length != NULL)
		*length = buf.length;

	/* Succeeded: caller owns *text and releases it with free. */
	return 0;

cleanup:
	ce_comp_groups_free(groups, group_count);
	free(buf.data);
	return error;
}

/* Lowercases one ASCII letter without depending on the C locale. */
static int
ce_ascii_lower(
	unsigned char ch)
{
	/* Folds uppercase ASCII letters to lowercase. */
	if (ch >= 'A' && ch <= 'Z')
		return (int)(ch + ('a' - 'A'));

	/* Returns every other byte unchanged. */
	return (int)ch;
}

/* Compares two NUL-terminated strings using ASCII case-insensitive order. */
static int
ce_strcasecmp_ascii(
	const char *left,
	const char *right)
{
	int lc;
	int rc;

	/* Scans both strings until a differing byte or terminator. */
	while (*left != '\0' && *right != '\0') {
		lc = ce_ascii_lower((unsigned char)*left);
		rc = ce_ascii_lower((unsigned char)*right);
		if (lc != rc)
			return lc - rc;
		left++;
		right++;
	}

	/* Compares the terminating bytes. */
	lc = ce_ascii_lower((unsigned char)*left);
	rc = ce_ascii_lower((unsigned char)*right);
	return lc - rc;
}

/* Compares length bytes of two strings using ASCII case-insensitive order. */
static int
ce_strncasecmp_ascii(
	const char *left,
	const char *right,
	size_t length)
{
	size_t i;
	int lc;
	int rc;

	/* Compares each byte position up to length. */
	for (i = 0U; i < length; i++) {
		lc = ce_ascii_lower((unsigned char)left[i]);
		rc = ce_ascii_lower((unsigned char)right[i]);
		if (lc != rc)
			return lc - rc;
		if (lc == '\0')
			return 0;
	}

	/* All compared bytes matched. */
	return 0;
}

/* Reports whether a Gregorian year is a leap year. */
static int
ce_is_leap_year(
	int year)
{
	/* Divisible by 4, excluding centuries unless divisible by 400. */
	if (year % 4 != 0)
		return 0;
	if (year % 100 != 0)
		return 1;
	if (year % 400 == 0)
		return 1;

	/* Century year not divisible by 400 is common. */
	return 0;
}

/* Returns the number of days in a Gregorian year and month (1 to 12). */
static int
ce_month_days(
	int year,
	int month)
{
	static const int lengths[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	int leap;

	/* Returns 29 for February in leap years. */
	if (month == 2) {
		leap = ce_is_leap_year(year);
		if (leap)
			return 29;
		return 28;
	}

	/* Returns the fixed Gregorian length for all other months. */
	return lengths[month - 1];
}

/* Returns the day of the week (0 = Sunday .. 6 = Saturday) for days since epoch. */
static int
ce_weekday_of(
	int64_t days)
{
	int weekday;

	/* 1970-01-01 was a Thursday (4). */
	weekday = (int)((days + 4) % 7);
	if (weekday < 0)
		weekday += 7;

	/* Returns the normalized weekday in 0..6. */
	return weekday;
}

/* Computes floor(value / divisor) for a positive divisor. */
static int64_t
ce_floor_div(
	int64_t value,
	int64_t divisor)
{
	int64_t quotient;

	/* Adjusts negative remainders downward toward negative infinity. */
	quotient = value / divisor;
	if (value % divisor < 0)
		quotient--;

	/* Returns the floored quotient. */
	return quotient;
}

/* Converts a wall-clock reading to seconds relative to 1970-01-01T00:00:00. */
static int64_t
ce_clock_to_sec(
	const struct ce_time *clock)
{
	int64_t days;
	int64_t seconds;

	/* Combines day count with time-of-day seconds. */
	days = ce_days(clock->year, clock->month, clock->day);
	seconds = days * CE_SECONDS_PER_DAY +
		  (int64_t)clock->hour * 3600 +
		  (int64_t)clock->minute * 60 +
		  (int64_t)clock->second;

	/* Returns signed seconds since the Unix epoch in local-clock units. */
	return seconds;
}

/* Splits signed seconds since 1970-01-01T00:00:00 into civil clock fields. */
static void
ce_sec_to_clock(
	int64_t local_sec,
	struct ce_time *clock)
{
	int64_t days;
	int64_t rem;

	/* Separates whole days and non-negative seconds within the day. */
	days = ce_floor_div(local_sec, CE_SECONDS_PER_DAY);
	rem = local_sec - days * CE_SECONDS_PER_DAY;
	ce_days_date(days, &clock->year, &clock->month, &clock->day);
	clock->hour = (int)(rem / 3600);
	clock->minute = (int)((rem / 60) % 60);
	clock->second = (int)(rem % 60);
}

/* Reports whether two wall-clock readings have identical fields. */
static int
ce_clocks_equal(
	const struct ce_time *left,
	const struct ce_time *right)
{
	/* Compares each calendar and time component in order. */
	if (left->year != right->year)
		return 0;
	if (left->month != right->month)
		return 0;
	if (left->day != right->day)
		return 0;
	if (left->hour != right->hour)
		return 0;
	if (left->minute != right->minute)
		return 0;
	if (left->second != right->second)
		return 0;

	/* All six fields match. */
	return 1;
}

/* Parses an unsigned decimal integer bounded by max_value. */
static const char *
ce_parse_uint(
	const char *text,
	int max_value,
	int *number)
{
	int value;
	int digit;

	/* Requires at least one leading ASCII digit. */
	if (*text < '0' || *text > '9')
		return NULL;

	/* Accumulates digits while guarding against exceeding max_value. */
	value = 0;
	while (*text >= '0' && *text <= '9') {
		digit = *text - '0';
		if (digit > max_value || value > (max_value - digit) / 10)
			return NULL;
		value = value * 10 + digit;
		text++;
	}

	*number = value;

	/* Returns the pointer immediately after the last digit. */
	return text;
}

/* Parses exactly count ASCII decimal digits into *number. */
static int
ce_parse_fixed_digits(
	const char *text,
	size_t count,
	int *number)
{
	size_t i;
	int value;

	/* Validates every character and accumulates the decimal value. */
	value = 0;
	for (i = 0U; i < count; i++) {
		if (text[i] < '0' || text[i] > '9')
			return 0;
		value = value * 10 + (text[i] - '0');
	}

	*number = value;

	/* All requested digits were valid. */
	return 1;
}

/* Parses a POSIX TZ zone abbreviation (letters or angle-bracket quoted). */
static const char *
ce_parse_posix_name(
	const char *text)
{
	size_t length;
	unsigned char ch;

	/* Handles angle-bracket quoted names like <-03> or <+0545>. */
	if (*text == '<') {
		text++;
		length = 0U;

		/* Scans allowed quoted characters until the closing bracket. */
		while (*text != '\0' && *text != '>') {
			ch = (unsigned char)*text;
			if (!((ch >= 'A' && ch <= 'Z') ||
			      (ch >= 'a' && ch <= 'z') ||
			      (ch >= '0' && ch <= '9') ||
			      ch == '+' || ch == '-'))
				return NULL;
			length++;
			text++;
		}

		/* Requires a closing bracket and at least three characters. */
		if (*text != '>' || length < 3U)
			return NULL;
		text++;

		/* Returns the position after the closing angle bracket. */
		return text;
	}

	/* Scans unquoted ASCII letters and requires at least three. */
	length = 0U;
	while ((*text >= 'A' && *text <= 'Z') ||
	       (*text >= 'a' && *text <= 'z')) {
		length++;
		text++;
	}

	if (length < 3U)
		return NULL;

	/* Returns the position after the abbreviation. */
	return text;
}

/* Parses a signed hh[:mm[:ss]] span for POSIX TZ offsets or rule times. */
static const char *
ce_parse_posix_hms(
	const char *text,
	int max_hours,
	int *total_seconds)
{
	int sign;
	int hours;
	int minutes;
	int seconds;

	/* Reads the optional leading sign. */
	sign = 1;
	if (*text == '+') {
		text++;
	} else if (*text == '-') {
		sign = -1;
		text++;
	}

	/* Parses the mandatory hour field. */
	text = ce_parse_uint(text, max_hours, &hours);
	if (text == NULL)
		return NULL;

	/* Parses optional minutes and seconds separated by colons. */
	minutes = 0;
	seconds = 0;
	if (*text == ':') {
		text++;
		text = ce_parse_uint(text, 59, &minutes);
		if (text == NULL)
			return NULL;

		if (*text == ':') {
			text++;
			text = ce_parse_uint(text, 59, &seconds);
			if (text == NULL)
				return NULL;
		}
	}

	*total_seconds = sign * (hours * 3600 + minutes * 60 + seconds);

	/* Returns the position after the parsed time span. */
	return text;
}

/* Parses one POSIX TZ transition rule (Mm.w.d, Jn, or n, with optional /time). */
static const char *
ce_parse_posix_rule(
	const char *text,
	struct ce_posix_rule *rule)
{
	int month;
	int week;
	int day;
	int rule_seconds;

	/* Parses month/week/weekday, 1-based Julian, or 0-based day form. */
	if (*text == 'M') {
		text++;
		text = ce_parse_uint(text, 12, &month);
		if (text == NULL || month < 1 || *text != '.')
			return NULL;
		text++;

		text = ce_parse_uint(text, 5, &week);
		if (text == NULL || week < 1 || *text != '.')
			return NULL;
		text++;

		text = ce_parse_uint(text, 6, &day);
		if (text == NULL)
			return NULL;

		rule->kind = CE_POSIX_MONTH;
		rule->first = month;
		rule->second = week;
		rule->third = day;
	} else if (*text == 'J') {
		text++;
		text = ce_parse_uint(text, 365, &day);
		if (text == NULL || day < 1)
			return NULL;

		rule->kind = CE_POSIX_JULIAN;
		rule->first = day;
		rule->second = 0;
		rule->third = 0;
	} else {
		text = ce_parse_uint(text, 365, &day);
		if (text == NULL)
			return NULL;

		rule->kind = CE_POSIX_DAY;
		rule->first = day;
		rule->second = 0;
		rule->third = 0;
	}

	/* Parses an optional transition time; defaults to 02:00:00. */
	rule_seconds = 2 * 3600;
	if (*text == '/') {
		text++;
		text = ce_parse_posix_hms(text, CE_POSIX_RULE_MAX_HOURS, &rule_seconds);
		if (text == NULL)
			return NULL;
	}

	rule->seconds = rule_seconds;

	/* Returns the position after the transition rule. */
	return text;
}

/* Parses a complete POSIX TZ string into offsets and optional DST rules. */
static int
ce_posix_parse(
	const char *text,
	struct ce_posix_tz *parsed)
{
	const char *at;
	int west_seconds;

	/* Rejects null or empty rule strings. */
	if (text == NULL || text[0] == '\0')
		return 0;

	/* Parses the mandatory standard abbreviation and offset (west of UTC). */
	at = ce_parse_posix_name(text);
	if (at == NULL)
		return 0;

	at = ce_parse_posix_hms(at, CE_POSIX_OFFSET_MAX_HOURS, &west_seconds);
	if (at == NULL)
		return 0;

	parsed->std_east = -west_seconds;
	parsed->dst_east = parsed->std_east + 3600;
	parsed->has_dst = 0;
	parsed->start.kind = CE_POSIX_MONTH;
	parsed->start.first = 3;
	parsed->start.second = 2;
	parsed->start.third = 0;
	parsed->start.seconds = 2 * 3600;
	parsed->end.kind = CE_POSIX_MONTH;
	parsed->end.first = 11;
	parsed->end.second = 1;
	parsed->end.third = 0;
	parsed->end.seconds = 2 * 3600;

	/* Accepts a standard-only TZ string when nothing follows the offset. */
	if (*at == '\0')
		return 1;

	/* Parses the daylight saving abbreviation and optional offset. */
	at = ce_parse_posix_name(at);
	if (at == NULL)
		return 0;

	parsed->has_dst = 1;
	if (*at != ',' && *at != '\0') {
		at = ce_parse_posix_hms(at, CE_POSIX_OFFSET_MAX_HOURS, &west_seconds);
		if (at == NULL)
			return 0;
		parsed->dst_east = -west_seconds;
	}

	/* Accepts a DST zone with default US rules if no comma follows. */
	if (*at == '\0')
		return 1;

	/* Parses the comma-separated start and end transition rules. */
	if (*at != ',')
		return 0;
	at++;

	at = ce_parse_posix_rule(at, &parsed->start);
	if (at == NULL || *at != ',')
		return 0;
	at++;

	at = ce_parse_posix_rule(at, &parsed->end);
	if (at == NULL || *at != '\0')
		return 0;

	/* Succeeded: complete POSIX TZ string parsed without trailing bytes. */
	return 1;
}

/* Reports whether text starts with a POSIX TZ name and offset, matching libc. */
static int
ce_posix_prefix_valid(
	const char *text)
{
	const char *at;
	int west_seconds;

	/* Requires a zone abbreviation immediately followed by a valid offset. */
	at = ce_parse_posix_name(text);
	if (at == NULL)
		return 0;

	at = ce_parse_posix_hms(at, CE_POSIX_OFFSET_MAX_HOURS, &west_seconds);
	if (at == NULL)
		return 0;

	/* Text begins with a POSIX TZ specification. */
	return 1;
}

/* Computes the zero-based day of the year for a POSIX TZ rule in a year. */
static int
ce_posix_rule_yday(
	int year,
	const struct ce_posix_rule *rule)
{
	int leap;
	int64_t month_start;
	int64_t year_start;
	int weekday;
	int day;
	int max_day;

	/* Returns the zero-based day directly for the n form. */
	if (rule->kind == CE_POSIX_DAY)
		return rule->first;

	/* Adjusts 1-based Julian day past February 28 in leap years. */
	if (rule->kind == CE_POSIX_JULIAN) {
		leap = ce_is_leap_year(year);
		if (leap && rule->first >= 60)
			return rule->first;
		return rule->first - 1;
	}

	/* Computes the day of the month for Mm.w.d (week 5 means last in month). */
	month_start = ce_days(year, rule->first, 1);
	year_start = ce_days(year, 1, 1);
	weekday = ce_weekday_of(month_start);

	day = 1 + (rule->third - weekday + 7) % 7 + 7 * (rule->second - 1);
	if (rule->second == 5) {
		max_day = ce_month_days(year, rule->first);
		while (day > max_day)
			day -= 7;
	}

	/* Returns the zero-based day of year for the resolved date. */
	return (int)(month_start - year_start) + day - 1;
}

/* Evaluates a parsed POSIX TZ rule at a UTC instant, returning seconds east. */
static int
ce_posix_offset_at(
	const struct ce_posix_tz *parsed,
	int64_t instant,
	int *isdst)
{
	int64_t approx_days;
	int base_year;
	int month;
	int day;
	int year;
	int64_t year_start;
	int start_yday;
	int end_yday;
	int64_t t_start;
	int64_t t_end;
	int have_best;
	int64_t best_time;
	int best_dst;

	/* Returns the fixed standard offset when the rule has no daylight time. */
	if (!parsed->has_dst) {
		if (isdst != NULL)
			*isdst = 0;
		return parsed->std_east;
	}

	/* Determines the approximate year around the target instant. */
	approx_days = ce_floor_div(instant + (int64_t)parsed->std_east,
				   CE_SECONDS_PER_DAY);
	ce_days_date(approx_days, &base_year, &month, &day);

	/*
	 * Evaluates transitions across the surrounding three years so rules
	 * with negative or multi-day transition times crossing January 1
	 * resolve accurately in both hemispheres.
	 */
	have_best = 0;
	best_time = 0;
	best_dst = 0;
	for (year = base_year - 1; year <= base_year + 1; year++) {
		year_start = ce_days(year, 1, 1) * CE_SECONDS_PER_DAY;
		start_yday = ce_posix_rule_yday(year, &parsed->start);
		end_yday = ce_posix_rule_yday(year, &parsed->end);
		t_start = year_start + (int64_t)start_yday * CE_SECONDS_PER_DAY +
			  (int64_t)parsed->start.seconds - (int64_t)parsed->std_east;
		t_end = year_start + (int64_t)end_yday * CE_SECONDS_PER_DAY +
			(int64_t)parsed->end.seconds - (int64_t)parsed->dst_east;

		if (t_start <= instant) {
			if (!have_best || t_start > best_time) {
				have_best = 1;
				best_time = t_start;
				best_dst = 1;
			}
		}

		if (t_end <= instant) {
			if (!have_best || t_end > best_time) {
				have_best = 1;
				best_time = t_end;
				best_dst = 0;
			}
		}
	}

	/* Selects daylight or standard offset from the latest transition at or before instant. */
	if (have_best && best_dst != 0) {
		if (isdst != NULL)
			*isdst = 1;
		return parsed->dst_east;
	}

	if (isdst != NULL)
		*isdst = 0;
	return parsed->std_east;
}

/* Initializes the immutable built-in zone wrappers once per process. */
static void
ce_builtin_init(
	void)
{
	struct ce_zone *zones;
	unsigned int i;
	unsigned int zone_index;
	const struct zed_tz_zone *table_zone;

	/* Uses static storage for normal table sizes and calloc if expanded. */
	if (ce_tz_name_count <= CE_BUILTIN_STATIC_MAX) {
		zones = ce_builtin_storage;
	} else {
		zones = calloc(ce_tz_name_count, sizeof(*zones));
		if (zones == NULL)
			return;
	}

	/* Populates one wrapper per table name and parses its POSIX rule once. */
	for (i = 0U; i < ce_tz_name_count; i++) {
		zone_index = ce_tz_name[i].zone;
		table_zone = &ce_tz_zone[zone_index];
		zones[i].kind = CE_ZONE_TABLE;
		zones[i].name = ce_tz_text + ce_tz_name[i].name;
		zones[i].table = table_zone;
		zones[i].table_index = zone_index;
		zones[i].posix_ok = ce_posix_parse(ce_tz_text + table_zone->rule,
						   &zones[i].posix);
	}

	ce_builtin_zones = zones;
}

/* Reports whether a name is one of the recognized UTC aliases. */
static int
ce_is_utc_alias(
	const char *name)
{
	int cmp;

	/* Checks the four fixed UTC spellings case-insensitively. */
	cmp = ce_strcasecmp_ascii(name, "UTC");
	if (cmp == 0)
		return 1;

	cmp = ce_strcasecmp_ascii(name, "Etc/UTC");
	if (cmp == 0)
		return 1;

	cmp = ce_strcasecmp_ascii(name, "GMT");
	if (cmp == 0)
		return 1;

	cmp = ce_strcasecmp_ascii(name, "Z");
	if (cmp == 0)
		return 1;

	/* Not one of the UTC aliases. */
	return 0;
}

/* Looks up an unprefixed name against UTC aliases and the built-in table. */
static const struct ce_zone *
ce_lookup_plain(
	const char *name,
	unsigned int *zone_index_out)
{
	unsigned int i;
	int is_utc;
	int cmp;

	/* Recognizes UTC aliases first. */
	is_utc = ce_is_utc_alias(name);
	if (is_utc) {
		*zone_index_out = 0U;
		return &ce_utc_zone;
	}

	/* Ensures the built-in wrappers are initialized. */
	(void)pthread_once(&ce_builtin_once, ce_builtin_init);
	if (ce_builtin_zones == NULL)
		return NULL;

	/* Scans the built-in names case-insensitively. */
	for (i = 0U; i < ce_tz_name_count; i++) {
		cmp = ce_strcasecmp_ascii(name, ce_builtin_zones[i].name);
		if (cmp != 0)
			continue;

		/* Refuses any table entry whose POSIX rule failed to parse. */
		if (!ce_builtin_zones[i].posix_ok)
			return NULL;

		*zone_index_out = ce_builtin_zones[i].table_index;
		return &ce_builtin_zones[i];
	}

	/* Name is not in the built-in table. */
	return NULL;
}

/* Looks up a zone name, handling leading-slash TZIDs by their last 3 or 2 segments. */
static const struct ce_zone *
ce_lookup_name(
	const char *name,
	unsigned int *zone_index_out)
{
	size_t length;
	size_t pos;
	int slashes;
	const char *tail_two;
	const char *tail_three;
	const struct ce_zone *found;

	/* Resolves ordinary names directly when there is no leading slash. */
	if (name[0] != '/') {
		found = ce_lookup_plain(name, zone_index_out);
		return found;
	}

	/* Rejects trailing slashes on prefixed TZIDs. */
	length = strlen(name);
	if (length < 2U || name[length - 1U] == '/')
		return NULL;

	/* Finds the start of the last two and last three slash-delimited segments. */
	slashes = 0;
	tail_two = NULL;
	tail_three = NULL;
	pos = length;
	while (pos > 0U) {
		pos--;
		if (name[pos] != '/')
			continue;

		slashes++;
		if (slashes == 2) {
			tail_two = name + pos + 1U;
		} else if (slashes == 3) {
			tail_three = name + pos + 1U;
			break;
		}
	}

	/* Checks a three-segment tail first, then a two-segment tail. */
	if (tail_three != NULL) {
		found = ce_lookup_plain(tail_three, zone_index_out);
		if (found != NULL)
			return found;
	}

	if (tail_two != NULL) {
		found = ce_lookup_plain(tail_two, zone_index_out);
		if (found != NULL)
			return found;
	}

	/* Neither tail matched a known zone. */
	return NULL;
}

/* Binary-searches a sorted CLDR Windows/IANA name table case-insensitively. */
static const char *
ce_windows_table_find(
	const struct ce_windows_zone_row *rows,
	size_t count,
	const char *key)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Bisects the ASCII case-insensitive sorted rows. */
	low = 0U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = ce_strcasecmp_ascii(key, rows[middle].key);
		if (order == 0)
			return rows[middle].value;

		if (order < 0) {
			high = middle;
		} else {
			low = middle + 1U;
		}
	}

	/* Key is absent from the table. */
	return NULL;
}

/* Resolves the east-of-UTC offset and daylight flag of a zone at an instant. */
static int
ce_zone_offset_at(
	const struct ce_zone *zone,
	int64_t instant,
	int *isdst)
{
	const struct zed_tz_zone *table;
	const struct zed_tz_kind *kind;
	unsigned int low;
	unsigned int high;
	unsigned int middle;
	size_t clow;
	size_t chigh;
	size_t cmid;
	int offset;

	/* Handles UTC immediately. */
	if (zone->kind == CE_ZONE_UTC) {
		if (isdst != NULL)
			*isdst = 0;
		return 0;
	}

	/* Handles custom zones built from VTIMEZONE observances. */
	if (zone->kind == CE_ZONE_CUSTOM) {
		if (instant < 0 || zone->transition_count == 0U) {
			if (isdst != NULL)
				*isdst = zone->initial_daylight;
			return zone->initial_east;
		}

		/* Counts transitions at or before instant by binary search. */
		clow = 0U;
		chigh = zone->transition_count;
		while (clow < chigh) {
			cmid = clow + (chigh - clow) / 2U;
			if (zone->transitions[cmid].instant <= instant) {
				clow = cmid + 1U;
			} else {
				chigh = cmid;
			}
		}

		if (clow == 0U) {
			if (isdst != NULL)
				*isdst = zone->initial_daylight;
			return zone->initial_east;
		}

		if (isdst != NULL)
			*isdst = zone->transitions[clow - 1U].daylight;
		return zone->transitions[clow - 1U].east;
	}

	/* Handles pre-1970 instants of table zones with first_kind. */
	table = zone->table;
	if (instant < 0) {
		kind = &ce_tz_kind[table->first_kind];
		if (isdst != NULL)
			*isdst = (int)kind->isdst;
		return (int)kind->east;
	}

	/* Searches the historical transition table before rule_from. */
	if (instant < (int64_t)table->rule_from) {
		kind = &ce_tz_kind[table->first_kind];
		low = 0U;
		high = table->count;

		/* Counts historical transitions at or before instant. */
		while (low < high) {
			middle = low + (high - low) / 2U;
			if ((int64_t)ce_tz_instant[table->first + middle] <= instant) {
				low = middle + 1U;
			} else {
				high = middle;
			}
		}

		if (low > 0U)
			kind = &ce_tz_kind[ce_tz_change[table->first + low - 1U]];

		if (isdst != NULL)
			*isdst = (int)kind->isdst;
		return (int)kind->east;
	}

	/* Evaluates the parsed POSIX TZ rule from rule_from onward. */
	offset = ce_posix_offset_at(&zone->posix, instant, isdst);
	return offset;
}

/* Validates a zone name read from /etc/timezone using libc's rules. */
static int
ce_tz_file_name_valid(
	const char *name)
{
	size_t length;
	size_t i;
	char ch;
	const char *bad;

	/* Rejects empty, overly long, or path-like names. */
	length = strlen(name);
	if (length == 0U || length > CE_TZ_FILE_NAME_MAX)
		return 0;
	if (name[0] == '/' || name[0] == '-')
		return 0;

	/* Allows only ASCII letters, digits, '/', '_', '+', and '-'. */
	for (i = 0U; i < length; i++) {
		ch = name[i];
		if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
		    (ch >= '0' && ch <= '9') || ch == '/' || ch == '_' ||
		    ch == '+' || ch == '-')
			continue;
		return 0;
	}

	/* Rejects parent-directory steps and empty path segments. */
	bad = strstr(name, "..");
	if (bad != NULL)
		return 0;

	bad = strstr(name, "//");
	if (bad != NULL)
		return 0;

	/* Name conforms to the system file format. */
	return 1;
}

/* Reads the first line of /etc/timezone into name if valid, else empty. */
static void
ce_tz_file_read(
	char *name,
	size_t capacity)
{
	char buffer[CE_TZ_FILE_NAME_MAX + 4U];
	FILE *stream;
	char *got;
	size_t length;
	int saved_errno;
	int valid;

	name[0] = '\0';
	saved_errno = errno;

	/* Opens the system timezone file without clobbering caller errno. */
	stream = fopen(CE_TIMEZONE_FILE, "r");
	if (stream == NULL) {
		errno = saved_errno;
		return;
	}

	got = fgets(buffer, (int)sizeof(buffer), stream);
	(void)fclose(stream);
	errno = saved_errno;
	if (got == NULL)
		return;

	/* Strips the line terminator and validates the zone name. */
	length = 0U;
	while (buffer[length] != '\0' && buffer[length] != '\n' &&
	       buffer[length] != '\r')
		length++;
	buffer[length] = '\0';

	valid = ce_tz_file_name_valid(buffer);
	if (!valid || length + 1U > capacity)
		return;

	memcpy(name, buffer, length + 1U);
}

/* Resolves TZ or /etc/timezone into a cache key and time zone handle. */
static void
ce_system_resolve(
	char *key,
	size_t key_cap,
	const struct ce_zone **zone_out)
{
	const char *env_tz;
	const struct ce_zone *found;
	char file_name[CE_TZ_FILE_NAME_MAX + 1U];
	unsigned int zone_index;
	size_t length;
	int is_posix;

	/* Follows TZ whenever set in the environment, matching libc's tzset. */
	env_tz = getenv("TZ");
	if (env_tz != NULL) {
		length = strlen(env_tz);
		if (length + 2U <= key_cap) {
			key[0] = 'E';
			memcpy(key + 1U, env_tz, length + 1U);
		} else {
			key[0] = '\0';
		}

		/* Empty TZ denotes UTC in libc. */
		if (env_tz[0] == '\0') {
			*zone_out = &ce_utc_zone;
			return;
		}

		/* Leading ':' selects a zone name directly. */
		if (env_tz[0] == ':') {
			found = ce_lookup_plain(env_tz + 1U, &zone_index);
			if (found != NULL) {
				*zone_out = found;
			} else {
				*zone_out = &ce_system_unnamed_zone;
			}
			return;
		}

		/* A POSIX TZ specification has no IANA name and delegates to libc. */
		is_posix = ce_posix_prefix_valid(env_tz);
		if (is_posix) {
			*zone_out = &ce_system_unnamed_zone;
			return;
		}

		/* Looks up any other value in the built-in zone table. */
		found = ce_lookup_plain(env_tz, &zone_index);
		if (found != NULL) {
			*zone_out = found;
		} else {
			*zone_out = &ce_system_unnamed_zone;
		}
		return;
	}

	/* Falls back to /etc/timezone when TZ is unset, or UTC if absent. */
	ce_tz_file_read(file_name, sizeof(file_name));
	if (file_name[0] == '\0') {
		key[0] = 'U';
		key[1] = '\0';
		*zone_out = &ce_utc_zone;
		return;
	}

	length = strlen(file_name);
	if (length + 2U <= key_cap) {
		key[0] = 'F';
		memcpy(key + 1U, file_name, length + 1U);
	} else {
		key[0] = '\0';
	}

	found = ce_lookup_plain(file_name, &zone_index);
	if (found != NULL) {
		*zone_out = found;
	} else {
		*zone_out = &ce_system_unnamed_zone;
	}
}

/* Parses an RFC 5545 two-letter weekday token into 0 (Sunday) .. 6 (Saturday). */
static int
ce_parse_weekday_name(
	const char *text,
	size_t length,
	int *wday)
{
	static const char *const names[7] = {
		"SU", "MO", "TU", "WE", "TH", "FR", "SA"
	};
	int i;
	int cmp;

	/* Requires exactly two ASCII letters. */
	if (length != 2U)
		return 0;

	/* Matches one of the seven weekday codes case-insensitively. */
	for (i = 0; i < 7; i++) {
		cmp = ce_strncasecmp_ascii(text, names[i], 2U);
		if (cmp == 0) {
			*wday = i;
			return 1;
		}
	}

	/* Token is not a weekday name. */
	return 0;
}

/* Parses a non-zero signed decimal integer within [-max_abs, max_abs]. */
static int
ce_parse_signed_int(
	const char *text,
	size_t length,
	int max_abs,
	int *value)
{
	size_t pos;
	int sign;
	int mag;
	int digit;

	/* Requires a non-empty token. */
	if (length == 0U)
		return 0;

	pos = 0U;
	sign = 1;
	if (text[pos] == '+') {
		pos++;
	} else if (text[pos] == '-') {
		sign = -1;
		pos++;
	}

	/* Requires at least one digit after any sign. */
	if (pos >= length)
		return 0;

	/* Parses all remaining characters as ASCII digits within max_abs. */
	mag = 0;
	while (pos < length) {
		if (text[pos] < '0' || text[pos] > '9')
			return 0;
		digit = text[pos] - '0';
		if (digit > max_abs || mag > (max_abs - digit) / 10)
			return 0;
		mag = mag * 10 + digit;
		pos++;
	}

	/* Rejects zero ordinals such as 0SU or BYMONTHDAY=0. */
	if (mag == 0)
		return 0;

	*value = sign * mag;

	/* Parsed a non-zero integer inside the requested bound. */
	return 1;
}

/* Parses an RFC 5545 UTC UNTIL value (YYYYMMDDTHHMMSSZ) into an instant. */
static int
ce_parse_until_utc(
	const char *text,
	size_t length,
	int64_t *instant)
{
	struct ce_time utc;
	int ok;

	/* Requires the exact 16-byte UTC DATE-TIME form. */
	if (length != 16U)
		return 0;
	if (text[8] != 'T' && text[8] != 't')
		return 0;
	if (text[15] != 'Z' && text[15] != 'z')
		return 0;

	/* Parses each fixed-width date and time component. */
	ok = ce_parse_fixed_digits(text, 4U, &utc.year);
	if (!ok)
		return 0;
	ok = ce_parse_fixed_digits(text + 4U, 2U, &utc.month);
	if (!ok)
		return 0;
	ok = ce_parse_fixed_digits(text + 6U, 2U, &utc.day);
	if (!ok)
		return 0;
	ok = ce_parse_fixed_digits(text + 9U, 2U, &utc.hour);
	if (!ok)
		return 0;
	ok = ce_parse_fixed_digits(text + 11U, 2U, &utc.minute);
	if (!ok)
		return 0;
	ok = ce_parse_fixed_digits(text + 13U, 2U, &utc.second);
	if (!ok)
		return 0;

	/* Rejects invalid calendar dates or second 60. */
	ok = ce_time_valid(&utc);
	if (!ok)
		return 0;

	*instant = ce_clock_to_sec(&utc);

	/* Succeeded: converted UNTIL to a UTC instant. */
	return 1;
}

/* Parses one BYDAY value (optional non-zero ordinal in -5..5 + weekday). */
static int
ce_parse_byday(
	const char *text,
	size_t length,
	int *has_ord,
	int *ord,
	int *wday)
{
	int ok;

	/* Requires at least the two-letter weekday suffix. */
	if (length < 2U)
		return 0;

	/* Parses the trailing two-letter weekday code. */
	ok = ce_parse_weekday_name(text + length - 2U, 2U, wday);
	if (!ok)
		return 0;

	/* Accepts a bare weekday when no prefix precedes it. */
	if (length == 2U) {
		*has_ord = 0;
		*ord = 0;
		return 1;
	}

	/* Parses the non-zero ordinal prefix within -5..5. */
	ok = ce_parse_signed_int(text, length - 2U, 5, ord);
	if (!ok)
		return 0;

	*has_ord = 1;

	/* Succeeded: parsed a single numbered BYDAY item. */
	return 1;
}

/* Parses BYMONTHDAY as either 1 day or 7 consecutive same-sign days. */
static int
ce_parse_bymonthday(
	const char *text,
	size_t length,
	int days[7],
	int *count)
{
	size_t pos;
	size_t start;
	int found;
	int i;
	int ok;

	/* Rejects empty values. */
	if (length == 0U)
		return 0;

	/* Splits comma-separated signed day numbers up to seven items. */
	pos = 0U;
	found = 0;
	while (pos <= length) {
		start = pos;
		while (pos < length && text[pos] != ',')
			pos++;

		if (found >= 7)
			return 0;

		ok = ce_parse_signed_int(text + start, pos - start, 31, &days[found]);
		if (!ok)
			return 0;
		found++;

		if (pos == length)
			break;
		pos++;
	}

	/* Allows only a single day or seven consecutive same-sign days. */
	if (found == 1) {
		*count = 1;
		return 1;
	}

	if (found != 7)
		return 0;

	for (i = 1; i < 7; i++) {
		if (days[i] != days[i - 1] + 1)
			return 0;
	}

	if ((days[0] < 0 && days[6] > 0) || (days[0] > 0 && days[6] < 0))
		return 0;

	*count = 7;

	/* Succeeded: parsed seven consecutive month days. */
	return 1;
}

/* Parses the restricted yearly RRULE subset accepted by ce_zone_new. */
static int
ce_parse_vz_rule(
	const char *text,
	struct ce_vz_rule *rule)
{
	const char *pos;
	const char *eq;
	const char *end;
	size_t key_len;
	size_t val_len;
	int has_freq;
	int has_interval;
	int has_month;
	int has_byday;
	int has_ord;
	int has_mday;
	int parsed_val;
	const char *num_end;
	int key_match;
	int val_match;
	int ok;

	memset(rule, 0, sizeof(*rule));
	if (text == NULL || text[0] == '\0')
		return 0;

	has_freq = 0;
	has_interval = 0;
	has_month = 0;
	has_byday = 0;
	has_ord = 0;
	has_mday = 0;

	/* Scans semicolon-separated NAME=VALUE rule parts. */
	pos = text;
	while (1) {
		end = pos;
		while (*end != '\0' && *end != ';')
			end++;

		/* Rejects empty parts (leading, trailing, or doubled semicolons). */
		if (end == pos)
			return 0;

		eq = pos;
		while (eq < end && *eq != '=')
			eq++;
		if (eq == pos || eq == end || eq + 1 == end)
			return 0;

		key_len = (size_t)(eq - pos);
		val_len = (size_t)(end - (eq + 1));

		/* Classifies the rule keyword and validates its value once. */
		key_match = 0;
		if (key_len == 4U) {
			val_match = ce_strncasecmp_ascii(pos, "FREQ", 4U);
			if (val_match == 0)
				key_match = 1;
		} else if (key_len == 8U) {
			val_match = ce_strncasecmp_ascii(pos, "INTERVAL", 8U);
			if (val_match == 0)
				key_match = 2;
		} else if (key_len == 7U) {
			val_match = ce_strncasecmp_ascii(pos, "BYMONTH", 7U);
			if (val_match == 0)
				key_match = 3;
		} else if (key_len == 5U) {
			val_match = ce_strncasecmp_ascii(pos, "BYDAY", 5U);
			if (val_match == 0) {
				key_match = 4;
			} else {
				val_match = ce_strncasecmp_ascii(pos, "COUNT", 5U);
				if (val_match == 0) {
					key_match = 6;
				} else {
					val_match = ce_strncasecmp_ascii(pos, "UNTIL", 5U);
					if (val_match == 0)
						key_match = 7;
				}
			}
		} else if (key_len == 10U) {
			val_match = ce_strncasecmp_ascii(pos, "BYMONTHDAY", 10U);
			if (val_match == 0)
				key_match = 5;
		}

		/* Applies the matched rule keyword or rejects unknown keywords. */
		switch (key_match) {
		case 1:
			if (has_freq || val_len != 6U)
				return 0;
			val_match = ce_strncasecmp_ascii(eq + 1, "YEARLY", 6U);
			if (val_match != 0)
				return 0;
			has_freq = 1;
			break;
		case 2:
			if (has_interval)
				return 0;
			num_end = ce_parse_uint(eq + 1, 1, &parsed_val);
			if (num_end != end || parsed_val != 1)
				return 0;
			has_interval = 1;
			break;
		case 3:
			if (has_month)
				return 0;
			num_end = ce_parse_uint(eq + 1, 12, &parsed_val);
			if (num_end != end || parsed_val < 1)
				return 0;
			rule->month = parsed_val;
			has_month = 1;
			break;
		case 4:
			if (has_byday)
				return 0;
			ok = ce_parse_byday(eq + 1, val_len, &has_ord,
					    &rule->byday_ord, &rule->byday_wday);
			if (!ok)
				return 0;
			has_byday = 1;
			break;
		case 5:
			if (has_mday)
				return 0;
			ok = ce_parse_bymonthday(eq + 1, val_len,
						 rule->monthdays, &rule->monthday_count);
			if (!ok)
				return 0;
			has_mday = 1;
			break;
		case 6:
			if (rule->has_count || rule->has_until)
				return 0;
			num_end = ce_parse_uint(eq + 1, INT_MAX, &parsed_val);
			if (num_end != end || parsed_val < 1)
				return 0;
			rule->has_count = 1;
			rule->count = parsed_val;
			break;
		case 7:
			if (rule->has_until || rule->has_count)
				return 0;
			ok = ce_parse_until_utc(eq + 1, val_len, &rule->until_instant);
			if (!ok)
				return 0;
			rule->has_until = 1;
			break;
		default:
			return 0;
		}

		if (*end == '\0')
			break;
		pos = end + 1;
	}

	/* Validates that FREQ=YEARLY, BYMONTH, and one supported day form appear. */
	if (!has_freq || !has_month)
		return 0;

	if (has_byday && has_ord && !has_mday) {
		rule->kind = CE_VZ_RULE_BYDAY;
		return 1;
	}

	if (!has_byday && has_mday && rule->monthday_count == 1) {
		rule->kind = CE_VZ_RULE_MONTHDAY;
		return 1;
	}

	if (has_byday && !has_ord && has_mday && rule->monthday_count == 7) {
		rule->kind = CE_VZ_RULE_WEEK_WINDOW;
		return 1;
	}

	/* Rule parts do not form one of the three supported combinations. */
	return 0;
}

/* Resolves the matching day of month (1..31) for a parsed VTIMEZONE rule, or 0. */
static int
ce_vz_rule_day(
	int year,
	const struct ce_vz_rule *rule)
{
	int max_day;
	int first_wday;
	int first_match;
	int last_match;
	int day;
	int cand;
	int wday;
	int i;

	max_day = ce_month_days(year, rule->month);

	/* Resolves numbered BYDAY (positive from month start, negative from month end). */
	if (rule->kind == CE_VZ_RULE_BYDAY) {
		first_wday = ce_weekday_of(ce_days(year, rule->month, 1));
		first_match = 1 + (rule->byday_wday - first_wday + 7) % 7;
		if (rule->byday_ord > 0) {
			day = first_match + 7 * (rule->byday_ord - 1);
			if (day > max_day)
				return 0;
			return day;
		}

		last_match = first_match;
		while (last_match + 7 <= max_day)
			last_match += 7;
		day = last_match + 7 * (rule->byday_ord + 1);
		if (day < 1)
			return 0;
		return day;
	}

	/* Resolves a single positive or negative BYMONTHDAY. */
	if (rule->kind == CE_VZ_RULE_MONTHDAY) {
		if (rule->monthdays[0] > 0) {
			day = rule->monthdays[0];
		} else {
			day = max_day + 1 + rule->monthdays[0];
		}

		if (day < 1 || day > max_day)
			return 0;
		return day;
	}

	/* Finds the unique day matching byday_wday among seven consecutive month days. */
	first_wday = ce_weekday_of(ce_days(year, rule->month, 1));
	for (i = 0; i < 7; i++) {
		if (rule->monthdays[i] > 0) {
			cand = rule->monthdays[i];
		} else {
			cand = max_day + 1 + rule->monthdays[i];
		}

		if (cand < 1 || cand > max_day)
			continue;

		wday = (first_wday + (cand - 1)) % 7;
		if (wday == rule->byday_wday)
			return cand;
	}

	/* No day in the seven-day window exists in this month with that weekday. */
	return 0;
}

/* Records one observance onset into pre-1970 state or the 1970..2100 list. */
static int
ce_trans_record(
	struct ce_trans_list *list,
	int64_t instant,
	int east,
	int daylight,
	int64_t range_end)
{
	struct ce_transition *grown;
	size_t new_cap;

	/* Tracks the latest onset strictly before 1970-01-01T00:00:00Z. */
	if (instant < 0) {
		if (!list->has_pre || instant >= list->pre_instant) {
			list->has_pre = 1;
			list->pre_instant = instant;
			list->pre_east = east;
			list->pre_daylight = daylight;
		}
		return 0;
	}

	/* Ignores onsets past the end of year 2100. */
	if (instant >= range_end)
		return 0;

	/* Grows the transition array when full. */
	if (list->count == list->capacity) {
		if (list->capacity == 0U) {
			new_cap = 32U;
		} else {
			if (list->capacity > SIZE_MAX / 2U / sizeof(*grown))
				return ENOMEM;
			new_cap = list->capacity * 2U;
		}

		grown = realloc(list->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->items = grown;
		list->capacity = new_cap;
	}

	list->items[list->count].instant = instant;
	list->items[list->count].east = east;
	list->items[list->count].daylight = daylight;
	list->items[list->count].order = list->count;
	list->count++;

	/* Succeeded: transition recorded. */
	return 0;
}

/* Compares two transitions by instant, breaking ties by insertion order. */
static int
ce_trans_compare(
	const void *left,
	const void *right)
{
	const struct ce_transition *a;
	const struct ce_transition *b;

	a = left;
	b = right;
	if (a->instant < b->instant)
		return -1;
	if (a->instant > b->instant)
		return 1;
	if (a->order < b->order)
		return -1;
	if (a->order > b->order)
		return 1;

	/* Identical transitions. */
	return 0;
}

/* Validates and expands one observance (DTSTART, RRULE, RDATEs) into list. */
static int
ce_expand_observance(
	struct ce_trans_list *list,
	const struct ce_observance *obs,
	int64_t range_end)
{
	struct ce_vz_rule rule;
	struct ce_time cand;
	int64_t start_instant;
	int64_t inst;
	int valid;
	int daylight;
	int year;
	int day;
	int occ_count;
	size_t i;
	int error;

	/* Enforces per-observance RDATE limit and validates offsets and DTSTART. */
	if (obs->date_count > CE_RDATE_MAX)
		return EMSGSIZE;
	if (obs->date_count > 0U && obs->dates == NULL)
		return EINVAL;
	if (obs->from < -CE_OFFSET_LIMIT || obs->from > CE_OFFSET_LIMIT)
		return EINVAL;
	if (obs->to < -CE_OFFSET_LIMIT || obs->to > CE_OFFSET_LIMIT)
		return EINVAL;

	valid = ce_time_valid(&obs->start);
	if (!valid)
		return EINVAL;

	/* Validates every explicit RDATE before modifying list. */
	for (i = 0U; i < obs->date_count; i++) {
		valid = ce_time_valid(&obs->dates[i]);
		if (!valid)
			return EINVAL;
	}

	/* Parses the optional RRULE before expanding any onsets. */
	memset(&rule, 0, sizeof(rule));
	if (obs->rule != NULL) {
		valid = ce_parse_vz_rule(obs->rule, &rule);
		if (!valid)
			return EINVAL;
	}

	daylight = 0;
	if (obs->daylight != 0)
		daylight = 1;

	/* Records DTSTART, which always counts as the first occurrence. */
	start_instant = ce_clock_to_sec(&obs->start) - (int64_t)obs->from;
	error = ce_trans_record(list, start_instant, obs->to, daylight, range_end);
	if (error != 0)
		return error;

	/* Expands the yearly RRULE from DTSTART's year through 2101. */
	if (obs->rule != NULL) {
		occ_count = 1;
		for (year = obs->start.year; year <= CE_CUSTOM_END_YEAR; year++) {
			if (rule.has_count && occ_count >= rule.count)
				break;

			day = ce_vz_rule_day(year, &rule);
			if (day == 0)
				continue;

			cand.year = year;
			cand.month = rule.month;
			cand.day = day;
			cand.hour = obs->start.hour;
			cand.minute = obs->start.minute;
			cand.second = obs->start.second;
			inst = ce_clock_to_sec(&cand) - (int64_t)obs->from;

			/* Skips candidates before DTSTART and does not double-count DTSTART. */
			if (inst <= start_instant)
				continue;

			if (rule.has_until && inst > rule.until_instant)
				break;

			occ_count++;
			error = ce_trans_record(list, inst, obs->to, daylight, range_end);
			if (error != 0)
				return error;
		}
	}

	/* Records every explicit RDATE onset in TZOFFSETFROM clock. */
	for (i = 0U; i < obs->date_count; i++) {
		inst = ce_clock_to_sec(&obs->dates[i]) - (int64_t)obs->from;
		error = ce_trans_record(list, inst, obs->to, daylight, range_end);
		if (error != 0)
			return error;
	}

	/* Succeeded: observance onsets expanded cleanly. */
	return 0;
}

/* Ensures buf has capacity for at least extra additional bytes plus NUL. */
static int
ce_buf_reserve(
	struct ce_buf *buf,
	size_t extra)
{
	char *grown;
	size_t needed;
	size_t new_cap;

	/* Checks size arithmetic against overflow. */
	if (extra > SIZE_MAX - buf->length - 1U)
		return ENOMEM;

	needed = buf->length + extra + 1U;
	if (needed <= buf->capacity)
		return 0;

	/* Doubles buffer capacity until it covers needed bytes. */
	new_cap = buf->capacity;
	if (new_cap == 0U)
		new_cap = 256U;
	while (new_cap < needed) {
		if (new_cap > SIZE_MAX / 2U) {
			new_cap = needed;
			break;
		}
		new_cap *= 2U;
	}

	grown = realloc(buf->data, new_cap);
	if (grown == NULL)
		return ENOMEM;

	buf->data = grown;
	buf->capacity = new_cap;

	/* Succeeded: buffer now holds at least needed bytes. */
	return 0;
}

/* Appends raw bytes to buf and maintains NUL termination. */
static int
ce_buf_append_raw(
	struct ce_buf *buf,
	const char *bytes,
	size_t length)
{
	int error;

	/* Reserves space for the incoming slice. */
	error = ce_buf_reserve(buf, length);
	if (error != 0)
		return error;

	if (length > 0U)
		memcpy(buf->data + buf->length, bytes, length);
	buf->length += length;
	buf->data[buf->length] = '\0';

	/* Succeeded: bytes appended to buffer. */
	return 0;
}

/* Appends one logical iCalendar line folded at 75 octets with CRLF endings. */
static int
ce_buf_append_line(
	struct ce_buf *buf,
	const char *line,
	size_t length)
{
	size_t pos;
	size_t limit;
	size_t chunk;
	int error;

	/* Emits slices of at most 75 octets (74 payload bytes after a fold space). */
	pos = 0U;
	limit = CE_ICS_FOLD_LIMIT;
	while (pos < length) {
		if (pos > 0U) {
			error = ce_buf_append_raw(buf, "\r\n ", 3U);
			if (error != 0)
				return error;
			limit = CE_ICS_FOLD_LIMIT - 1U;
		}

		chunk = length - pos;
		if (chunk > limit) {
			chunk = limit;

			/* Avoids splitting inside a multi-byte UTF-8 sequence. */
			while (chunk > 1U &&
			       (((unsigned char)line[pos + chunk]) & 0xC0U) == 0x80U)
				chunk--;
		}

		error = ce_buf_append_raw(buf, line + pos, chunk);
		if (error != 0)
			return error;
		pos += chunk;
	}

	/* Terminates the line with CRLF. */
	error = ce_buf_append_raw(buf, "\r\n", 2U);
	if (error != 0)
		return error;

	/* Succeeded: folded line appended. */
	return 0;
}

/* Appends a NUL-terminated logical iCalendar line with 75-octet folding. */
static int
ce_buf_append_str_line(
	struct ce_buf *buf,
	const char *line)
{
	int error;

	/* Measures and folds the string line. */
	error = ce_buf_append_line(buf, line, strlen(line));
	if (error != 0)
		return error;

	/* Succeeded: string line appended. */
	return 0;
}

/* Formats an east-of-UTC offset in seconds as [+-]HHMM or [+-]HHMMSS. */
static void
ce_format_offset(
	int offset,
	char *out,
	size_t cap)
{
	char sign;
	int mag;
	int hours;
	int minutes;
	int seconds;

	/* Separates sign and magnitude. */
	if (offset < 0) {
		sign = '-';
		mag = -offset;
	} else {
		sign = '+';
		mag = offset;
	}

	hours = mag / 3600;
	minutes = (mag / 60) % 60;
	seconds = mag % 60;
	if (seconds != 0) {
		(void)snprintf(out, cap, "%c%02d%02d%02d", sign, hours, minutes, seconds);
	} else {
		(void)snprintf(out, cap, "%c%02d%02d", sign, hours, minutes);
	}
}

/* Formats a wall-clock reading as YYYYMMDDTHHMMSS. */
static void
ce_format_clock(
	const struct ce_time *clock,
	char *out,
	size_t cap)
{
	/* Formats the six calendar and clock components in basic ISO 8601 form. */
	(void)snprintf(out, cap, "%04d%02d%02dT%02d%02d%02d",
		       clock->year, clock->month, clock->day,
		       clock->hour, clock->minute, clock->second);
}

/* Releases an array of VTIMEZONE observance groups and their instant lists. */
static void
ce_comp_groups_free(
	struct ce_comp_group *groups,
	size_t count)
{
	size_t i;

	/* Frees each group's instant array before freeing the group table. */
	for (i = 0U; i < count; i++)
		free(groups[i].instants);
	free(groups);
}

/* Appends one transition to its matching (daylight, from_east, to_east) group. */
static int
ce_comp_groups_add(
	struct ce_comp_group **groups_ptr,
	size_t *count_ptr,
	int daylight,
	int from_east,
	int to_east,
	int64_t instant)
{
	struct ce_comp_group *groups;
	struct ce_comp_group *target;
	struct ce_comp_group *grown_groups;
	int64_t *grown_instants;
	size_t count;
	size_t i;
	size_t new_cap;

	groups = *groups_ptr;
	count = *count_ptr;
	target = NULL;

	/* Reuses an existing group with the same tuple and room under the RDATE cap. */
	for (i = 0U; i < count; i++) {
		if (groups[i].daylight == daylight &&
		    groups[i].from_east == from_east &&
		    groups[i].to_east == to_east &&
		    groups[i].count < CE_RDATE_MAX + 1U) {
			target = &groups[i];
			break;
		}
	}

	/* Appends a new group when no matching group has room. */
	if (target == NULL) {
		grown_groups = realloc(groups, (count + 1U) * sizeof(*grown_groups));
		if (grown_groups == NULL)
			return ENOMEM;

		groups = grown_groups;
		*groups_ptr = groups;
		target = &groups[count];
		target->daylight = daylight;
		target->from_east = from_east;
		target->to_east = to_east;
		target->instants = NULL;
		target->count = 0U;
		target->capacity = 0U;
		*count_ptr = count + 1U;
	}

	/* Grows the group's instant array when full. */
	if (target->count == target->capacity) {
		if (target->capacity == 0U) {
			new_cap = 16U;
		} else {
			new_cap = target->capacity * 2U;
		}

		grown_instants = realloc(target->instants, new_cap * sizeof(*grown_instants));
		if (grown_instants == NULL)
			return ENOMEM;

		target->instants = grown_instants;
		target->capacity = new_cap;
	}

	target->instants[target->count] = instant;
	target->count++;

	/* Succeeded: transition added to its observance group. */
	return 0;
}

/* Emits one grouped observance with DTSTART for its first onset and RDATE for the rest. */
static int
ce_emit_group(
	struct ce_buf *buf,
	const struct ce_comp_group *group)
{
	struct ce_buf rdate_line;
	struct ce_time clk;
	char stamp[24];
	char off_str[16];
	char line[64];
	size_t i;
	int error;

	/* Writes the component header, DTSTART, and offset properties. */
	if (group->daylight) {
		error = ce_buf_append_str_line(buf, "BEGIN:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(buf, "BEGIN:STANDARD");
	}

	if (error != 0)
		return error;

	ce_sec_to_clock(group->instants[0] + (int64_t)group->from_east, &clk);
	ce_format_clock(&clk, stamp, sizeof(stamp));
	(void)snprintf(line, sizeof(line), "DTSTART:%s", stamp);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	ce_format_offset(group->from_east, off_str, sizeof(off_str));
	(void)snprintf(line, sizeof(line), "TZOFFSETFROM:%s", off_str);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	ce_format_offset(group->to_east, off_str, sizeof(off_str));
	(void)snprintf(line, sizeof(line), "TZOFFSETTO:%s", off_str);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	/* Formats remaining onsets as one comma-separated folded RDATE property. */
	if (group->count > 1U) {
		memset(&rdate_line, 0, sizeof(rdate_line));
		error = ce_buf_append_raw(&rdate_line, "RDATE:", 6U);
		if (error != 0) {
			free(rdate_line.data);
			return error;
		}

		for (i = 1U; i < group->count; i++) {
			if (i > 1U) {
				error = ce_buf_append_raw(&rdate_line, ",", 1U);
				if (error != 0) {
					free(rdate_line.data);
					return error;
				}
			}

			ce_sec_to_clock(group->instants[i] + (int64_t)group->from_east, &clk);
			ce_format_clock(&clk, stamp, sizeof(stamp));
			error = ce_buf_append_raw(&rdate_line, stamp, strlen(stamp));
			if (error != 0) {
				free(rdate_line.data);
				return error;
			}
		}

		error = ce_buf_append_line(buf, rdate_line.data, rdate_line.length);
		free(rdate_line.data);
		if (error != 0)
			return error;
	}

	if (group->daylight) {
		error = ce_buf_append_str_line(buf, "END:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(buf, "END:STANDARD");
	}

	if (error != 0)
		return error;

	/* Succeeded: grouped observance written. */
	return 0;
}

/* Emits one yearly RRULE observance for an RRULE-eligible POSIX M rule. */
static int
ce_emit_posix_rrule(
	struct ce_buf *buf,
	const struct ce_posix_rule *rule,
	int daylight,
	int from_east,
	int to_east,
	int64_t min_instant)
{
	static const char *const weekdays[7] = {
		"SU", "MO", "TU", "WE", "TH", "FR", "SA"
	};
	struct ce_time clk;
	char stamp[24];
	char off_str[16];
	char line[96];
	int base_year;
	int month;
	int day;
	int year;
	int yday;
	int64_t floor_days;
	int64_t onset;
	int64_t year_start;
	int ord;
	int error;

	/* Finds the first yearly onset of this rule at or after min_instant. */
	floor_days = ce_floor_div(min_instant, CE_SECONDS_PER_DAY);
	ce_days_date(floor_days, &base_year, &month, &day);
	onset = min_instant;
	for (year = base_year - 1; year <= base_year + 2; year++) {
		year_start = ce_days(year, 1, 1) * CE_SECONDS_PER_DAY;
		yday = ce_posix_rule_yday(year, rule);
		onset = year_start +
			(int64_t)yday * CE_SECONDS_PER_DAY +
			(int64_t)rule->seconds - (int64_t)from_east;
		if (onset >= min_instant)
			break;
	}

	/* Emits the observance header, DTSTART, offsets, and yearly RRULE. */
	if (daylight) {
		error = ce_buf_append_str_line(buf, "BEGIN:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(buf, "BEGIN:STANDARD");
	}

	if (error != 0)
		return error;

	ce_sec_to_clock(onset + (int64_t)from_east, &clk);
	ce_format_clock(&clk, stamp, sizeof(stamp));
	(void)snprintf(line, sizeof(line), "DTSTART:%s", stamp);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	ce_format_offset(from_east, off_str, sizeof(off_str));
	(void)snprintf(line, sizeof(line), "TZOFFSETFROM:%s", off_str);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	ce_format_offset(to_east, off_str, sizeof(off_str));
	(void)snprintf(line, sizeof(line), "TZOFFSETTO:%s", off_str);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	if (rule->second == 5) {
		ord = -1;
	} else {
		ord = rule->second;
	}

	(void)snprintf(line, sizeof(line), "RRULE:FREQ=YEARLY;BYMONTH=%d;BYDAY=%d%s",
		       rule->first, ord, weekdays[rule->third]);
	error = ce_buf_append_str_line(buf, line);
	if (error != 0)
		return error;

	if (daylight) {
		error = ce_buf_append_str_line(buf, "END:DAYLIGHT");
	} else {
		error = ce_buf_append_str_line(buf, "END:STANDARD");
	}

	if (error != 0)
		return error;

	/* Succeeded: POSIX RRULE observance written. */
	return 0;
}

/* Reports whether both POSIX DST rules can be expressed directly as RRULEs. */
static int
ce_posix_rrule_eligible(
	const struct ce_posix_tz *posix)
{
	/* Requires both start and end rules to be M form with 0 <= time < 24h. */
	if (!posix->has_dst)
		return 0;
	if (posix->start.kind != CE_POSIX_MONTH || posix->end.kind != CE_POSIX_MONTH)
		return 0;
	if (posix->start.seconds < 0 || posix->start.seconds >= CE_SECONDS_PER_DAY)
		return 0;
	if (posix->end.seconds < 0 || posix->end.seconds >= CE_SECONDS_PER_DAY)
		return 0;

	/* Both rules map cleanly to yearly BYMONTH+BYDAY RRULEs. */
	return 1;
}
