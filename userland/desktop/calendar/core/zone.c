/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's time zone lookup and civil-time conversion (zone.h).
 *
 * Wraps the C library's generated time zone tables (zone-data.c) and the
 * CLDR Windows-to-IANA name tables (windows-zones.c) behind an immutable
 * lookup interface, and evaluates POSIX TZ rules past each zone's rule_from.
 */

#include "zone.h"

#include "windows-zones.h"
#include "zone-table.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* Maximum built-in table names held in static storage before falling back to calloc. */
#define CE_BUILTIN_STATIC_MAX 256U

/* Seconds in one solar day and the two-day probe span used by ce_zone_instant. */
#define CE_SECONDS_PER_DAY 86400
#define CE_PROBE_SPAN (2 * CE_SECONDS_PER_DAY)

/* Range limits for civil dates and POSIX TZ offsets and rule transition times. */
#define CE_YEAR_MIN 1
#define CE_YEAR_MAX 9999
#define CE_POSIX_OFFSET_MAX_HOURS 24
#define CE_POSIX_RULE_MAX_HOURS 167

/*
 * Kind of a ce_zone handle, deciding how offsets are resolved and whether
 * ce_zone_free owns its memory.
 */
enum ce_zone_kind {
	CE_ZONE_UTC = 0,
	CE_ZONE_TABLE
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
 * Internal representation of a time zone.  Built-in entries live for the
 * duration of the process and are never modified after initialization.
 */
struct ce_zone {
	enum ce_zone_kind kind;
	const char *name;
	const struct zed_tz_zone *table;
	unsigned int table_index;
	struct ce_posix_tz posix;
	int posix_ok;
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
	1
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

static int ce_ascii_lower(unsigned char ch);
static int ce_strcasecmp_ascii(const char *left, const char *right);
static int ce_is_leap_year(int year);
static int ce_month_days(int year, int month);
static int64_t ce_floor_div(int64_t value, int64_t divisor);
static int64_t ce_clock_to_sec(const struct ce_time *clock);
static void ce_sec_to_clock(int64_t local_sec, struct ce_time *clock);
static int ce_clocks_equal(const struct ce_time *left, const struct ce_time *right);
static const char *ce_parse_uint(const char *text, int max_value, int *number);
static const char *ce_parse_posix_name(const char *text);
static const char *ce_parse_posix_hms(const char *text, int max_hours, int *total_seconds);
static const char *ce_parse_posix_rule(const char *text, struct ce_posix_rule *rule);
static int ce_posix_parse(const char *text, struct ce_posix_tz *parsed);
static int ce_posix_rule_yday(int year, const struct ce_posix_rule *rule);
static int ce_posix_offset_at(const struct ce_posix_tz *parsed, int64_t instant, int *isdst);
static void ce_builtin_init(void);
static int ce_is_utc_alias(const char *name);
static const struct ce_zone *ce_lookup_plain(const char *name, unsigned int *zone_index_out);
static const struct ce_zone *ce_lookup_name(const char *name, unsigned int *zone_index_out);
static const char *ce_windows_table_find(const struct ce_windows_zone_row *rows, size_t count, const char *key);
static int ce_zone_offset_at(const struct ce_zone *zone, int64_t instant, int *isdst);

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
	int offset;
	int isdst;
	int64_t local_sec;

	/* Defaults a missing zone handle to UTC. */
	if (zone == NULL)
		zone = &ce_utc_zone;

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
		if (value > (max_value - digit) / 10)
			return NULL;
		value = value * 10 + digit;
		text++;
	}

	*number = value;

	/* Returns the pointer immediately after the last digit. */
	return text;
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
	weekday = (int)((month_start + 4) % 7);
	if (weekday < 0)
		weekday += 7;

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

	/* Scans the built-in names case-insensitively (table is ASCII-byte sorted). */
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
	int offset;

	/* Handles UTC immediately. */
	if (zone->kind == CE_ZONE_UTC) {
		if (isdst != NULL)
			*isdst = 0;
		return 0;
	}

	/* Handles pre-1970 instants with the zone's first_kind. */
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
