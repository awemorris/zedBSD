/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's alarms (userland/desktop/calendar/core/alarm.[ch]).
 *
 * Time is given to every call.  Each case uses a folder of its own for what
 * was told and drives the looks as the window does: take the lock, list the
 * alarms of the last day, say the ones due, write.
 */

#include "userland/desktop/calendar/core/alarm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define GROUP_ROOM 700
#define RING_ROOM 1100

/* 2030-01-07 00:00:00 UTC, a Monday. */
#define MONDAY 1893974400LL

/* The words the looks say. */
static const struct ce_words words = {
	"{1}-{2}", "{1}-{2} at {3}", "Started at {1}", "All day", "{1} at {2}", "{1} events", "You have an event", "Open Calendar"
};

/* What one look found and said. */
struct look {
	struct ce_told told;
	int64_t now;
	struct ce_ring rings[RING_ROOM];
	size_t count;
	struct ce_say say[CE_SAY_MAX];
	size_t says;
};

/* The events a case looks at. */
struct set {
	struct ce_group *groups[GROUP_ROOM];
	size_t count;
};

static unsigned test_failures;
static unsigned test_checks;
static const char *test_root;
static const struct ce_zone *test_zone;
static struct look found;

static void test_check(int held, const char *what, int line);

#define CHECK(held)	test_check((held) != 0, #held, __LINE__)

static void
test_check(
	int held,
	const char *what,
	int line)
{
	test_checks++;
	if (held)
		return;
	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

/* A folder for one case, made anew. */
static const char *
folder(
	const char *name)
{
	static char path[CE_PATH_MAX];

	(void)snprintf(path, sizeof(path), "%s/%s", test_root, name);

	return path;
}

/* A clock of UTC as iCalendar writes it. */
static void
stamp(
	int64_t when,
	char *text,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(ce_zone_utc(), when, &clock, &east);
	(void)snprintf(text, room, "%04d%02d%02dT%02d%02d%02dZ", clock.year, clock.month, clock.day, clock.hour, clock.minute, clock.second);
}

/* Adds the events of an iCalendar text to a set. */
static void
add_text(
	struct set *set,
	const char *text)
{
	struct ce_ics *ics;
	struct ce_group **groups;
	size_t count;
	size_t index;
	int error;

	error = ce_ics_read(text, strlen(text), &ics);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = ce_ics_groups(ics, &groups, &count);
	CHECK(error == 0 && count == 1);
	for (index = 0; index < count && set->count < GROUP_ROOM; index++) {
		set->groups[set->count] = groups[index];
		set->count++;
	}
	free(groups);
	ce_ics_free(ics);
}

/*
 * Adds an event in UTC: its start and length in minutes, its alarm in
 * minutes before (NO_ALARM for none written), extra lines.
 */
#define NO_ALARM (-100000)

static void
add_event(
	struct set *set,
	const char *uid,
	const char *title,
	int64_t start,
	int minutes,
	int alarm,
	const char *extra)
{
	char from[32];
	char to[32];
	char alert[160];
	char text[1024];

	stamp(start, from, sizeof(from));
	stamp(start + minutes * 60, to, sizeof(to));
	alert[0] = '\0';
	if (alarm != NO_ALARM)
		(void)snprintf(alert, sizeof(alert), "BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:%sPT%dM\r\nEND:VALARM\r\n", alarm < 0 ? "" : "-", alarm < 0 ? -alarm : alarm);
	(void)snprintf(text, sizeof(text), "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20290101T000000Z\r\nSUMMARY:%s\r\nDTSTART:%s\r\nDTEND:%s\r\n%s%sEND:VEVENT\r\nEND:VCALENDAR\r\n",
	    uid, title, from, to, extra, alert);
	add_text(set, text);
}

static void
set_clear(
	struct set *set)
{
	size_t index;

	for (index = 0; index < set->count; index++)
		ce_group_free(set->groups[index]);
	set->count = 0;
}

static int
ring_take(
	void *context,
	const struct ce_ring *ring)
{
	struct look *look = context;

	if (ce_told_take(&look->told, ring, look->now) && look->count < RING_ROOM) {
		look->rings[look->count] = *ring;
		look->count++;
	}

	return 0;
}

/* One look: returns the notifications said, or -1 when the lock was not had. */
static int
look_at(
	const char *directory,
	const struct set *set,
	int64_t now,
	unsigned wait_ms,
	int write_out)
{
	size_t index;
	int error;

	error = ce_told_begin(directory, now, wait_ms, &found.told);
	if (error != 0)
		return -1;
	found.now = now;
	found.count = 0;
	found.says = 0;
	for (index = 0; set != NULL && index < set->count; index++) {
		error = ce_rings(set->groups[index], now - 86400, now, test_zone, NULL, 0, ring_take, &found);
		CHECK(error == 0);
	}
	CHECK(ce_rings_say(found.rings, found.count, now, test_zone, &words, found.say, &found.says) == 0);
	if (write_out) {
		(void)ce_told_end(&found.told, now);
	} else {
		ce_told_drop(&found.told);
	}

	return (int)found.says;
}

#define LOOK(directory, set, now)	look_at((directory), (set), (now), 0U, 1)

/* 1: each turn of a daily series is told once when looked every minute for 7 days. */
static void
test_minutes(void)
{
	static struct set set;
	const char *dir = folder("minutes");
	int64_t now;
	int said = 0;

	add_event(&set, "daily@t", "Stand-up", MONDAY + 9 * 3600, 30, 10, "RRULE:FREQ=DAILY;COUNT=7\r\n");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	for (now = MONDAY + 60; now <= MONDAY + 7 * 86400; now += 60) {
		int got = LOOK(dir, &set, now);

		if (got > 0) {
			CHECK((now - MONDAY) % 86400 == 9 * 3600 - 600);
			said += got;
		}
	}
	CHECK(said == 7);
	set_clear(&set);
}

/* 2 and 3: gaps in the looks, ended events and started ones. */
static void
test_gaps(void)
{
	static struct set set;
	const char *dir;

	/* A 30-hour event rung at 09:50; a gap of 1 and of 23 hours still tells it, 25 hours does not. */
	add_event(&set, "long@t", "Long", MONDAY + 10 * 3600, 30 * 60, 10, "");
	dir = folder("gap1");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60 + 3600) == 1);
	CHECK(strcmp(found.say[0].body, "Started at 10:00") == 0);
	dir = folder("gap23");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60 + 23 * 3600) == 1);
	dir = folder("gap25");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60 + 25 * 3600) == 0);
	set_clear(&set);

	/* A short event that is over says nothing; one started 20 minutes ago says so; the times and place otherwise. */
	add_event(&set, "short@t", "Short", MONDAY + 10 * 3600, 15, 10, "");
	dir = folder("ended");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 11 * 3600) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 11 * 3600 + 60) == 0);
	set_clear(&set);
	add_event(&set, "run@t", "Run", MONDAY + 10 * 3600, 60, 10, "LOCATION:Room A\r\n");
	dir = folder("started");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 10 * 3600 + 20 * 60) == 1);
	CHECK(strcmp(found.say[0].body, "Started at 10:00") == 0);
	CHECK(strcmp(found.say[0].show, "2030-01-07") == 0);
	dir = folder("ontime");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60) == 1);
	CHECK(strcmp(found.say[0].title, "Run") == 0);
	CHECK(strcmp(found.say[0].body, "10:00-11:00 at Room A") == 0);
	set_clear(&set);
}

/* 4 and 9: many at once are one; copies with one title are one. */
static void
test_many(void)
{
	static struct set set;
	const char *dir;
	char uid[32];
	char title[32];
	int index;

	for (index = 0; index < 6; index++) {
		(void)snprintf(uid, sizeof(uid), "m%d@t", index);
		(void)snprintf(title, sizeof(title), "Meeting %d", index);
		add_event(&set, uid, title, MONDAY + 10 * 3600, 60, 10, "");
	}
	dir = folder("many");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60) == 1);
	CHECK(strcmp(found.say[0].title, "6 events") == 0);
	CHECK(strcmp(found.say[0].body, "Open Calendar") == 0);
	set_clear(&set);

	add_event(&set, "one@t", "Same", MONDAY + 10 * 3600, 60, 10, "");
	add_event(&set, "two@t", "Same", MONDAY + 10 * 3600, 60, 10, "");
	add_event(&set, "three@t", "Same", MONDAY + 10 * 3600, 60, 10, "X-KEILAND-COPIED-FROM:one@t\r\n");
	dir = folder("copies");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 50 * 60) == 1);
	set_clear(&set);
}

/* 5: two programs looking at the same time tell it once. */
static void
test_two(void)
{
	static struct set set;
	const char *dir = folder("two");
	int pipes[2];
	int child;
	int index;
	int total = 0;
	int counted;
	int status;
	int kid;

	add_event(&set, "two@t", "Both", MONDAY + 10 * 3600, 60, 10, "");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(pipe(pipes) == 0);
	for (kid = 0; kid < 2; kid++) {
		child = fork();
		if (child == 0) {
			int said = 0;

			for (index = 0; index < 100; index++) {
				int got = look_at(dir, &set, MONDAY + 9 * 3600 + 50 * 60, 5000U, 1);

				if (got > 0)
					said += got;
			}
			(void)!write(pipes[1], &said, sizeof(said));
			_exit(0);
		}
	}
	(void)close(pipes[1]);
	while (read(pipes[0], &counted, sizeof(counted)) == (ssize_t)sizeof(counted))
		total += counted;
	(void)close(pipes[0]);
	while (wait(&status) > 0)
		continue;
	CHECK(total == 1);
	set_clear(&set);
}

/* 6: stopped before the write, it is told again, not lost. */
static void
test_stopped(void)
{
	static struct set set;
	const char *dir = folder("stopped");

	add_event(&set, "stop@t", "Stop", MONDAY + 10 * 3600, 60, 10, "");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(look_at(dir, &set, MONDAY + 9 * 3600 + 50 * 60, 0U, 0) == 1);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 51 * 60) == 1);
	CHECK(LOOK(dir, &set, MONDAY + 9 * 3600 + 52 * 60) == 0);
	set_clear(&set);
}

static void
put_file(
	const char *directory,
	const char *text)
{
	char path[CE_PATH_MAX + 8];
	int fd;

	(void)mkdir(directory, 0700);
	(void)snprintf(path, sizeof(path), "%s/told", directory);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0);
	(void)!write(fd, text, strlen(text));
	(void)close(fd);
}

/* 7 and 15: no file, a broken one, one in the future, one that cannot be written. */
static void
test_file(void)
{
	static struct set set;
	const char *dir;
	char text[128];
	int64_t at = MONDAY + 9 * 3600 + 50 * 60;

	add_event(&set, "file@t", "File", MONDAY + 10 * 3600, 60, 10, "");

	/* The first time ever, a moment past is not told. */
	dir = folder("first");
	CHECK(LOOK(dir, &set, at + 60) == 0);
	CHECK(LOOK(dir, &set, at + 120) == 0);

	/* A broken file is as none, and is written again. */
	dir = folder("broken");
	put_file(dir, "garbage\n");
	CHECK(LOOK(dir, &set, at + 60) == 0);
	CHECK(LOOK(dir, &set, at + 86400 + 60) == 0);

	/* A moment in the future is taken as now: the alarm still to come is told. */
	dir = folder("future");
	(void)snprintf(text, sizeof(text), "2 %lld %lld\n", (long long)(at + 86400 * 30), (long long)(at + 86400 * 30));
	put_file(dir, text);
	CHECK(LOOK(dir, &set, at - 3600) == 0);
	CHECK(LOOK(dir, &set, at) == 1);

	/* A folder that cannot be written still tells, once in the program. */
	dir = folder("readonly");
	(void)snprintf(text, sizeof(text), "2 %lld %lld\n", (long long)(at - 3600), (long long)(at - 3600));
	put_file(dir, text);
	CHECK(chmod(dir, 0500) == 0);
	CHECK(LOOK(dir, &set, at) == 1);
	CHECK(LOOK(dir, &set, at + 60) == 0);
	CHECK(chmod(dir, 0700) == 0);
	set_clear(&set);
}

/* 8: all day on the day the clock changes, told at 9 o'clock. */
static void
test_date(void)
{
	static struct set set;
	const char *dir = folder("date");
	int64_t nine;
	struct ce_time clock;

	add_text(&set, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:d@t\r\nDTSTAMP:20290101T000000Z\r\nSUMMARY:Trip\r\nDTSTART;VALUE=DATE:20300310\r\nDTEND;VALUE=DATE:20300311\r\n"
	    "BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:PT9H\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	test_zone = ce_zone_named("America/New_York");
	CHECK(test_zone != NULL);
	memset(&clock, 0, sizeof(clock));
	clock.year = 2030;
	clock.month = 3;
	clock.day = 10;
	clock.hour = 9;
	nine = ce_zone_instant(test_zone, &clock, NULL);
	CHECK(LOOK(dir, &set, nine - 3600) == 0);
	CHECK(LOOK(dir, &set, nine - 60) == 0);
	CHECK(LOOK(dir, &set, nine) == 1);
	CHECK(strcmp(found.say[0].body, "All day") == 0);
	CHECK(strcmp(found.say[0].show, "2030-03-10") == 0);
	test_zone = ce_zone_utc();
	set_clear(&set);
}

/* 10: a clock put back a day does not tell again. */
static void
test_back(void)
{
	static struct set set;
	const char *dir = folder("back");
	int64_t at = MONDAY + 9 * 3600 + 50 * 60;
	int64_t now;
	int said = 0;

	add_event(&set, "back@t", "Back", MONDAY + 10 * 3600, 60, 10, "");
	CHECK(LOOK(dir, &set, MONDAY) == 0);
	CHECK(LOOK(dir, &set, at) == 1);
	CHECK(LOOK(dir, &set, at - 86400) == 0);
	for (now = at - 86400; now <= at + 3600; now += 1800)
		said += LOOK(dir, &set, now);
	CHECK(said == 0);
	set_clear(&set);
}

/* 11 and 12: an event added after its alarm's moment. */
static void
test_late_added(void)
{
	static struct set set;
	const char *dir;
	int64_t ten = MONDAY + 10 * 3600;

	dir = folder("added");
	CHECK(LOOK(dir, &set, ten - 3600) == 0);
	CHECK(LOOK(dir, &set, ten + 4 * 60) == 0);
	add_event(&set, "new@t", "New", ten + 10 * 60, 60, 10, "");
	CHECK(LOOK(dir, &set, ten + 5 * 60) == 1);
	CHECK(LOOK(dir, &set, ten + 6 * 60) == 0);
	set_clear(&set);
	add_event(&set, "gone@t", "Gone", ten + 10 * 60, 60, 10, "");
	CHECK(LOOK(dir, &set, ten + 15 * 60) == 0);
	set_clear(&set);

	dir = folder("arrived");
	CHECK(LOOK(dir, &set, ten - 3600) == 0);
	CHECK(LOOK(dir, &set, ten + 2 * 60) == 0);
	add_event(&set, "sync@t", "Sync", ten + 10 * 60, 60, 10, "");
	CHECK(LOOK(dir, &set, ten + 3 * 60) == 1);
	set_clear(&set);
}

/* 13: a time moved after it rang rings once at the new time. */
static void
test_moved(void)
{
	static struct set set;
	const char *dir = folder("moved");
	int64_t ten = MONDAY + 10 * 3600;

	add_event(&set, "mv@t", "Move", ten, 60, 10, "");
	CHECK(LOOK(dir, &set, ten - 3600) == 0);
	CHECK(LOOK(dir, &set, ten - 600) == 1);
	set_clear(&set);
	add_event(&set, "mv@t", "Move", ten + 3600, 60, 10, "");
	CHECK(LOOK(dir, &set, ten - 540) == 0);
	CHECK(LOOK(dir, &set, ten + 3000) == 1);
	CHECK(LOOK(dir, &set, ten + 3060) == 0);
	set_clear(&set);
}

/* 14: more marks than are kept do not ring the old ones again. */
static void
test_full(void)
{
	static struct set set;
	const char *dir = folder("full");
	char uid[32];
	char title[32];
	int64_t at = MONDAY + 10 * 3600;
	int index;

	for (index = 0; index < 600; index++) {
		(void)snprintf(uid, sizeof(uid), "f%d@t", index);
		(void)snprintf(title, sizeof(title), "F %d", index);
		add_event(&set, uid, title, at + index, 60, NO_ALARM, "");
	}
	CHECK(set.count == 600);
	CHECK(LOOK(dir, &set, at - 60) == 0);
	CHECK(LOOK(dir, &set, at + 700) == 1);
	CHECK(found.count >= 512);
	CHECK(found.told.mark_count <= CE_TOLD_MARKS);
	CHECK(LOOK(dir, &set, at + 760) == 0);
	CHECK(found.count == 0);
	set_clear(&set);
}

/* The marks of the events: none, the calendar's, the copy's, and the next moment. */
static int
count_rings(
	void *context,
	const struct ce_ring *ring)
{
	int *count = context;

	(void)ring;
	(*count)++;

	return 0;
}

static void
test_kinds(void)
{
	static struct set set;
	static const int standard[2] = { 5, 30 };
	int count = 0;

	add_event(&set, "none@t", "None", MONDAY + 36000, 60, NO_ALARM, "X-KEILAND-ALARM:NONE\r\n");
	CHECK(ce_rings(set.groups[0], MONDAY, MONDAY + 86400, ce_zone_utc(), standard, 2, count_rings, &count) == 0);
	CHECK(count == 0);
	CHECK(ce_ring_next(set.groups[0], MONDAY, ce_zone_utc(), standard, 2) == INT64_MAX);
	set_clear(&set);

	/* One months ahead is to come; one years past its last turn is not. */
	add_event(&set, "far@t", "Far", MONDAY + 100 * 86400 + 36000, 60, NO_ALARM, "");
	CHECK(ce_ring_next(set.groups[0], MONDAY, ce_zone_utc(), NULL, 0) == MONDAY + 100 * 86400 + 36000);
	CHECK(ce_ring_next(set.groups[0], MONDAY + 200 * 86400, ce_zone_utc(), NULL, 0) == INT64_MAX);
	set_clear(&set);

	/* A yearly one is found again after its turn. */
	add_event(&set, "yearly@t", "Yearly", MONDAY + 36000, 60, NO_ALARM, "RRULE:FREQ=YEARLY\r\n");
	CHECK(ce_ring_next(set.groups[0], MONDAY + 86400, ce_zone_utc(), NULL, 0) > MONDAY + 300 * 86400);
	CHECK(ce_ring_next(set.groups[0], MONDAY + 86400, ce_zone_utc(), NULL, 0) < MONDAY + 400 * 86400);
	set_clear(&set);

	/* A timed event with no alarm written rings at its start. */
	add_event(&set, "bare@t", "Bare", MONDAY + 36000, 60, NO_ALARM, "");
	CHECK(ce_ring_next(set.groups[0], MONDAY, ce_zone_utc(), NULL, 0) == MONDAY + 36000);
	count = 0;
	CHECK(ce_rings(set.groups[0], MONDAY + 36000 - 1, MONDAY + 36000, ce_zone_utc(), NULL, 0, count_rings, &count) == 0);
	CHECK(count == 1);
	set_clear(&set);
}

int
main(
	int argc,
	char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: calendar-alarm-host-test FOLDER\n");
		return 2;
	}
	test_root = argv[1];
	test_zone = ce_zone_utc();

	test_minutes();
	test_gaps();
	test_many();
	test_two();
	test_stopped();
	test_file();
	test_date();
	test_back();
	test_late_added();
	test_moved();
	test_full();
	test_kinds();

	printf("checks: %u\n", test_checks);
	if (test_failures != 0) {
		printf("calendar-alarm: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("calendar-alarm: PASS\n");

	return 0;
}
