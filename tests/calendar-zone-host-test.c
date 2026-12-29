/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for Calendar core's time zone module (zone.h).
 *
 * Verifies:
 *   1. Every built-in name matches the tree's libc conversion at all
 *      transitions (+/- 1s) and monthly noon points from 1970 through 2090,
 *      while counting differences against the host's zoneinfo database.
 *   2. Instant/clock round trips, spring-forward gaps, fall-back overlaps,
 *      case-insensitive aliases, and leading-slash TZIDs.
 *   3. VTIMEZONE component generation -> ce_zone_new round trips across all
 *      built-in zones and start years, including Cairo's 24:00 transitions
 *      in 2024 and 2030, CRLF/75-octet folding, and <= 16 observances.
 *   4. Custom zones built with ce_zone_new (historical 1900/1950 STANDARDs,
 *      1601 Outlook rules, no pre-1970 transitions, BYMONTHDAY forms, COUNT
 *      and UNTIL).
 *   5. Windows time zone mappings for all 63 built-in names and CLDR rows.
 *   6. Invalid rules, limit ceilings (65 observances, 513 dates, BYDAY=0SU,
 *      year 10000, malformed names), and >= 5,000 single-byte RRULE mutations.
 *   7. Unnamed system time zones (such as TZ=<+0545>-5:45) and zone changes.
 */

#include "userland/desktop/calendar/core/windows-zones.h"
#include "userland/desktop/calendar/core/zone.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Reference functions backed by the tree's libc cut-out (libc-ref.o). */
unsigned int zed_ref_name_count(void);
const char *zed_ref_name_at(unsigned int index);
unsigned int zed_ref_zone_index(unsigned int name_index);
unsigned int zed_ref_zone_count(void);
void zed_ref_zone_info(unsigned int zone_index, uint32_t *rule_from, unsigned int *first, unsigned int *count);
uint32_t zed_ref_instant_at(unsigned int pos);
int zed_ref_clock(const char *tz_name, int64_t instant, int *year, int *month, int *day, int *hour, int *minute, int *second, int *east);

/* Maximum transitions recorded for one zone across 1970..2100. */
#define TEST_MAX_TRANS 512

/* Global test counters. */
static int test_failures;
static long test_checks;
static long test_host_diffs;

/* Parsed VTIMEZONE structure used to feed ce_zone_component output into ce_zone_new. */
struct parsed_vtz {
	char tzid[256];
	struct ce_observance obs[64];
	char *rules[64];
	struct ce_time *dates[64];
	size_t obs_count;
};

static void check(int ok, const char *what);
static int64_t make_utc(int year, int month, int day, int hour, int minute, int second);
static int host_zone_offset(const char *name, int64_t instant, int *east);
static size_t collect_libc_transitions(const char *name, unsigned int zone_index, int64_t end_instant, int64_t *out, size_t cap);
static size_t collect_ce_transitions(const struct ce_zone *zone, int64_t start_instant, int64_t end_instant, int64_t *out, size_t cap);
static void test_table_vs_libc(void);
static void test_roundtrip_and_dst(void);
static int parse_ics_offset(const char *text, int *offset);
static int parse_ics_clock(const char *text, struct ce_time *clock);
static void parsed_vtz_free(struct parsed_vtz *vtz);
static int parse_vtimezone_text(const char *text, size_t length, struct parsed_vtz *vtz);
static void test_component_roundtrip(void);
static void test_zone_new_cases(void);
static void test_windows_names(void);
static void test_invalid_and_fuzz(void);
static void test_system_unnamed(void);

/* Records one assertion outcome and logs the first 30 failures. */
static void
check(
	int ok,
	const char *what)
{
	test_checks++;
	if (!ok) {
		test_failures++;
		if (test_failures <= 30)
			printf("FAIL: %s\n", what);
	}
}

/* Converts a UTC date and time to seconds since 1970-01-01T00:00:00Z. */
static int64_t
make_utc(
	int year,
	int month,
	int day,
	int hour,
	int minute,
	int second)
{
	return ce_days(year, month, day) * 86400 +
	       (int64_t)hour * 3600 +
	       (int64_t)minute * 60 +
	       (int64_t)second;
}

/* Computes the host OS zoneinfo east-of-UTC offset for name at instant, if available. */
static int
host_zone_offset(
	const char *name,
	int64_t instant,
	int *east)
{
	char tz_buf[128];
	time_t value;
	struct tm tm_val;
	int64_t local_sec;

	(void)snprintf(tz_buf, sizeof(tz_buf), ":%s", name);
	if (setenv("TZ", tz_buf, 1) != 0)
		return 0;
	tzset();

	value = (time_t)instant;
	if (localtime_r(&value, &tm_val) == NULL)
		return 0;

	local_sec = make_utc(tm_val.tm_year + 1900,
			     tm_val.tm_mon + 1,
			     tm_val.tm_mday,
			     tm_val.tm_hour,
			     tm_val.tm_min,
			     tm_val.tm_sec);
	*east = (int)(local_sec - instant);
	return 1;
}

/* Collects all transitions of a libc zone from 1970 through end_instant. */
static size_t
collect_libc_transitions(
	const char *name,
	unsigned int zone_index,
	int64_t end_instant,
	int64_t *out,
	size_t cap)
{
	uint32_t rule_from;
	unsigned int first;
	unsigned int count;
	unsigned int i;
	size_t n;
	int64_t t;
	int64_t next;
	int64_t lo;
	int64_t hi;
	int64_t mid;
	int y;
	int mo;
	int d;
	int h;
	int mi;
	int s;
	int prev_east;
	int cur_east;
	int mid_east;
	const int64_t step = 5 * 86400;

	zed_ref_zone_info(zone_index, &rule_from, &first, &count);
	n = 0U;

	/* Adds every historical transition stored in the libc table. */
	for (i = 0U; i < count; i++) {
		t = (int64_t)zed_ref_instant_at(first + i);
		if (t <= end_instant && n < cap)
			out[n++] = t;
	}

	/* Scans past rule_from in 5-day strides and bisects every offset change. */
	t = (int64_t)rule_from;
	if (!zed_ref_clock(name, t, &y, &mo, &d, &h, &mi, &s, &prev_east))
		return n;

	while (t < end_instant) {
		next = t + step;
		if (next > end_instant)
			next = end_instant;
		if (!zed_ref_clock(name, next, &y, &mo, &d, &h, &mi, &s, &cur_east))
			break;

		if (cur_east != prev_east) {
			lo = t;
			hi = next;
			while (hi - lo > 1) {
				mid = lo + (hi - lo) / 2;
				(void)zed_ref_clock(name, mid, &y, &mo, &d, &h, &mi, &s, &mid_east);
				if (mid_east == prev_east) {
					lo = mid;
				} else {
					hi = mid;
				}
			}

			if (n < cap && (n == 0U || out[n - 1U] != hi))
				out[n++] = hi;
			prev_east = cur_east;
		}

		t = next;
	}

	return n;
}

/* Collects all transitions of a ce_zone in [start_instant, end_instant]. */
static size_t
collect_ce_transitions(
	const struct ce_zone *zone,
	int64_t start_instant,
	int64_t end_instant,
	int64_t *out,
	size_t cap)
{
	size_t n;
	int64_t t;
	int64_t next;
	int64_t lo;
	int64_t hi;
	int64_t mid;
	int prev_east;
	int cur_east;
	int mid_east;
	const int64_t step = 5 * 86400;

	n = 0U;
	t = start_instant;
	ce_zone_clock(zone, t, NULL, &prev_east);

	while (t < end_instant) {
		next = t + step;
		if (next > end_instant)
			next = end_instant;
		ce_zone_clock(zone, next, NULL, &cur_east);

		if (cur_east != prev_east) {
			lo = t;
			hi = next;
			while (hi - lo > 1) {
				mid = lo + (hi - lo) / 2;
				ce_zone_clock(zone, mid, NULL, &mid_east);
				if (mid_east == prev_east) {
					lo = mid;
				} else {
					hi = mid;
				}
			}

			if (n < cap && (n == 0U || out[n - 1U] != hi))
				out[n++] = hi;
			prev_east = cur_east;
		}

		t = next;
	}

	return n;
}

/* Test 1: compares all 63 built-in names against the tree's libc over 1970..2090. */
static void
test_table_vs_libc(
	void)
{
	unsigned int name_count;
	unsigned int zone_count;
	unsigned int i;
	unsigned int zidx;
	int64_t *zone_trans[64];
	size_t zone_trans_count[64];
	int64_t end_2090;
	const char *name;
	const struct ce_zone *zone;
	size_t ti;
	int delta;
	int year;
	int month;
	int64_t probe;
	struct ce_time clk;
	int ce_east;
	int ly;
	int lmo;
	int ld;
	int lh;
	int lmi;
	int ls;
	int libc_east;
	int host_east;
	int ok;
	char msg[160];

	name_count = zed_ref_name_count();
	zone_count = zed_ref_zone_count();
	check(name_count == 63U, "table has 63 names");
	check(zone_count <= 64U, "zone cache fits zone_count");

	memset(zone_trans, 0, sizeof(zone_trans));
	memset(zone_trans_count, 0, sizeof(zone_trans_count));
	end_2090 = make_utc(2090, 12, 31, 23, 59, 59);

	/* Compares every name against libc at transitions (+/- 1s) and monthly noons. */
	for (i = 0U; i < name_count; i++) {
		name = zed_ref_name_at(i);
		zidx = zed_ref_zone_index(i);
		zone = ce_zone_named(name);
		(void)snprintf(msg, sizeof(msg), "ce_zone_named(%s) non-NULL", name);
		check(zone != NULL, msg);
		if (zone == NULL)
			continue;

		/* Caches the libc transition list once per unique zone index. */
		if (zone_trans[zidx] == NULL) {
			zone_trans[zidx] = malloc(TEST_MAX_TRANS * sizeof(int64_t));
			check(zone_trans[zidx] != NULL, "alloc transition list");
			if (zone_trans[zidx] == NULL)
				break;
			zone_trans_count[zidx] = collect_libc_transitions(name,
									  zidx,
									  end_2090,
									  zone_trans[zidx],
									  TEST_MAX_TRANS);
		}

		/* Checks pre-1970 behavior against libc. */
		probe = make_utc(1955, 6, 15, 12, 0, 0);
		ce_zone_clock(zone, probe, &clk, &ce_east);
		ok = zed_ref_clock(name, probe, &ly, &lmo, &ld, &lh, &lmi, &ls, &libc_east);
		check(ok && clk.year == ly && clk.month == lmo && clk.day == ld &&
		      clk.hour == lh && clk.minute == lmi && clk.second == ls &&
		      ce_east == libc_east, "pre-1970 matches libc");

		/* Checks +/- 1 second around every transition in 1970..2090. */
		for (ti = 0U; ti < zone_trans_count[zidx]; ti++) {
			for (delta = -1; delta <= 1; delta++) {
				probe = zone_trans[zidx][ti] + (int64_t)delta;
				ce_zone_clock(zone, probe, &clk, &ce_east);
				ok = zed_ref_clock(name, probe, &ly, &lmo, &ld, &lh, &lmi, &ls, &libc_east);
				if (!(ok && clk.year == ly && clk.month == lmo && clk.day == ld &&
				      clk.hour == lh && clk.minute == lmi && clk.second == ls &&
				      ce_east == libc_east)) {
					(void)snprintf(msg, sizeof(msg),
						       "libc mismatch %s at %lld",
						       name, (long long)probe);
					check(0, msg);
				} else {
					test_checks++;
				}

				if (host_zone_offset(name, probe, &host_east) &&
				    host_east != ce_east)
					test_host_diffs++;
			}
		}

		/* Checks the 1st of every month at 12:00:00 UTC from 1970 through 2090. */
		for (year = 1970; year <= 2090; year++) {
			for (month = 1; month <= 12; month++) {
				probe = make_utc(year, month, 1, 12, 0, 0);
				ce_zone_clock(zone, probe, &clk, &ce_east);
				ok = zed_ref_clock(name, probe, &ly, &lmo, &ld, &lh, &lmi, &ls, &libc_east);
				if (!(ok && clk.year == ly && clk.month == lmo && clk.day == ld &&
				      clk.hour == lh && clk.minute == lmi && clk.second == ls &&
				      ce_east == libc_east)) {
					(void)snprintf(msg, sizeof(msg),
						       "monthly mismatch %s %04d-%02d",
						       name, year, month);
					check(0, msg);
				} else {
					test_checks++;
				}

				if (host_zone_offset(name, probe, &host_east) &&
				    host_east != ce_east)
					test_host_diffs++;
			}
		}
	}

	for (i = 0U; i < zone_count; i++)
		free(zone_trans[i]);
}

/* Test 2: checks instant <-> clock round trips, DST gaps/overlaps, and name aliases. */
static void
test_roundtrip_and_dst(
	void)
{
	const struct ce_zone *ny;
	const struct ce_zone *syd;
	const struct ce_zone *cairo;
	const struct ce_zone *zone;
	struct ce_time clk;
	struct ce_time back;
	int64_t inst;
	int64_t rt_inst;
	unsigned how;
	int east;
	int y;
	int mo;
	int d;
	unsigned int i;
	int64_t days;

	/* Checks ce_days <-> ce_days_date across boundary years 1..9999. */
	days = ce_days(1, 1, 1);
	ce_days_date(days, &y, &mo, &d);
	check(y == 1 && mo == 1 && d == 1, "ce_days roundtrip 0001-01-01");

	days = ce_days(1970, 1, 1);
	check(days == 0, "ce_days 1970-01-01 == 0");

	days = ce_days(2000, 2, 29);
	ce_days_date(days, &y, &mo, &d);
	check(y == 2000 && mo == 2 && d == 29, "ce_days roundtrip 2000-02-29");

	days = ce_days(9999, 12, 31);
	ce_days_date(days, &y, &mo, &d);
	check(y == 9999 && mo == 12 && d == 31, "ce_days roundtrip 9999-12-31");

	/* Checks case-insensitive lookups, UTC aliases, and leading-slash TZIDs. */
	check(ce_zone_named("UTC") == ce_zone_utc(), "UTC alias");
	check(ce_zone_named("Etc/UTC") == ce_zone_utc(), "Etc/UTC alias");
	check(ce_zone_named("GMT") == ce_zone_utc(), "GMT alias");
	check(ce_zone_named("Z") == ce_zone_utc(), "Z alias");
	check(ce_zone_named("utc") == ce_zone_utc(), "lowercase utc alias");
	check(ce_zone_named("z") == ce_zone_utc(), "lowercase z alias");
	check(strcmp(ce_zone_name(ce_zone_utc()), "UTC") == 0, "UTC zone name");

	zone = ce_zone_named("asia/tokyo");
	check(zone != NULL && strcmp(ce_zone_name(zone), "Asia/Tokyo") == 0,
	      "case-insensitive Asia/Tokyo");

	zone = ce_zone_named("/example.org/2020/Asia/Tokyo");
	check(zone != NULL && strcmp(ce_zone_name(zone), "Asia/Tokyo") == 0,
	      "leading slash 2-segment suffix");

	zone = ce_zone_named("/Asia/Tokyo");
	check(zone != NULL && strcmp(ce_zone_name(zone), "Asia/Tokyo") == 0,
	      "leading single slash 2-segment suffix");

	zone = ce_zone_named("/example.org/2020/Etc/UTC");
	check(zone == ce_zone_utc(), "leading slash Etc/UTC");

	/* Checks ordinary instant <-> clock round trips for all 63 built-in names. */
	for (i = 0U; i < zed_ref_name_count(); i++) {
		zone = ce_zone_named(zed_ref_name_at(i));
		check(zone != NULL, "named lookup for roundtrip");
		if (zone == NULL)
			continue;

		inst = make_utc(2026, 1, 15, 10, 30, 45);
		ce_zone_clock(zone, inst, &clk, &east);
		rt_inst = ce_zone_instant(zone, &clk, &how);
		check(rt_inst == inst && how == CE_CLOCK_ONCE, "winter roundtrip");

		inst = make_utc(2026, 7, 15, 10, 30, 45);
		ce_zone_clock(zone, inst, &clk, &east);
		rt_inst = ce_zone_instant(zone, &clk, &how);
		check(rt_inst == inst && how == CE_CLOCK_ONCE, "summer roundtrip");
	}

	/* Checks New York 2027-03-14 02:30 (skipped: uses pre-change EST -0500). */
	ny = ce_zone_named("America/New_York");
	check(ny != NULL, "New York lookup");
	clk.year = 2027;
	clk.month = 3;
	clk.day = 14;
	clk.hour = 2;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(ny, &clk, &how);
	check(how == CE_CLOCK_SKIPPED, "NY 2027-03-14 02:30 is SKIPPED");
	check(inst == make_utc(2027, 3, 14, 7, 30, 0),
	      "NY 2027-03-14 02:30 instant uses EST (-0500)");
	ce_zone_clock(ny, inst, &back, &east);
	check(back.year == 2027 && back.month == 3 && back.day == 14 &&
	      back.hour == 3 && back.minute == 30 && back.second == 0 &&
	      east == -14400, "NY skipped instant renders as 03:30 EDT");

	/* Checks New York 2027-11-07 01:30 (repeated: picks first EDT occurrence). */
	clk.year = 2027;
	clk.month = 11;
	clk.day = 7;
	clk.hour = 1;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(ny, &clk, &how);
	check(how == CE_CLOCK_TWICE, "NY 2027-11-07 01:30 is TWICE");
	check(inst == make_utc(2027, 11, 7, 5, 30, 0),
	      "NY 2027-11-07 01:30 instant is first (EDT -0400)");
	ce_zone_clock(ny, inst, &back, &east);
	check(back.hour == 1 && back.minute == 30 && east == -14400,
	      "NY twice instant renders as 01:30 EDT");

	/* Checks Southern Hemisphere (Sydney) and Cairo DST gaps and overlaps. */
	syd = ce_zone_named("Australia/Sydney");
	clk.year = 2027;
	clk.month = 10;
	clk.day = 3;
	clk.hour = 2;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(syd, &clk, &how);
	check(how == CE_CLOCK_SKIPPED && inst == make_utc(2027, 10, 2, 16, 30, 0),
	      "Sydney 2027-10-03 02:30 SKIPPED");

	clk.year = 2027;
	clk.month = 4;
	clk.day = 4;
	clk.hour = 2;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(syd, &clk, &how);
	check(how == CE_CLOCK_TWICE && inst == make_utc(2027, 4, 3, 15, 30, 0),
	      "Sydney 2027-04-04 02:30 TWICE first");

	cairo = ce_zone_named("Africa/Cairo");
	clk.year = 2024;
	clk.month = 4;
	clk.day = 26;
	clk.hour = 0;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(cairo, &clk, &how);
	check(how == CE_CLOCK_SKIPPED && inst == make_utc(2024, 4, 25, 22, 30, 0),
	      "Cairo 2024-04-26 00:30 SKIPPED");

	clk.year = 2024;
	clk.month = 10;
	clk.day = 31;
	clk.hour = 23;
	clk.minute = 30;
	clk.second = 0;
	inst = ce_zone_instant(cairo, &clk, &how);
	check(how == CE_CLOCK_TWICE && inst == make_utc(2024, 10, 31, 20, 30, 0),
	      "Cairo 2024-10-31 23:30 TWICE first");
}

/* Parses an RFC 5545 UTC-OFFSET string ([+-]HHMM[SS]) for the VTIMEZONE test parser. */
static int
parse_ics_offset(
	const char *text,
	int *offset)
{
	int sign;
	size_t len;
	int h;
	int m;
	int s;

	len = strlen(text);
	if (len != 5U && len != 7U)
		return 0;
	if (text[0] == '+') {
		sign = 1;
	} else if (text[0] == '-') {
		sign = -1;
	} else {
		return 0;
	}

	h = (text[1] - '0') * 10 + (text[2] - '0');
	m = (text[3] - '0') * 10 + (text[4] - '0');
	s = 0;
	if (len == 7U)
		s = (text[5] - '0') * 10 + (text[6] - '0');
	*offset = sign * (h * 3600 + m * 60 + s);
	return 1;
}

/* Parses an RFC 5545 local DATE-TIME string (YYYYMMDDTHHMMSS) for the test parser. */
static int
parse_ics_clock(
	const char *text,
	struct ce_time *clock)
{
	int n;

	if (strlen(text) != 15U || text[8] != 'T')
		return 0;
	n = sscanf(text, "%4d%2d%2dT%2d%2d%2d",
		   &clock->year, &clock->month, &clock->day,
		   &clock->hour, &clock->minute, &clock->second);
	return n == 6 && ce_time_valid(clock);
}

/* Releases memory held by a parsed_vtz struct. */
static void
parsed_vtz_free(
	struct parsed_vtz *vtz)
{
	size_t i;

	for (i = 0U; i < vtz->obs_count; i++) {
		free(vtz->rules[i]);
		free(vtz->dates[i]);
	}
	memset(vtz, 0, sizeof(*vtz));
}

/* Validates CRLF and 75-octet folding, unfolds, and parses a VTIMEZONE block. */
static int
parse_vtimezone_text(
	const char *text,
	size_t length,
	struct parsed_vtz *vtz)
{
	char *unfolded;
	size_t ulen;
	size_t pos;
	size_t line_len;
	int in_vtz;
	int in_obs;
	size_t idx;
	char *line;
	char *next;
	char *tok;
	char *comma;
	struct ce_time dt;
	struct ce_time *grown;
	size_t cap[64];

	memset(vtz, 0, sizeof(*vtz));
	memset(cap, 0, sizeof(cap));
	if (length == 0U || strlen(text) != length)
		return 0;

	/* Verifies CRLF endings and 75-octet physical line limit, and unfolds. */
	unfolded = malloc(length + 1U);
	if (unfolded == NULL)
		return 0;

	ulen = 0U;
	pos = 0U;
	line_len = 0U;
	while (pos < length) {
		if (text[pos] == '\r') {
			if (pos + 1U >= length || text[pos + 1U] != '\n') {
				free(unfolded);
				return 0;
			}
			if (line_len > 75U) {
				free(unfolded);
				return 0;
			}
			pos += 2U;
			if (pos < length && (text[pos] == ' ' || text[pos] == '\t')) {
				pos++;
				line_len = 1U;
			} else {
				unfolded[ulen++] = '\n';
				line_len = 0U;
			}
		} else if (text[pos] == '\n') {
			free(unfolded);
			return 0;
		} else {
			unfolded[ulen++] = text[pos++];
			line_len++;
		}
	}
	if (line_len != 0U) {
		free(unfolded);
		return 0;
	}
	unfolded[ulen] = '\0';

	/* Parses each unfolded logical property line. */
	in_vtz = 0;
	in_obs = 0;
	idx = 0U;
	line = unfolded;
	while (*line != '\0') {
		next = strchr(line, '\n');
		if (next == NULL)
			break;
		*next = '\0';

		if (strcmp(line, "BEGIN:VTIMEZONE") == 0) {
			in_vtz = 1;
		} else if (strcmp(line, "END:VTIMEZONE") == 0) {
			in_vtz = 0;
		} else if (in_vtz && !in_obs && strncmp(line, "TZID:", 5U) == 0) {
			(void)snprintf(vtz->tzid, sizeof(vtz->tzid), "%s", line + 5U);
		} else if (in_vtz && !in_obs &&
			   (strcmp(line, "BEGIN:STANDARD") == 0 ||
			    strcmp(line, "BEGIN:DAYLIGHT") == 0)) {
			if (vtz->obs_count >= 64U) {
				free(unfolded);
				parsed_vtz_free(vtz);
				return 0;
			}
			idx = vtz->obs_count;
			memset(&vtz->obs[idx], 0, sizeof(vtz->obs[idx]));
			vtz->obs[idx].daylight = strcmp(line, "BEGIN:DAYLIGHT") == 0 ? 1 : 0;
			in_obs = 1;
		} else if (in_obs &&
			   (strcmp(line, "END:STANDARD") == 0 ||
			    strcmp(line, "END:DAYLIGHT") == 0)) {
			vtz->obs_count++;
			in_obs = 0;
		} else if (in_obs && strncmp(line, "DTSTART:", 8U) == 0) {
			if (!parse_ics_clock(line + 8U, &vtz->obs[idx].start)) {
				free(unfolded);
				parsed_vtz_free(vtz);
				return 0;
			}
		} else if (in_obs && strncmp(line, "TZOFFSETFROM:", 13U) == 0) {
			if (!parse_ics_offset(line + 13U, &vtz->obs[idx].from)) {
				free(unfolded);
				parsed_vtz_free(vtz);
				return 0;
			}
		} else if (in_obs && strncmp(line, "TZOFFSETTO:", 11U) == 0) {
			if (!parse_ics_offset(line + 11U, &vtz->obs[idx].to)) {
				free(unfolded);
				parsed_vtz_free(vtz);
				return 0;
			}
		} else if (in_obs && strncmp(line, "RRULE:", 6U) == 0) {
			vtz->rules[idx] = malloc(strlen(line + 6U) + 1U);
			if (vtz->rules[idx] == NULL) {
				free(unfolded);
				parsed_vtz_free(vtz);
				return 0;
			}
			strcpy(vtz->rules[idx], line + 6U);
			vtz->obs[idx].rule = vtz->rules[idx];
		} else if (in_obs && strncmp(line, "RDATE:", 6U) == 0) {
			tok = line + 6U;
			while (*tok != '\0') {
				comma = strchr(tok, ',');
				if (comma != NULL)
					*comma = '\0';
				if (!parse_ics_clock(tok, &dt)) {
					free(unfolded);
					parsed_vtz_free(vtz);
					return 0;
				}
				if (vtz->obs[idx].date_count == cap[idx]) {
					cap[idx] = cap[idx] == 0U ? 16U : cap[idx] * 2U;
					grown = realloc(vtz->dates[idx],
							cap[idx] * sizeof(*grown));
					if (grown == NULL) {
						free(unfolded);
						parsed_vtz_free(vtz);
						return 0;
					}
					vtz->dates[idx] = grown;
				}
				vtz->dates[idx][vtz->obs[idx].date_count] = dt;
				vtz->obs[idx].date_count++;
				vtz->obs[idx].dates = vtz->dates[idx];
				if (comma == NULL)
					break;
				tok = comma + 1;
			}
		}

		line = next + 1;
	}

	free(unfolded);
	return !in_vtz && !in_obs && vtz->tzid[0] != '\0' && vtz->obs_count > 0U;
}

/* Test 3: verifies component -> new round trip for every zone across start years. */
static void
test_component_roundtrip(
	void)
{
	static const int from_years[5] = { 1970, 1995, 2010, 2026, 2040 };
	int seen_zone[64];
	unsigned int i;
	unsigned int zidx;
	int fy;
	int64_t from;
	int64_t end_2100;
	const char *name;
	const struct ce_zone *zone;
	char *text;
	size_t length;
	struct parsed_vtz vtz;
	struct ce_zone *rt;
	int64_t trans[TEST_MAX_TRANS];
	size_t tcount;
	size_t ti;
	int delta;
	int64_t probe;
	struct ce_time c1;
	struct ce_time c2;
	int e1;
	int e2;
	int err;
	int year;
	const struct ce_zone *cairo;
	struct ce_observance anon_obs;
	struct ce_zone *anon;
	char msg[160];

	memset(seen_zone, 0, sizeof(seen_zone));
	end_2100 = make_utc(2100, 12, 31, 23, 59, 59);

	/* Tests every unique built-in zone across the five start years plus mid-summer 2026. */
	for (i = 0U; i < zed_ref_name_count(); i++) {
		zidx = zed_ref_zone_index(i);
		if (seen_zone[zidx])
			continue;
		seen_zone[zidx] = 1;

		name = zed_ref_name_at(i);
		zone = ce_zone_named(name);
		check(zone != NULL, "zone for component roundtrip");
		if (zone == NULL)
			continue;

		for (fy = 0; fy < 6; fy++) {
			if (fy < 5) {
				from = make_utc(from_years[fy], 1, 1, 0, 0, 0);
			} else {
				from = make_utc(2026, 7, 1, 0, 0, 0);
			}

			err = ce_zone_component(zone, from, &text, &length);
			(void)snprintf(msg, sizeof(msg), "component(%s, %d)",
				       name, fy < 5 ? from_years[fy] : 202607);
			check(err == 0 && text != NULL && length > 0U, msg);
			if (err != 0)
				continue;

			err = parse_vtimezone_text(text, length, &vtz);
			check(err == 1, "VTIMEZONE valid CRLF, <=75 folding, parseable");
			if (!err) {
				free(text);
				continue;
			}

			(void)snprintf(msg, sizeof(msg), "%s obs_count=%zu <= 16",
				       name, vtz.obs_count);
			check(vtz.obs_count >= 1U && vtz.obs_count <= 16U, msg);

			err = ce_zone_new(vtz.tzid, vtz.obs, vtz.obs_count, &rt);
			check(err == 0 && rt != NULL, "ce_zone_new from generated VTIMEZONE");
			if (err == 0 && rt != NULL) {
				tcount = collect_ce_transitions(zone, from, end_2100,
								trans, TEST_MAX_TRANS);

				/* Compares at from, end_2100, and +/- 1s around every transition. */
				ce_zone_clock(zone, from, &c1, &e1);
				ce_zone_clock(rt, from, &c2, &e2);
				check(e1 == e2 && c1.year == c2.year && c1.month == c2.month &&
				      c1.day == c2.day && c1.hour == c2.hour &&
				      c1.minute == c2.minute && c1.second == c2.second,
				      "component roundtrip at from");

				ce_zone_clock(zone, end_2100, &c1, &e1);
				ce_zone_clock(rt, end_2100, &c2, &e2);
				check(e1 == e2 && c1.year == c2.year && c1.month == c2.month &&
				      c1.day == c2.day && c1.hour == c2.hour,
				      "component roundtrip at end of 2100");

				for (ti = 0U; ti < tcount; ti++) {
					for (delta = -1; delta <= 1; delta++) {
						probe = trans[ti] + (int64_t)delta;
						if (probe < from || probe > end_2100)
							continue;
						ce_zone_clock(zone, probe, &c1, &e1);
						ce_zone_clock(rt, probe, &c2, &e2);
						if (!(e1 == e2 && c1.year == c2.year &&
						      c1.month == c2.month && c1.day == c2.day &&
						      c1.hour == c2.hour && c1.minute == c2.minute &&
						      c1.second == c2.second)) {
							(void)snprintf(msg, sizeof(msg),
								       "rt mismatch %s at %lld",
								       name, (long long)probe);
							check(0, msg);
						} else {
							test_checks++;
						}
					}
				}

				/* Also checks Jan 1 and Jul 1 of every year through 2100. */
				for (year = (fy < 5 ? from_years[fy] : 2027); year <= 2100; year++) {
					probe = make_utc(year, 1, 1, 0, 0, 0);
					ce_zone_clock(zone, probe, &c1, &e1);
					ce_zone_clock(rt, probe, &c2, &e2);
					if (e1 != e2) {
						(void)snprintf(msg, sizeof(msg),
							       "rt Jan1 mismatch %s %d", name, year);
						check(0, msg);
					} else {
						test_checks++;
					}

					probe = make_utc(year, 7, 1, 0, 0, 0);
					ce_zone_clock(zone, probe, &c1, &e1);
					ce_zone_clock(rt, probe, &c2, &e2);
					if (e1 != e2) {
						(void)snprintf(msg, sizeof(msg),
							       "rt Jul1 mismatch %s %d", name, year);
						check(0, msg);
					} else {
						test_checks++;
					}
				}

				ce_zone_free(rt);
			}

			parsed_vtz_free(&vtz);
			free(text);
		}
	}

	/* Explicitly verifies Cairo 2024 and 2030 winter onset at Nov 1 00:00 summer clock. */
	cairo = ce_zone_named("Africa/Cairo");
	err = ce_zone_component(cairo, make_utc(2024, 1, 1, 0, 0, 0), &text, &length);
	check(err == 0 && text != NULL, "Cairo component 2024");
	if (err == 0 && text != NULL) {
		check(strstr(text, "RRULE:") == NULL, "Cairo uses RDATE not RRULE");
		err = parse_vtimezone_text(text, length, &vtz);
		check(err == 1 && vtz.obs_count <= 16U, "Cairo VTIMEZONE parsed");
		if (err == 1) {
			err = ce_zone_new(vtz.tzid, vtz.obs, vtz.obs_count, &rt);
			check(err == 0 && rt != NULL, "Cairo roundtrip zone");
			if (err == 0 && rt != NULL) {
				/* 2024-10-31 24:00 (+0300) == 2024-11-01 00:00 (+0300) == 2024-10-31T21:00:00Z */
				probe = make_utc(2024, 10, 31, 21, 0, 0);
				ce_zone_clock(rt, probe - 1, &c1, &e1);
				ce_zone_clock(rt, probe, &c2, &e2);
				check(e1 == 10800 && c1.month == 10 && c1.day == 31 &&
				      c1.hour == 23 && c1.minute == 59 && c1.second == 59,
				      "Cairo 2024 winter -1s is Oct 31 23:59:59 +0300");
				check(e2 == 7200 && c2.month == 10 && c2.day == 31 &&
				      c2.hour == 23 && c2.minute == 0 && c2.second == 0,
				      "Cairo 2024 winter onset is Oct 31 23:00:00 +0200");

				/* 2030-10-31 24:00 (+0300) == 2030-11-01 00:00 (+0300) == 2030-10-31T21:00:00Z */
				probe = make_utc(2030, 10, 31, 21, 0, 0);
				ce_zone_clock(rt, probe - 1, &c1, &e1);
				ce_zone_clock(rt, probe, &c2, &e2);
				check(e1 == 10800 && c1.month == 10 && c1.day == 31 &&
				      c1.hour == 23 && c1.minute == 59 && c1.second == 59,
				      "Cairo 2030 winter -1s is Oct 31 23:59:59 +0300");
				check(e2 == 7200 && c2.month == 10 && c2.day == 31 &&
				      c2.hour == 23 && c2.minute == 0 && c2.second == 0,
				      "Cairo 2030 winter onset is Oct 31 23:00:00 +0200");
				ce_zone_free(rt);
			}
			parsed_vtz_free(&vtz);
		}
		free(text);
	}

	/* Verifies ENOENT when generating a VTIMEZONE for an unnamed custom zone. */
	memset(&anon_obs, 0, sizeof(anon_obs));
	anon_obs.start.year = 1970;
	anon_obs.start.month = 1;
	anon_obs.start.day = 1;
	anon_obs.from = 0;
	anon_obs.to = 0;
	err = ce_zone_new(NULL, &anon_obs, 1U, &anon);
	check(err == 0 && anon != NULL && strcmp(ce_zone_name(anon), "") == 0,
	      "unnamed custom zone");
	if (anon != NULL) {
		err = ce_zone_component(anon, 0, &text, &length);
		check(err == ENOENT && text == NULL && length == 0U,
		      "ce_zone_component returns ENOENT for unnamed zone");
		ce_zone_free(anon);
	}

	/* Verifies long TZID folding (> 75 octets) and custom-zone component export. */
	anon_obs.from = 3600;
	anon_obs.to = 7200;
	anon_obs.start.year = 2026;
	anon_obs.start.month = 6;
	anon_obs.start.day = 1;
	err = ce_zone_new("/example.org/very-long-calendar-provider-identifier/2026-edition/Europe/CustomZoneName",
			  &anon_obs, 1U, &anon);
	check(err == 0 && anon != NULL, "long-TZID custom zone created");
	if (anon != NULL) {
		err = ce_zone_component(anon, make_utc(2025, 1, 1, 0, 0, 0), &text, &length);
		check(err == 0 && text != NULL, "long-TZID component generated");
		if (err == 0 && text != NULL) {
			err = parse_vtimezone_text(text, length, &vtz);
			check(err == 1 &&
			      strcmp(vtz.tzid, "/example.org/very-long-calendar-provider-identifier/2026-edition/Europe/CustomZoneName") == 0,
			      "long-TZID folded at <= 75 bytes and unfolded cleanly");
			parsed_vtz_free(&vtz);
			free(text);
		}
		ce_zone_free(anon);
	}
}

/* Test 4: checks ce_zone_new pre-1970 state, Outlook 1601 shape, and rule forms. */
static void
test_zone_new_cases(
	void)
{
	struct ce_observance hist[2];
	struct ce_observance hist_rev[2];
	struct ce_observance outlook[2];
	struct ce_observance south[2];
	struct ce_observance post_std;
	struct ce_observance post_dst;
	struct ce_observance special[2];
	struct ce_observance rdate_obs[2];
	struct ce_time rdate_pre;
	struct ce_zone *z;
	int east;
	int err;

	/* Case 4a: 1900 and 1950 STANDARD observances -> active offset is 1950's to. */
	memset(hist, 0, sizeof(hist));
	hist[0].daylight = 0;
	hist[0].from = 3000;
	hist[0].to = 3600;
	hist[0].start.year = 1900;
	hist[0].start.month = 1;
	hist[0].start.day = 1;

	hist[1].daylight = 0;
	hist[1].from = 3600;
	hist[1].to = 7200;
	hist[1].start.year = 1950;
	hist[1].start.month = 1;
	hist[1].start.day = 1;

	err = ce_zone_new("Test/Hist", hist, 2U, &z);
	check(err == 0 && z != NULL, "1900+1950 STANDARD zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1970, 1, 1, 0, 0, 0), NULL, &east);
		check(east == 7200, "1900+1950 initial 1970 offset is 1950's to");
		ce_zone_clock(z, make_utc(2026, 6, 1, 0, 0, 0), NULL, &east);
		check(east == 7200, "1900+1950 current offset is 1950's to");
		ce_zone_free(z);
	}

	hist_rev[0] = hist[1];
	hist_rev[1] = hist[0];
	err = ce_zone_new("Test/HistRev", hist_rev, 2U, &z);
	check(err == 0 && z != NULL, "1950+1900 reversed STANDARD zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(2026, 6, 1, 0, 0, 0), NULL, &east);
		check(east == 7200, "reversed 1950+1900 offset is still 1950's to");
		ce_zone_free(z);
	}

	/* Case 4b: Outlook 1601 shape with two yearly rules (Northern Hemisphere). */
	memset(outlook, 0, sizeof(outlook));
	outlook[0].daylight = 0;
	outlook[0].from = -14400;
	outlook[0].to = -18000;
	outlook[0].start.year = 1601;
	outlook[0].start.month = 1;
	outlook[0].start.day = 1;
	outlook[0].start.hour = 2;
	outlook[0].rule = "FREQ=YEARLY;BYMONTH=11;BYDAY=1SU";

	outlook[1].daylight = 1;
	outlook[1].from = -18000;
	outlook[1].to = -14400;
	outlook[1].start.year = 1601;
	outlook[1].start.month = 1;
	outlook[1].start.day = 1;
	outlook[1].start.hour = 2;
	outlook[1].rule = "FREQ=YEARLY;BYMONTH=3;BYDAY=2SU";

	err = ce_zone_new("Test/OutlookNY", outlook, 2U, &z);
	check(err == 0 && z != NULL, "Outlook 1601 Northern zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1970, 1, 1, 0, 0, 0), NULL, &east);
		check(east == -18000, "Outlook 1601 Jan 1970 is EST");
		ce_zone_clock(z, make_utc(2027, 3, 14, 6, 59, 59), NULL, &east);
		check(east == -18000, "Outlook 1601 before spring change is EST");
		ce_zone_clock(z, make_utc(2027, 3, 14, 7, 0, 0), NULL, &east);
		check(east == -14400, "Outlook 1601 at spring change is EDT");
		ce_zone_clock(z, make_utc(2027, 11, 7, 5, 59, 59), NULL, &east);
		check(east == -14400, "Outlook 1601 before fall change is EDT");
		ce_zone_clock(z, make_utc(2027, 11, 7, 6, 0, 0), NULL, &east);
		check(east == -18000, "Outlook 1601 at fall change is EST");
		ce_zone_free(z);
	}

	/* Case 4b (Southern): Outlook 1601 shape where Jan 1970 is DAYLIGHT. */
	memset(south, 0, sizeof(south));
	south[0].daylight = 0;
	south[0].from = 39600;
	south[0].to = 36000;
	south[0].start.year = 1601;
	south[0].start.month = 1;
	south[0].start.day = 1;
	south[0].start.hour = 3;
	south[0].rule = "FREQ=YEARLY;BYMONTH=4;BYDAY=1SU";

	south[1].daylight = 1;
	south[1].from = 36000;
	south[1].to = 39600;
	south[1].start.year = 1601;
	south[1].start.month = 1;
	south[1].start.day = 1;
	south[1].start.hour = 2;
	south[1].rule = "FREQ=YEARLY;BYMONTH=10;BYDAY=1SU";

	err = ce_zone_new("Test/OutlookSyd", south, 2U, &z);
	check(err == 0 && z != NULL, "Outlook 1601 Southern zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1970, 1, 1, 0, 0, 0), NULL, &east);
		check(east == 39600, "Outlook 1601 Southern Jan 1970 is DAYLIGHT (+1100)");
		ce_zone_clock(z, make_utc(1970, 6, 1, 0, 0, 0), NULL, &east);
		check(east == 36000, "Outlook 1601 Southern Jun 1970 is STANDARD (+1000)");
		ce_zone_free(z);
	}

	/* Case 4c: No pre-1970 transitions (first STANDARD's to; else first's from). */
	memset(&post_std, 0, sizeof(post_std));
	post_std.daylight = 0;
	post_std.from = 3600;
	post_std.to = 7200;
	post_std.start.year = 1980;
	post_std.start.month = 1;
	post_std.start.day = 1;
	err = ce_zone_new("Test/PostStd", &post_std, 1U, &z);
	check(err == 0 && z != NULL, "post-1970 STANDARD zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1975, 1, 1, 0, 0, 0), NULL, &east);
		check(east == 7200, "no pre-1970 transition uses first STANDARD to");
		ce_zone_free(z);
	}

	memset(&post_dst, 0, sizeof(post_dst));
	post_dst.daylight = 1;
	post_dst.from = -18000;
	post_dst.to = -14400;
	post_dst.start.year = 1980;
	post_dst.start.month = 4;
	post_dst.start.day = 1;
	err = ce_zone_new("Test/PostDst", &post_dst, 1U, &z);
	check(err == 0 && z != NULL, "post-1970 DAYLIGHT-only zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1975, 1, 1, 0, 0, 0), NULL, &east);
		check(east == -18000, "no STANDARD uses first observance from");
		ce_zone_clock(z, make_utc(1985, 1, 1, 0, 0, 0), NULL, &east);
		check(east == -14400, "after DAYLIGHT start uses to");
		ce_zone_free(z);
	}

	/* Case 4d: BYMONTHDAY single day, 7-day window + BYDAY, INTERVAL=1, UNTIL, COUNT. */
	memset(special, 0, sizeof(special));
	special[0].daylight = 1;
	special[0].from = 0;
	special[0].to = 3600;
	special[0].start.year = 2020;
	special[0].start.month = 3;
	special[0].start.day = 10;
	special[0].start.hour = 2;
	special[0].rule = "FREQ=YEARLY;INTERVAL=1;BYMONTH=3;BYMONTHDAY=8,9,10,11,12,13,14;BYDAY=SU;UNTIL=20220313T020000Z";

	special[1].daylight = 0;
	special[1].from = 3600;
	special[1].to = 0;
	special[1].start.year = 2020;
	special[1].start.month = 10;
	special[1].start.day = 25;
	special[1].start.hour = 3;
	special[1].rule = "FREQ=YEARLY;BYMONTH=10;BYMONTHDAY=25;COUNT=3";

	err = ce_zone_new("Test/Special", special, 2U, &z);
	check(err == 0 && z != NULL, "7-day BYMONTHDAY+BYDAY and single BYMONTHDAY zone");
	if (z != NULL) {
		/* 2022-03-13 is Sunday inside 8..14 -> DST starts at 02:00Z. */
		ce_zone_clock(z, make_utc(2022, 3, 13, 1, 59, 59), NULL, &east);
		check(east == 0, "7-day window before 2022-03-13 02:00Z");
		ce_zone_clock(z, make_utc(2022, 3, 13, 2, 0, 0), NULL, &east);
		check(east == 3600, "7-day window at 2022-03-13 02:00Z");
		/* 2022-10-25 is 3rd occurrence of COUNT=3 -> back to 0. */
		ce_zone_clock(z, make_utc(2022, 10, 25, 2, 0, 0), NULL, &east);
		check(east == 0, "BYMONTHDAY=25 COUNT=3 ends DST in 2022");
		/* 2023-03-12 is past UNTIL=20220313T020000Z -> stays 0. */
		ce_zone_clock(z, make_utc(2023, 6, 1, 0, 0, 0), NULL, &east);
		check(east == 0, "UNTIL stops DST in 2023");
		ce_zone_free(z);
	}

	/* Case 4e: pre-1970 RDATE overrides earlier DTSTART for 1970 initial offset. */
	memset(&rdate_pre, 0, sizeof(rdate_pre));
	rdate_pre.year = 1965;
	rdate_pre.month = 5;
	rdate_pre.day = 1;

	memset(rdate_obs, 0, sizeof(rdate_obs));
	rdate_obs[0].daylight = 0;
	rdate_obs[0].from = 0;
	rdate_obs[0].to = 3600;
	rdate_obs[0].start.year = 1960;
	rdate_obs[0].start.month = 1;
	rdate_obs[0].start.day = 1;

	rdate_obs[1].daylight = 1;
	rdate_obs[1].from = 3600;
	rdate_obs[1].to = 7200;
	rdate_obs[1].start.year = 1955;
	rdate_obs[1].start.month = 1;
	rdate_obs[1].start.day = 1;
	rdate_obs[1].dates = &rdate_pre;
	rdate_obs[1].date_count = 1U;

	err = ce_zone_new("Test/PreRdate", rdate_obs, 2U, &z);
	check(err == 0 && z != NULL, "pre-1970 RDATE zone created");
	if (z != NULL) {
		ce_zone_clock(z, make_utc(1970, 1, 1, 0, 0, 0), NULL, &east);
		check(east == 7200, "1965 RDATE overrides 1960 DTSTART for 1970 initial offset");
		ce_zone_free(z);
	}
}

/* Test 5: checks Windows time zone mappings across all 63 built-in names and CLDR rows. */
static void
test_windows_names(
	void)
{
	unsigned int i;
	size_t w;
	size_t mapped_count;
	const char *name;
	const char *win;
	const struct ce_zone *zone;
	int east;
	char msg[128];

	/* Every built-in table name must map to a non-NULL Windows name. */
	for (i = 0U; i < zed_ref_name_count(); i++) {
		name = zed_ref_name_at(i);
		win = ce_zone_windows(name);
		(void)snprintf(msg, sizeof(msg), "ce_zone_windows(%s) non-NULL", name);
		check(win != NULL && win[0] != '\0', msg);
	}

	/* Checks representative Windows <-> IANA mappings including sibling fallbacks. */
	win = ce_zone_windows("Asia/Kolkata");
	check(win != NULL && strcmp(win, "India Standard Time") == 0,
	      "Asia/Kolkata -> India Standard Time");

	win = ce_zone_windows("Japan");
	check(win != NULL && strcmp(win, "Tokyo Standard Time") == 0,
	      "Japan -> Tokyo Standard Time");

	win = ce_zone_windows("US/Pacific");
	check(win != NULL && strcmp(win, "Pacific Standard Time") == 0,
	      "US/Pacific -> Pacific Standard Time");

	win = ce_zone_windows("UTC");
	check(win != NULL && strcmp(win, "UTC") == 0, "UTC -> UTC");

	win = ce_zone_windows("America/Phoenix");
	check(win != NULL && strcmp(win, "US Mountain Standard Time") == 0,
	      "America/Phoenix -> US Mountain Standard Time");

	zone = ce_zone_of_windows("Tokyo Standard Time");
	check(zone != NULL && strcmp(ce_zone_name(zone), "Asia/Tokyo") == 0,
	      "Tokyo Standard Time -> Asia/Tokyo");

	zone = ce_zone_of_windows("tokyo standard time");
	check(zone != NULL && strcmp(ce_zone_name(zone), "Asia/Tokyo") == 0,
	      "case-insensitive Windows lookup");

	zone = ce_zone_of_windows("India Standard Time");
	check(zone != NULL, "India Standard Time resolved");
	if (zone != NULL) {
		ce_zone_clock(zone, make_utc(2026, 1, 1, 0, 0, 0), NULL, &east);
		check(east == 19800, "India Standard Time offset +0530");
	}

	check(ce_zone_of_windows("US Mountain Standard Time") == NULL,
	      "unmapped IANA returns NULL from ce_zone_of_windows");

	/* Checks CLDR row counts and exact count of built-in matches (26 of 139). */
	check(ce_windows_to_iana_count == 139U, "139 territory-001 Windows rows");
	mapped_count = 0U;
	for (w = 0U; w < ce_windows_to_iana_count; w++) {
		if (ce_zone_of_windows(ce_windows_to_iana[w].key) != NULL)
			mapped_count++;
	}
	check(mapped_count == 26U, "26 of 139 Windows rows resolve in built-in table");
}

/* Test 6: checks invalid rules, bounds, weird names, and >= 5,000 RRULE mutations. */
static void
test_invalid_and_fuzz(
	void)
{
	static const char *const bad_rules[] = {
		"",
		"FREQ=MONTHLY;BYMONTH=3;BYDAY=2SU",
		"FREQ=YEARLY",
		"FREQ=YEARLY;BYMONTH=3",
		"FREQ=YEARLY;BYMONTH=0;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=13;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=0SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=+0SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=-0SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=6SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=-6SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=+SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU,3MO",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=0",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=32",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=1,2,3,4,5,6;BYDAY=SU",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=1,2,3,4,5,6,8;BYDAY=SU",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=-3,-2,-1,1,2,3,4;BYDAY=SU",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=1,2,3,4,5,6,7;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=3;BYMONTHDAY=10;BYDAY=SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;INTERVAL=2",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;INTERVAL=0",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;WKST=MO",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;COUNT=0",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;COUNT=3;UNTIL=20300101T000000Z",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;UNTIL=20300101T000000",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;UNTIL=20250229T000000Z",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;",
		";FREQ=YEARLY;BYMONTH=3;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=3;BYMONTH=4;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU;FOO=BAR"
	};
	static const char *const bad_names[] = {
		"",
		"/",
		"//",
		"///",
		"/UTC",
		"/Asia/Tokyo/",
		"/a/b/c/d/e/f",
		"../etc/passwd",
		"Asia/Tokyo/Extra",
		"Not/A/Zone",
		"\xff\x80\x01"
	};
	static const char *const fuzz_seeds[] = {
		"FREQ=YEARLY;BYMONTH=3;BYDAY=2SU",
		"FREQ=YEARLY;BYMONTH=10;BYDAY=-1SU;UNTIL=20351028T010000Z",
		"FREQ=YEARLY;BYMONTH=4;BYMONTHDAY=8,9,10,11,12,13,14;BYDAY=SU",
		"FREQ=YEARLY;INTERVAL=1;BYMONTH=11;BYMONTHDAY=1;COUNT=10"
	};
	static const char alphabet[] = "0123456789+-=,;:/AZaz\x7f";
	struct ce_observance obs65[65];
	struct ce_time dates513[513];
	struct ce_observance obs;
	struct ce_time tm_bad;
	struct ce_zone *z;
	char long_name[2048];
	char mut[128];
	size_t i;
	size_t pos;
	size_t a;
	size_t len;
	int err;
	long fuzz_count;

	/* Checks invalid RRULE strings return EINVAL. */
	memset(&obs, 0, sizeof(obs));
	obs.start.year = 2020;
	obs.start.month = 1;
	obs.start.day = 1;
	for (i = 0U; i < sizeof(bad_rules) / sizeof(bad_rules[0]); i++) {
		obs.rule = bad_rules[i];
		z = NULL;
		err = ce_zone_new("Test/Bad", &obs, 1U, &z);
		check(err == EINVAL && z == NULL, bad_rules[i][0] ? bad_rules[i] : "empty rule");
		if (z != NULL)
			ce_zone_free(z);
	}
	obs.rule = NULL;

	/* Checks 65 observances -> EMSGSIZE. */
	memset(obs65, 0, sizeof(obs65));
	for (i = 0U; i < 65U; i++) {
		obs65[i].start.year = 2000;
		obs65[i].start.month = 1;
		obs65[i].start.day = 1;
	}
	err = ce_zone_new("Test/TooManyObs", obs65, 65U, &z);
	check(err == EMSGSIZE && z == NULL, "65 observances -> EMSGSIZE");

	/* Checks 513 RDATEs -> EMSGSIZE. */
	memset(dates513, 0, sizeof(dates513));
	for (i = 0U; i < 513U; i++) {
		dates513[i].year = 2000;
		dates513[i].month = 1;
		dates513[i].day = 1;
	}
	obs.dates = dates513;
	obs.date_count = 513U;
	err = ce_zone_new("Test/TooManyDates", &obs, 1U, &z);
	check(err == EMSGSIZE && z == NULL, "513 dates -> EMSGSIZE");
	obs.dates = NULL;
	obs.date_count = 0U;

	/* Checks year 10000, year 0, leap-day errors, and second 60. */
	memset(&tm_bad, 0, sizeof(tm_bad));
	tm_bad.year = 10000;
	tm_bad.month = 1;
	tm_bad.day = 1;
	check(ce_time_valid(&tm_bad) == 0, "year 10000 invalid");
	obs.start = tm_bad;
	err = ce_zone_new("Test/Y10000", &obs, 1U, &z);
	check(err == EINVAL && z == NULL, "ce_zone_new rejects year 10000");

	tm_bad.year = 0;
	check(ce_time_valid(&tm_bad) == 0, "year 0 invalid");
	tm_bad.year = 2025;
	tm_bad.month = 2;
	tm_bad.day = 29;
	check(ce_time_valid(&tm_bad) == 0, "2025-02-29 invalid");
	tm_bad.year = 2024;
	check(ce_time_valid(&tm_bad) == 1, "2024-02-29 valid");
	tm_bad.second = 60;
	check(ce_time_valid(&tm_bad) == 0, "second 60 invalid");

	/* Checks malformed and overly long names return NULL safely. */
	check(ce_zone_named(NULL) == NULL, "ce_zone_named(NULL)");
	check(ce_zone_of_windows(NULL) == NULL, "ce_zone_of_windows(NULL)");
	check(ce_zone_windows(NULL) == NULL, "ce_zone_windows(NULL)");
	for (i = 0U; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
		check(ce_zone_named(bad_names[i]) == NULL, "weird name ce_zone_named");
		check(ce_zone_of_windows(bad_names[i]) == NULL, "weird name ce_zone_of_windows");
		check(ce_zone_windows(bad_names[i]) == NULL, "weird name ce_zone_windows");
	}
	memset(long_name, 'A', sizeof(long_name) - 1U);
	long_name[0] = '/';
	long_name[sizeof(long_name) - 1U] = '\0';
	check(ce_zone_named(long_name) == NULL, "2048-byte name returns NULL");

	/* Runs > 5,000 single-character mutations (substitutions, deletions, insertions). */
	obs.start.year = 2020;
	obs.start.month = 1;
	obs.start.day = 1;
	fuzz_count = 0L;
	for (i = 0U; i < sizeof(fuzz_seeds) / sizeof(fuzz_seeds[0]); i++) {
		len = strlen(fuzz_seeds[i]);

		/* Substitutions at every byte position. */
		for (pos = 0U; pos < len; pos++) {
			for (a = 0U; alphabet[a] != '\0'; a++) {
				memcpy(mut, fuzz_seeds[i], len + 1U);
				mut[pos] = alphabet[a];
				obs.rule = mut;
				z = NULL;
				err = ce_zone_new("Test/Fuzz", &obs, 1U, &z);
				if (err == 0 && z != NULL)
					ce_zone_free(z);
				fuzz_count++;
			}
		}

		/* Single-byte deletions. */
		for (pos = 0U; pos < len; pos++) {
			memcpy(mut, fuzz_seeds[i], pos);
			memcpy(mut + pos, fuzz_seeds[i] + pos + 1U, len - pos);
			obs.rule = mut;
			z = NULL;
			err = ce_zone_new("Test/Fuzz", &obs, 1U, &z);
			if (err == 0 && z != NULL)
				ce_zone_free(z);
			fuzz_count++;
		}

		/* Single-byte insertions. */
		for (pos = 0U; pos <= len; pos++) {
			for (a = 0U; a < 8U; a++) {
				memcpy(mut, fuzz_seeds[i], pos);
				mut[pos] = alphabet[a];
				memcpy(mut + pos + 1U, fuzz_seeds[i] + pos, len - pos + 1U);
				obs.rule = mut;
				z = NULL;
				err = ce_zone_new("Test/Fuzz", &obs, 1U, &z);
				if (err == 0 && z != NULL)
					ce_zone_free(z);
				fuzz_count++;
			}
		}
	}
	check(fuzz_count >= 5000L, "ran at least 5,000 single-char RRULE mutations");
}

/* Test 7: checks unnamed system time zones (TZ=<+0545>-5:45) and system zone reloads. */
static void
test_system_unnamed(
	void)
{
	const struct ce_zone *sys;
	struct ce_time clk;
	int east;
	int64_t inst;
	int64_t rt;
	unsigned how;
	char *text;
	size_t length;
	int err;

	/* Selects a named built-in zone first and stabilizes ce_zone_system_again. */
	check(setenv("TZ", "Asia/Tokyo", 1) == 0, "setenv TZ=Asia/Tokyo");
	(void)ce_zone_system_again();
	sys = ce_zone_system();
	check(sys != NULL && strcmp(ce_zone_name(sys), "Asia/Tokyo") == 0,
	      "system zone Asia/Tokyo");
	check(ce_zone_system_again() == 0, "unchanged system zone reports 0");

	/* Switches to an unnamed POSIX TZ zone (<+0545>-5:45 = UTC+05:45). */
	check(setenv("TZ", "<+0545>-5:45", 1) == 0, "setenv TZ=<+0545>-5:45");
	check(ce_zone_system_again() == 1, "system zone switch reports 1");
	check(ce_zone_system_again() == 0, "second check reports 0");
	sys = ce_zone_system();
	check(sys != NULL && strcmp(ce_zone_name(sys), "") == 0,
	      "unnamed system zone has empty name");

	err = ce_zone_component(sys, 0, &text, &length);
	check(err == ENOENT && text == NULL && length == 0U,
	      "unnamed system zone component returns ENOENT");

	inst = make_utc(2026, 1, 1, 0, 0, 0);
	ce_zone_clock(sys, inst, &clk, &east);
	check(east == 20700 && clk.year == 2026 && clk.month == 1 && clk.day == 1 &&
	      clk.hour == 5 && clk.minute == 45 && clk.second == 0,
	      "TZ=<+0545>-5:45 clock is 2026-01-01 05:45:00 (+20700)");

	rt = ce_zone_instant(sys, &clk, &how);
	check(rt == inst && how == CE_CLOCK_ONCE,
	      "TZ=<+0545>-5:45 instant roundtrip");

	/* Switches to a second unnamed POSIX TZ zone to verify key-change detection. */
	check(setenv("TZ", "<+0930>-9:30", 1) == 0, "setenv TZ=<+0930>-9:30");
	check(ce_zone_system_again() == 1, "switch between unnamed POSIX zones reports 1");
	sys = ce_zone_system();
	ce_zone_clock(sys, inst, &clk, &east);
	check(east == 34200 && clk.hour == 9 && clk.minute == 30,
	      "TZ=<+0930>-9:30 clock is 09:30 (+34200)");

	/* Checks empty TZ -> UTC and colon-prefixed named TZ. */
	check(setenv("TZ", "", 1) == 0, "setenv TZ=''");
	check(ce_zone_system_again() == 1, "switch to empty TZ reports 1");
	check(ce_zone_system() == ce_zone_utc(), "empty TZ is UTC");

	check(setenv("TZ", ":America/New_York", 1) == 0, "setenv TZ=:America/New_York");
	check(ce_zone_system_again() == 1, "switch to :America/New_York reports 1");
	sys = ce_zone_system();
	check(sys != NULL && strcmp(ce_zone_name(sys), "America/New_York") == 0,
	      ":America/New_York resolves to named zone");
}

int
main(
	void)
{
	test_table_vs_libc();
	test_roundtrip_and_dst();
	test_component_roundtrip();
	test_zone_new_cases();
	test_windows_names();
	test_invalid_and_fuzz();
	test_system_unnamed();

	printf("checks=%ld failures=%d host_zoneinfo_diffs=%ld\n",
	       test_checks, test_failures, test_host_diffs);
	if (test_failures != 0) {
		printf("calendar-zone: FAIL (%d)\n", test_failures);
		(void)fflush(stdout);
		return 1;
	}

	printf("calendar-zone: PASS\n");
	(void)fflush(stdout);
	return 0;
}
