/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the system time zone of libc (the part of src/libc/posix.c
 * that decides the zone, and the generated table of src/libc/timezone-data.c).
 *
 * The time zone functions of posix.c are cut out of that file and compiled
 * here, with their names changed so that they do not meet those of the host,
 * and with LIBC_TIMEZONE_FILE pointing at a file of the test.  The host's
 * stat, open, read, getenv and clock_gettime stand in for the system's.
 *
 * The test checks: with TZ not set the zone is the one the file names, and
 * UTC when there is no file or it holds nothing valid; TZ="" is UTC;
 * TZ=Asia/Tokyo, TZ=:Asia/Tokyo and TZ=JST-9 are the same zone; an unknown
 * name is UTC; a file replaced by a rename is seen after a second, or at
 * once by tzset; the file is looked at no more than once a second, and a
 * file whose identity did not change is not read again; errno is left
 * alone; and each name of the table equals the host's own zone of that
 * name, in offset, abbreviation and daylight flag, at many times (every hour
 * of 2026; every six hours from 1970 to 2100; both sides of every change the
 * host has and of every change the table has; each month and, past 2037,
 * every few days).  mktime is checked on its round trip, against the host's
 * where the local time is not near a change, and in the gaps and overlaps
 * of every change; strftime's %z and %Z on a broken-down time that names its
 * zone and on one that does not; a line of the system log carries the
 * program's own time, but the system zone's in a set-user-ID program, and
 * the program's own zone is as it was after it; and a thread that changes TZ and calls
 * tzset while another converts must never make tm_zone point at a wrong
 * name.
 *
 * Build and run with tests/timezone-system-host-test.sh.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "timezone-internal.h"

/* The host's own conversion, in timezone-system-host-ref.c. */
int ref_zone(const char *name, time_t when, long *offset, char *abbr, int *isdst);
void ref_select(const char *name);
void ref_local(time_t when, long *offset, char *abbr, int *isdst);
time_t ref_mktime(const struct tm *value);
void ref_thread_tz(const char *value);

/* The stand-in of the system call the cut-out reader makes: read(2) of the host. */
#define KERN_SYS_read 1
static intptr_t
call(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	(void)number;
	(void)a3;
	(void)a4;
	(void)a5;
	return (intptr_t)read((int)a0, (void *)a1, (size_t)a2);
}

/* Whether the program runs set-user-ID, as libc's start learns it. */
static unsigned secure_execution;

/* The log's client (src/libc/syslog.c, renamed). */
void zed_openlog(const char *identity, int option, int facility);
void zed_syslog(int priority, const char *format, ...);

/* The cut-out functions and the file they read. */
#include TIMEZONE_CUT_INC

/* How many checks failed, how many were made, and how many host changes were compared. */
static int failures;
static long checks_made;
static long changes_compared;

/* Records one check. */
static void
check(
	int ok,
	const char *what)
{
	checks_made++;

	/* Handles a check that failed. */
	if (!ok) {
		failures++;

		/* The first few are named; the rest are only counted. */
		if (failures <= 20)
			printf("FAIL: %s\n", what);
	}
}

/* Writes the file of the test with the given content, in place. */
static void
file_write(
	const char *content)
{
	FILE *file;

	file = fopen(LIBC_TIMEZONE_FILE, "w");
	if (file == NULL) {
		printf("cannot write %s\n", LIBC_TIMEZONE_FILE);
		exit(2);
	}
	fputs(content, file);
	fclose(file);
}

/* Replaces the file of the test with a new file that has the content, by rename. */
static void
file_replace(
	const char *content)
{
	char path[512];
	FILE *file;

	snprintf(path, sizeof(path), "%s.new", LIBC_TIMEZONE_FILE);
	file = fopen(path, "w");
	if (file == NULL) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	fputs(content, file);
	fclose(file);
	if (rename(path, LIBC_TIMEZONE_FILE) != 0) {
		printf("cannot rename %s\n", path);
		exit(2);
	}
}

/* Takes the file away. */
static void
file_remove(
	void)
{
	unlink(LIBC_TIMEZONE_FILE);
}

/* Tells the offset east of UTC and the abbreviation the library gives for a time. */
static long
zone_at(
	time_t when,
	char *abbr)
{
	struct tm result;

	memset(&result, 0, sizeof(result));
	zed_localtime_r(&when, &result);
	strcpy(abbr, result.tm_zone);
	return result.tm_gmtoff;
}

/* Sleeps a little over a second so that the file is looked at again. */
static void
wait_a_second(void)
{
	struct timespec pause;

	pause.tv_sec = 1;
	pause.tv_nsec = 150000000L;
	nanosleep(&pause, NULL);
}

/*
 * The times a zone is compared at, as UTC seconds: the first four are a
 * northern winter and a summer of two years, and then every hour of 2026
 * (so that each change between standard and daylight time falls between two
 * samples, and the hours around it are met).
 */
#define SAMPLE_FIXED 4
#define SAMPLE_STEPS 8760
#define SAMPLE_COUNT (SAMPLE_FIXED + SAMPLE_STEPS)
static time_t sample_times[SAMPLE_COUNT] = {
	1766145600, 1781870400, 1798804800, 1790769600
};

/* Compares the zone the library gives for a name with the host's, at each sample time. */
static void
compare_with_host(
	const char *name,
	int through_file)
{
	char label[320];
	char abbr[32];
	static char ref_abbr[SAMPLE_COUNT][32];
	static long ref_offset[SAMPLE_COUNT];
	static int ref_isdst[SAMPLE_COUNT];
	char first_label[200];
	struct tm result;
	size_t i;
	int different;

	/* The host's zone at each time, taken first because the host reads TZ. */
	for (i = 0; i < SAMPLE_COUNT; i++)
		ref_zone(name, sample_times[i], &ref_offset[i], ref_abbr[i], &ref_isdst[i]);

	/* Selects the zone the way the case asks: by TZ, or by the file. */
	if (through_file) {
		unsetenv("TZ");
		file_replace(name);
		zed_tzset();
	} else {
		setenv("TZ", name, 1);
		zed_tzset();
	}

	/* Compares at each time, and keeps the first difference to name. */
	different = 0;
	first_label[0] = '\0';
	for (i = 0; i < SAMPLE_COUNT; i++) {
		memset(&result, 0, sizeof(result));
		zed_localtime_r(&sample_times[i], &result);
		strcpy(abbr, result.tm_zone);

		/* Handles a time at which the library and the host agree. */
		if (result.tm_gmtoff == ref_offset[i] &&
		    strcmp(abbr, ref_abbr[i]) == 0 &&
		    result.tm_isdst == ref_isdst[i])
			continue;

		/* Counts the difference and describes the first. */
		if (different == 0)
			snprintf(first_label, sizeof(first_label), "first at %ld: offset %ld/%ld abbr %.8s/%.8s dst %d/%d",
			    (long)sample_times[i], result.tm_gmtoff, ref_offset[i],
			    abbr, ref_abbr[i], result.tm_isdst, ref_isdst[i]);
		different++;
	}
	snprintf(label, sizeof(label), "%.40s (%s) equals the host at all %d times, but %d differ (%s)",
	    name, through_file ? "file" : "TZ", SAMPLE_COUNT, different, first_label);
	check(different == 0, label);
}


/* One time as a zone shows it: the offset east of UTC, the daylight flag and the name. */
struct ref_kind {
	long offset;
	int isdst;
	char abbr[12];
};

/* Every six hours from 1970-01-01T00:00Z to 2100-01-01T00:00Z. */
#define FULL_STEP 21600
#define FULL_COUNT 189929

/* What the host shows at each of those times, for the zone under test. */
static struct ref_kind full_ref[FULL_COUNT];

/* The changes the host has in that range for the zone under test, and the kinds each separates. */
#define CHANGE_MAX 1024
static time_t change_at[CHANGE_MAX];
static struct ref_kind change_before[CHANGE_MAX];
static struct ref_kind change_after[CHANGE_MAX];
static int change_count;

/* Takes the host's kind at a time, in the zone the host has selected. */
static void
host_kind(
	time_t when,
	struct ref_kind *kind)
{
	ref_local(when, &kind->offset, kind->abbr, &kind->isdst);
}

/* Takes the library's kind at a time, in the zone TZ names. */
static void
ours_kind(
	time_t when,
	struct ref_kind *kind)
{
	struct tm result;

	memset(&result, 0, sizeof(result));
	zed_localtime_r(&when, &result);
	kind->offset = result.tm_gmtoff;
	kind->isdst = result.tm_isdst;
	snprintf(kind->abbr, sizeof(kind->abbr), "%s", result.tm_zone);
}

/* Tells whether two kinds are the same. */
static int
kind_equal(
	const struct ref_kind *a,
	const struct ref_kind *b)
{
	if (a->offset != b->offset)
		return 0;
	if (a->isdst != b->isdst)
		return 0;
	return strcmp(a->abbr, b->abbr) == 0;
}

/* Counts a difference between the library and the host, and describes the first. */
static void
mismatch_note(
	int *count,
	char *first,
	size_t size,
	time_t when,
	const struct ref_kind *ours,
	const struct ref_kind *host)
{
	if (*count == 0)
		snprintf(first, size, "first at %ld: offset %ld/%ld abbr %.8s/%.8s dst %d/%d",
		    (long)when, ours->offset, host->offset, ours->abbr, host->abbr, ours->isdst, host->isdst);
	(*count)++;
}

/* Compares the library with the host at a time, counting a difference. */
static void
compare_at(
	time_t when,
	int *count,
	char *first,
	size_t size)
{
	struct ref_kind ours;
	struct ref_kind host;

	host_kind(when, &host);
	ours_kind(when, &ours);
	if (!kind_equal(&ours, &host))
		mismatch_note(count, first, size, when, &ours, &host);
}

/* Tells whether a time is within span seconds of a change the host has. */
static int
near_change(
	time_t when,
	time_t span)
{
	int low;
	int high;
	int middle;

	low = 0;
	high = change_count;

	/* Finds the first change at or after when - span. */
	while (low < high) {
		middle = (low + high) / 2;
		if (change_at[middle] < when - span) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	if (low < change_count && change_at[low] <= when + span)
		return 1;
	return 0;
}

/* Tells whether two broken-down times name the same moment on the wall. */
static int
wall_equal(
	const struct tm *a,
	const struct tm *b)
{
	if (a->tm_year != b->tm_year || a->tm_mon != b->tm_mon || a->tm_mday != b->tm_mday)
		return 0;
	return a->tm_hour == b->tm_hour && a->tm_min == b->tm_min && a->tm_sec == b->tm_sec;
}

/*
 * Checks mktime in the zone the host has selected: the round trip of a
 * time (by the hint localtime gave, and by none), the host's mktime where
 * the time is far from every change, and the gap and the overlap of each
 * change the host has.
 */
static void
check_mktime(
	const char *name)
{
	struct tm moment;
	struct tm copy;
	struct tm again;
	time_t when;
	time_t back;
	time_t local;
	time_t earlier;
	time_t later;
	time_t expected;
	size_t i;
	int k;
	int hint;
	int bad;
	char first[160];
	char label[320];

	bad = 0;
	first[0] = '\0';

	/* Round trips, and the host's answer where nothing is near. */
	for (i = 0; i < FULL_COUNT; i += 3) {
		when = (time_t)i * FULL_STEP + 1234;
		memset(&moment, 0, sizeof(moment));
		zed_localtime_r(&when, &moment);

		/* With the hint localtime gave the wall time maps to a moment of the same wall time. */
		copy = moment;
		back = zed_mktime(&copy);
		memset(&again, 0, sizeof(again));
		zed_localtime_r(&back, &again);
		if (!wall_equal(&moment, &again)) {
			if (bad == 0)
				snprintf(first, sizeof(first), "wall time differs at %ld", (long)when);
			bad++;
		}
		if (!near_change(when, 86400) && back != when) {
			if (bad == 0)
				snprintf(first, sizeof(first), "round trip %ld gave %ld", (long)when, (long)back);
			bad++;
		}

		/* Far from a change, with no hint, the answer is the moment, and the host agrees. */
		if (!near_change(when, 172800)) {
			copy = moment;
			copy.tm_isdst = -1;
			back = zed_mktime(&copy);
			copy = moment;
			copy.tm_isdst = -1;
			if (back != when || ref_mktime(&copy) != when) {
				if (bad == 0)
					snprintf(first, sizeof(first), "no hint at %ld gave %ld, host %ld", (long)when, (long)back, (long)ref_mktime(&copy));
				bad++;
			}
		}
	}
	snprintf(label, sizeof(label), "%.40s: mktime round trips and equals the host's away from changes, but %d differ (%s)", name, bad, first);
	check(bad == 0, label);

	bad = 0;
	first[0] = '\0';

	/* The gap and the overlap of each change the host has. */
	for (k = 0; k < change_count; k++) {
		if (change_after[k].offset > change_before[k].offset) {
			/* The clock was put forward: a time in the gap is read with the offset from before. */
			local = change_at[k] + change_before[k].offset +
			    (change_after[k].offset - change_before[k].offset) / 2;
			expected = local - change_before[k].offset;
			for (hint = -1; hint <= 1; hint++) {
				memset(&moment, 0, sizeof(moment));
				zed_gmtime_r(&local, &moment);
				moment.tm_isdst = hint;
				back = zed_mktime(&moment);
				if (back != expected) {
					if (bad == 0)
						snprintf(first, sizeof(first), "gap at %ld hint %d gave %ld, expected %ld",
						    (long)change_at[k], hint, (long)back, (long)expected);
					bad++;
				}
			}
		} else if (change_after[k].offset < change_before[k].offset) {
			/* The clock was put back: a time in the overlap happens twice. */
			local = change_at[k] + change_after[k].offset +
			    (change_before[k].offset - change_after[k].offset) / 2;
			earlier = local - change_before[k].offset;
			later = local - change_after[k].offset;
			for (hint = -1; hint <= 1; hint++) {
				expected = earlier;
				if (hint >= 0 && (change_before[k].isdst != 0) != (change_after[k].isdst != 0) &&
				    (hint != 0) == (change_after[k].isdst != 0))
					expected = later;
				memset(&moment, 0, sizeof(moment));
				zed_gmtime_r(&local, &moment);
				moment.tm_isdst = hint;
				back = zed_mktime(&moment);
				if (back != expected) {
					if (bad == 0)
						snprintf(first, sizeof(first), "overlap at %ld hint %d gave %ld, expected %ld",
						    (long)change_at[k], hint, (long)back, (long)expected);
					bad++;
				}
			}
		}
	}
	snprintf(label, sizeof(label), "%.40s: mktime in the gaps and overlaps of %d changes, but %d differ (%s)", name, change_count, bad, first);
	check(bad == 0, label);
}

/*
 * Compares a name of the table with the host from 1970 to 2100: every six
 * hours, both sides of every change the host has (found by bisection) and of
 * every change the table has, each month, and past 2037 every few days.
 * Then checks mktime in the same zone.
 */
static void
compare_full(
	const char *name)
{
	struct ref_kind ours;
	struct ref_kind host;
	const struct zed_tz_zone *zone;
	struct tm moment;
	time_t when;
	time_t low;
	time_t high;
	time_t middle;
	size_t i;
	unsigned int k;
	int year;
	int month;
	int day;
	int count;
	char first[160];
	char label[320];

	setenv("TZ", name, 1);
	ref_select(name);
	zed_tzset();
	count = 0;
	first[0] = '\0';
	change_count = 0;

	/* Every six hours; a change between two samples is found by bisection. */
	for (i = 0; i < FULL_COUNT; i++) {
		when = (time_t)i * FULL_STEP;
		host_kind(when, &full_ref[i]);
		ours_kind(when, &ours);
		if (!kind_equal(&ours, &full_ref[i]))
			mismatch_note(&count, first, sizeof(first), when, &ours, &full_ref[i]);
		if (i == 0 || kind_equal(&full_ref[i], &full_ref[i - 1]))
			continue;
		low = when - FULL_STEP;
		high = when;
		while (high - low > 1) {
			middle = low + (high - low) / 2;
			host_kind(middle, &host);
			if (kind_equal(&host, &full_ref[i - 1])) {
				low = middle;
			} else {
				high = middle;
			}
		}
		compare_at(low, &count, first, sizeof(first));
		compare_at(high, &count, first, sizeof(first));
		if (change_count < CHANGE_MAX) {
			change_at[change_count] = high;
			host_kind(low, &change_before[change_count]);
			host_kind(high, &change_after[change_count]);
			change_count++;
		}
	}

	/* Both sides of every change the table has. */
	zone = timezone_find(name);
	for (k = 0; k < zone->count; k++) {
		when = (time_t)__libc_tz_instant[zone->first + k];
		compare_at(when - 1, &count, first, sizeof(first));
		compare_at(when, &count, first, sizeof(first));
	}

	/* The first and the sixteenth of each month, at an odd time of day. */
	for (year = 1970; year < 2100; year++) {
		for (month = 0; month < 12; month++) {
			for (day = 1; day <= 16; day += 15) {
				memset(&moment, 0, sizeof(moment));
				moment.tm_year = year - 1900;
				moment.tm_mon = month;
				moment.tm_mday = day;
				moment.tm_hour = 7;
				moment.tm_min = 13;
				moment.tm_sec = 29;
				compare_at(timegm(&moment), &count, first, sizeof(first));
			}
		}
	}

	/* Past 2037 the rule alone governs: every five days of each year. */
	for (year = 2037; year < 2100; year++) {
		for (day = 1; day <= 366; day += 5) {
			memset(&moment, 0, sizeof(moment));
			moment.tm_year = year - 1900;
			moment.tm_mon = 0;
			moment.tm_mday = day;
			moment.tm_hour = 3;
			moment.tm_min = 7;
			moment.tm_sec = 11;
			compare_at(timegm(&moment), &count, first, sizeof(first));
		}
	}
	snprintf(label, sizeof(label), "%.40s equals the host from 1970 to 2100 (%d changes), but %d differ (%s)",
	    name, change_count, count, first);
	check(count == 0, label);

	/* mktime in the zone, with the changes the host has. */
	changes_compared += change_count;
	check_mktime(name);
}

/* Takes a time in UTC. */
static time_t
utc(
	int year,
	int month,
	int day,
	int hour)
{
	struct tm moment;

	memset(&moment, 0, sizeof(moment));
	moment.tm_year = year - 1900;
	moment.tm_mon = month - 1;
	moment.tm_mday = day;
	moment.tm_hour = hour;
	return timegm(&moment);
}

/* Checks that before 1970 the zone is what it was at the start of 1970. */
static void
check_before_1970(void)
{
	static const char *const names[] = {"America/New_York", "Europe/London", "Asia/Singapore", "Pacific/Auckland"};
	struct ref_kind early;
	struct ref_kind start;
	size_t i;
	time_t back;
	char label[80];

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		setenv("TZ", names[i], 1);
		zed_tzset();
		ours_kind(0, &start);
		for (back = -1; back > -4000000000LL; back *= 7) {
			ours_kind(back, &early);
			snprintf(label, sizeof(label), "%s before 1970 is as it was in 1970 (at %ld)", names[i], (long)back);
			check(kind_equal(&early, &start), label);
		}
	}
}

/* Writes %z %Z of a broken-down time into a string. */
static void
zone_text(
	const struct tm *value,
	char *text,
	size_t size)
{
	text[0] = '\0';
	zed_strftime(text, size, "%z %Z", value);
}

/* Checks %z and %Z of strftime on times that name their zone and on one that does not. */
static void
check_strftime(void)
{
	struct tm moment;
	time_t when;
	char text[64];

	/* A time from gmtime is UTC, whatever the zone of the process. */
	setenv("TZ", "Asia/Tokyo", 1);
	zed_tzset();
	when = utc(2001, 9, 9, 1);
	zed_gmtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "+0000 UTC") == 0, "gmtime in a Tokyo process says +0000 UTC");

	/* A time from localtime says its own zone. */
	zed_localtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "+0900 JST") == 0, "localtime in Tokyo says +0900 JST");

	/* The zone of the time, not the zone now, is the one named. */
	setenv("TZ", "America/New_York", 1);
	zed_tzset();
	when = utc(1990, 7, 1, 12);
	zed_localtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "-0400 EDT") == 0, "New York on 1990-07-01 is -0400 EDT");
	when = utc(2005, 3, 20, 12);
	zed_localtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "-0500 EST") == 0, "New York on 2005-03-20 is -0500 EST");
	setenv("TZ", "Europe/Moscow", 1);
	zed_tzset();
	when = utc(2012, 6, 1, 12);
	zed_localtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "+0400 MSK") == 0, "Moscow in June 2012 is +0400 MSK");

	/* A time that was built by hand has no zone, and takes the current one. */
	setenv("TZ", "Asia/Tokyo", 1);
	zed_tzset();
	memset(&moment, 0, sizeof(moment));
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "+0900 JST") == 0, "a zeroed time in Tokyo is +0900 JST");
	setenv("TZ", "America/New_York", 1);
	zed_tzset();
	memset(&moment, 0, sizeof(moment));
	moment.tm_isdst = 1;
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "-0400 EDT") == 0, "a zeroed time with tm_isdst 1 in New York is -0400 EDT");
	moment.tm_isdst = 0;
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "-0500 EST") == 0, "a zeroed time with tm_isdst 0 in New York is -0500 EST");

	/* A POSIX string of the user's names its zone as before. */
	setenv("TZ", "PST8PDT,M3.2.0,M11.1.0", 1);
	zed_tzset();
	when = utc(2026, 7, 1, 12);
	zed_localtime_r(&when, &moment);
	zone_text(&moment, text, sizeof(text));
	check(strcmp(text, "-0700 PDT") == 0, "a POSIX TZ string still says -0700 PDT");
}

/* The thread of check_thread that changes the zone and calls tzset, until told to stop. */
static volatile int thread_stop;
static void *
thread_switch(
	void *argument)
{
	static const char *const zones[] = {"Asia/Tokyo", "America/New_York", "Europe/London"};
	unsigned int turn;

	(void)argument;
	turn = 0;
	while (!thread_stop) {
		ref_thread_tz(zones[turn % 3U]);
		zed_tzset();
		turn++;
	}
	return NULL;
}

/*
 * Checks that while another thread changes TZ and calls tzset, the name and
 * the offset localtime_r gives always go together and the name is a whole
 * string of a zone of the table.
 */
static void
check_thread(void)
{
	pthread_t thread;
	struct tm moment;
	time_t when;
	long turns;
	int bad;
	int ok;

	when = utc(2026, 7, 1, 12);
	bad = 0;
	ref_thread_tz("Asia/Tokyo");
	zed_tzset();
	thread_stop = 0;
	if (pthread_create(&thread, NULL, thread_switch, NULL) != 0) {
		check(0, "the thread starts");
		return;
	}

	/* Converts while the other thread switches among three zones. */
	for (turns = 0; turns < 400000; turns++) {
		memset(&moment, 0, sizeof(moment));
		zed_localtime_r(&when, &moment);
		ok = 0;
		if (moment.tm_gmtoff == 32400 && strcmp(moment.tm_zone, "JST") == 0)
			ok = 1;
		if (moment.tm_gmtoff == -14400 && strcmp(moment.tm_zone, "EDT") == 0)
			ok = 1;
		if (moment.tm_gmtoff == 3600 && strcmp(moment.tm_zone, "BST") == 0)
			ok = 1;
		if (!ok)
			bad++;
	}
	thread_stop = 1;
	pthread_join(thread, NULL);
	ref_thread_tz(NULL);
	check(bad == 0, "localtime_r under a changing TZ always names its own zone");
}

/* Logs one line, and tells whether its time is that of the zone at east seconds from UTC. */
static int
log_time_is(
	long east)
{
	char line[256];
	char expected[2][64];
	int ends[2];
	int saved;
	int i;
	ssize_t length;
	time_t now;
	struct tm fields;

	/* Logs with the standard error taken into a pipe. */
	if (pipe(ends) != 0)
		exit(2);
	saved = dup(2);
	dup2(ends[1], 2);
	now = time(NULL) + east;
	zed_syslog(LOG_NOTICE, "a line");
	dup2(saved, 2);
	close(saved);
	close(ends[1]);
	length = read(ends[0], line, sizeof(line) - 1);
	close(ends[0]);
	if (length <= 0)
		return 0;
	line[length] = '\0';

	/* The time it may carry: that second, or the next one. */
	for (i = 0; i < 2; i++) {
		fields = *gmtime(&now);
		strftime(expected[i], sizeof(expected[i]), "<37>%b %e %T test: a line", &fields);
		now++;
	}
	return strncmp(line, expected[0], strlen(expected[0])) == 0 || strncmp(line, expected[1], strlen(expected[1])) == 0;
}

/* Checks the time of the log's lines, and that logging leaves the program's own zone alone. */
static void
check_log(void)
{
	static const char *const own[] = {"JST-9", "Asia/Kolkata", "XST+8XDT,M3.2.0,M11.1.0", "", "Foo/Bar"};
	char name[2][16];
	char before[32];
	char after[32];
	size_t i;
	long offset;
	int kept;

	/* The system's zone has no daylight saving time, so that its offset is known at any date. */
	zed_openlog("test", LOG_PERROR, LOG_AUTH);
	for (i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
		file_replace("Asia/Shanghai\n");
		setenv("TZ", own[i], 1);
		zed_tzset();
		offset = zone_at(time(NULL), before);

		/* Any other program: the line's time is the program's. */
		secure_execution = 0;
		check(log_time_is(offset), "a program logs in its own zone");

		/* A set-user-ID program: the system's, and its own zone stays. */
		strcpy(name[0], zed_tzname[0]);
		strcpy(name[1], zed_tzname[1]);
		kept = zed_daylight;
		secure_execution = 1;
		check(log_time_is(28800), "a set-user-ID program logs in the system's zone");
		check(strcmp(name[0], zed_tzname[0]) == 0 && strcmp(name[1], zed_tzname[1]) == 0, "logging leaves tzname alone");
		check(kept == zed_daylight, "logging leaves daylight alone");
		check(zone_at(time(NULL), after) == offset && strcmp(before, after) == 0, "a set-user-ID program's own zone is still TZ's");
		check(log_time_is(28800), "and its next line is the system's again");
	}

	/* A daylight saving zone of the system, in winter and in summer, on the conversion alone. */
	file_replace("America/New_York\n");
	zed_tzset();
	wait_a_second();
	for (i = 0; i < 2; i++) {
		struct tm fields;
		time_t when;

		when = utc(2026 + 14 * (int)i, i == 0 ? 1 : 7, 15, 12);
		__libc_timezone_log_localtime(&when, &fields);
		check(fields.tm_hour == (i == 0 ? 7 : 8) && strcmp(fields.tm_zone, i == 0 ? "EST" : "EDT") == 0, "the system's daylight saving time");
	}

	/* No file: UTC; and without TZ the two agree. */
	file_remove();
	wait_a_second();
	check(log_time_is(0), "a set-user-ID program logs in UTC when no zone is named");
	unsetenv("TZ");
	file_replace("Asia/Tokyo\n");
	wait_a_second();
	check(log_time_is(32400), "a set-user-ID program without TZ logs as before");
	secure_execution = 0;
	check(log_time_is(32400), "a program without TZ logs as before");
}

int
main(void)
{
	char abbr[32];
	struct stat before;
	struct timespec stamps[2];
	size_t i;
	long offset;
	int saved;

	/* The samples after the fixed ones: every hour from 2026-01-01. */
	for (i = 0; i < SAMPLE_STEPS; i++)
		sample_times[SAMPLE_FIXED + i] = 1767225600 + (time_t)i * 3600;

	/* Nothing set and no file: UTC. */
	unsetenv("TZ");
	file_remove();
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "no TZ and no file is UTC");

	/* errno is left as it was by a look at a file that is not there. */
	wait_a_second();
	errno = 1234;
	zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone");

	/* errno is left as it was also when the file is read, and by tzset. */
	file_replace("Asia/Tokyo\n");
	errno = 1234;
	zed_tzset();
	saved = errno;
	check(saved == 1234, "errno is left alone by tzset reading the file");
	file_replace("Asia/Seoul\n");
	wait_a_second();
	errno = 1234;
	zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone by a look that reads the file");

	/* The file names the zone. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	offset = zone_at(sample_times[1], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "file Asia/Tokyo is JST +0900");

	/* A carriage return and a second line do not matter. */
	file_replace("Asia/Seoul\r\nAsia/Tokyo\n");
	zed_tzset();
	offset = zone_at(sample_times[1], abbr);
	check(offset == 32400 && strcmp(abbr, "KST") == 0, "first line only, CR dropped");

	/* TZ in three forms is the same zone, and wins over the file. */
	file_replace("Europe/Paris\n");
	setenv("TZ", "Asia/Tokyo", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=Asia/Tokyo");
	setenv("TZ", ":Asia/Tokyo", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=:Asia/Tokyo");
	setenv("TZ", "JST-9", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400 && strcmp(abbr, "JST") == 0, "TZ=JST-9");

	/* A change of TZ is seen without tzset, as before. */
	setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
	offset = zone_at(sample_times[0], abbr);
	check(offset == -18000 && strcmp(abbr, "EST") == 0, "TZ changed without tzset");

	/* An empty TZ is UTC, though the file names a zone. */
	setenv("TZ", "", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "TZ empty is UTC");

	/* A name nobody knows is UTC, in TZ and in the file. */
	setenv("TZ", "Foo/Bar", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "TZ=Foo/Bar is UTC");
	setenv("TZ", ":Foo/Bar", 1);
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0, "TZ=:Foo/Bar is UTC");
	unsetenv("TZ");
	file_replace("Foo/Bar\n");
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 0 && strcmp(abbr, "UTC") == 0, "file Foo/Bar is UTC");

	/* Contents the rule refuses are UTC, though a zone follows. */
	{
		static const char *const bad[] = {
			"/usr/share/zoneinfo/Asia/Tokyo\n", "../Asia/Tokyo\n",
			"Asia//Tokyo\n", "-Asia/Tokyo\n", "Asia/Tok yo\n",
			"\n", "", "Asia/Tokyo/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
		};

		for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
			file_replace(bad[i]);
			zed_tzset();
			offset = zone_at(sample_times[0], abbr);
			check(offset == 0, bad[i][0] == '\0' ? "empty file is UTC" : "invalid file content is UTC");
		}
	}

	/* A file replaced by a rename is seen by tzset at once. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	file_replace("America/New_York\n");
	zed_tzset();
	offset = zone_at(sample_times[0], abbr);
	check(offset == -18000 && strcmp(abbr, "EST") == 0, "rename seen by tzset at once");

	/* Within a second the file is not looked at again; after it, it is. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	file_replace("Europe/Paris\n");
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400, "file looked at no more than once a second");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 3600 && strcmp(abbr, "CET") == 0, "rename seen after a second");

	/* The file taken away is UTC after a second, and errno is still as it was. */
	file_remove();
	wait_a_second();
	errno = 1234;
	offset = zone_at(sample_times[0], abbr);
	saved = errno;
	check(saved == 1234, "errno is left alone when the file has gone");
	check(offset == 0, "file removed is UTC after a second");

	/* The file put back is seen. */
	file_replace("Asia/Tokyo\n");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 32400, "file put back is seen after a second");

	/* A file whose device, inode, size and time are as they were is not read again. */
	file_replace("Asia/Tokyo\n");
	zed_tzset();
	stat(LIBC_TIMEZONE_FILE, &before);
	file_write("Asia/Seoul\n");
	stamps[0] = before.st_atim;
	stamps[1] = before.st_mtim;
	utimensat(AT_FDCWD, LIBC_TIMEZONE_FILE, stamps, 0);
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(strcmp(abbr, "JST") == 0, "same identity is not read again");

	/* A file written in place with another size is read again. */
	file_write("Asia/Hong_Kong\n");
	wait_a_second();
	offset = zone_at(sample_times[0], abbr);
	check(offset == 28800 && strcmp(abbr, "HKT") == 0, "size change is read again");

	/* Each name of the table equals the host's zone, by TZ and by the file. */
	for (i = 0; i < __libc_tz_name_count; i++) {
		compare_with_host(__libc_tz_text + __libc_tz_name[i].name, 0);
		compare_with_host(__libc_tz_text + __libc_tz_name[i].name, 1);
	}

	/* The table is of the zones Settings offers and their old names. */
	check(__libc_tz_zone_count >= 31, "the table has the 30 zones of Settings and Etc/UTC");
	check(timezone_find("Asia/Tokyo") == timezone_find("Japan"), "an alias is the zone it stands for");
	check(timezone_find("Asia/Tokyo") != timezone_find("Asia/Seoul"), "two zones are two");
	check(timezone_find("Asia/Toky") == NULL && timezone_find("Asia/Tokyo/") == NULL &&
	    timezone_find("asia/tokyo") == NULL && timezone_find("") == NULL, "a name must match exactly");

	/* From 1970 to 2100 every name equals the host's, and mktime works. */
	unsetenv("TZ");
	file_remove();
	for (i = 0; i < __libc_tz_name_count; i++)
		compare_full(__libc_tz_text + __libc_tz_name[i].name);
	check_before_1970();
	check_strftime();
	check_thread();
	check_log();

	file_remove();

	/* The result. */
	if (failures != 0) {
		printf("timezone-system-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("%ld checks, %ld host changes compared\n", checks_made, changes_compared);
	printf("timezone-system-host-test: PASS\n");
	return 0;
}
