/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of one CalDAV object read into a record of Calendar's table
 * (calendarsync/caldav-item.c): the series it holds, the lines of its
 * repetition, who is in it, what may be done, and damaged objects.
 */

#include "userland/desktop/calendarsync/caldav-item.h"

#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The range the turns of the tests are walked in: 2026-01-01 to 2026-03-01 UTC. */
#define FROM	1767225600LL
#define TO	1772323200LL

/* The number of checks that failed. */
static int failures;

/* The account's user, with one mail, at a server that sends invitations. */
static const char *const self_mails[] = { "me@example.com" };
static const struct cd_self self_scheduling = { self_mails, 1, 1 };

/* What one walk over a series saw, one line per turn. */
struct seen {
	char text[4096];
	size_t used;
};

static void check(int good, const char *what, int line);
static struct ce_item *read_item(const char *text, const struct cd_self *self, int line);
static int see(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void walk_group(const struct ce_group *group, struct seen *seen);
static void walk_text(const char *text, struct seen *seen);
static struct ce_item *round_trip(const struct ce_item *item, int line);
static void walk_item(const struct ce_item *item, struct seen *seen);
static void test_series(void);
static void test_one_object(const char *text, unsigned kind, const char *turns, int line);

/*
 * Runs the tests and tells the result.
 */
int
main(void)
{
	/* I1: a single event, a weekly series and a whole day. */
	test_series();

	/* The last line tells the result. */
	if (failures != 0) {
		printf("calendarsync-caldav-item: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-caldav-item: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and tells the line of a failed one. */
static void
check(
	int good,
	const char *what,
	int line)
{
	/* A check that holds says nothing. */
	if (good)
		return;

	failures++;
	printf("line %d: %s\n", line, what);
}

/* Reads an object that must be good. */
static struct ce_item *
read_item(
	const char *text,
	const struct cd_self *self,
	int line)
{
	struct ce_item *item;
	int error;

	/* Reads it with a fixed id and version. */
	item = NULL;
	error = cd_item_read(text, strlen(text), "/cal/1.ics", "\"etag-1\"", self, &item);
	if (error != 0)
		printf("error %d\n", error);
	check(error == 0 && item != NULL, "a good object is read", line);

	/* Succeeded: NULL when it was refused. */
	return item;
}

/* Writes one turn of a walk down. */
static int
see(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct seen *seen;
	int count;

	seen = context;
	count = snprintf(seen->text + seen->used, sizeof(seen->text) - seen->used, "%s %lld %lld %s|",
			 turn->name, (long long)turn->instant, (long long)end, event->title != NULL ? event->title : "");
	if (count > 0)
		seen->used += (size_t)count;

	/* The walk goes on. */
	return 0;
}

/* Writes down every turn of a series in the range of the tests. */
static void
walk_group(
	const struct ce_group *group,
	struct seen *seen)
{
	unsigned partly;
	int error;

	memset(seen, 0, sizeof(*seen));
	error = ce_group_each(group, FROM, TO, ce_zone_utc(), see, seen, &partly);
	check(error == 0, "the series is walked", __LINE__);
}

/* Walks the first series of a text as the reader of files reads it. */
static void
walk_text(
	const char *text,
	struct seen *seen)
{
	struct ce_ics *ics;
	struct ce_group **groups;
	size_t count;
	int error;

	ics = NULL;
	error = ce_ics_read(text, strlen(text), &ics);
	check(error == 0, "the text is a calendar", __LINE__);
	if (error != 0)
		return;
	groups = NULL;
	count = 0;
	error = ce_ics_groups(ics, &groups, &count);
	check(error == 0 && count != 0, "it holds a series", __LINE__);
	if (error == 0 && count != 0)
		walk_group(groups[0], seen);
	ce_groups_free(groups, count);
	ce_ics_free(ics);
}

/* Writes a record and reads it back, as the table does. */
static struct ce_item *
round_trip(
	const struct ce_item *item,
	int line)
{
	struct ce_item *back;
	char *record;
	size_t length;
	int error;

	record = NULL;
	length = 0;
	error = ce_item_write(item, &record, &length);
	if (error != 0)
		printf("error %d\n", error);
	check(error == 0, "the record is written", line);
	if (error != 0)
		return NULL;
	back = NULL;
	error = ce_item_read(record, length, &back);
	check(error == 0, "the record is read back", line);
	free(record);

	/* Succeeded: NULL when it could not be read. */
	return back;
}

/* Walks the series an item alone makes, as the application does. */
static void
walk_item(
	const struct ce_item *item,
	struct seen *seen)
{
	struct ce_group *group;
	const struct ce_item *one;
	int error;

	group = NULL;
	one = item;
	error = ce_items_group(&one, 1, &group);
	check(error == 0, "the items make a series", __LINE__);
	if (error != 0)
		return;
	walk_group(group, seen);
	ce_group_free(group);
}

/* Reads one object, sends it through the table and compares its turns. */
static void
test_one_object(
	const char *text,
	unsigned kind,
	const char *turns,
	int line)
{
	struct ce_item *item;
	struct ce_item *back;
	struct seen direct;
	struct seen through;

	item = read_item(text, &self_scheduling, line);
	if (item == NULL)
		return;
	check(item->kind == kind, "the kind", line);
	check(item->raw != NULL && strcmp(item->raw, text) == 0, "the whole object, byte for byte", line);
	check(item->event->id != NULL && strcmp(item->event->id, "/cal/1.ics") == 0, "the id", line);
	check(item->event->etag != NULL && strcmp(item->event->etag, "\"etag-1\"") == 0, "the version", line);

	/* The same turns as the reader of files gives, and the ones expected. */
	back = round_trip(item, line);
	if (back != NULL) {
		walk_text(text, &direct);
		walk_item(back, &through);
		if (strcmp(through.text, turns) != 0)
			printf("got %s\n", through.text);
		check(strcmp(through.text, turns) == 0, "the turns", line);
		check(strcmp(through.text, direct.text) == 0, "as the reader of files", line);
		ce_item_free(back);
	}
	ce_item_free(item);
}

/*
 * I1: a single event, a weekly series with a removed and a moved turn in a
 * zone of its own, and a whole day.
 */
static void
test_series(void)
{
	static const char single[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:single@example.com\r\nDTSTART:20260110T090000Z\r\nDTEND:20260110T100000Z\r\n"
		"SUMMARY:Once\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char weekly[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Office Time\r\n"
		"BEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0300\r\nTZOFFSETTO:+0300\r\nEND:STANDARD\r\n"
		"END:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:weekly@example.com\r\nDTSTART;TZID=Office Time:20260105T100000\r\n"
		"DURATION:PT1H\r\nRRULE:FREQ=WEEKLY;COUNT=5\r\nEXDATE;TZID=Office Time:20260119T100000\r\n"
		"SUMMARY:Weekly\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:weekly@example.com\r\nRECURRENCE-ID;TZID=Office Time:20260126T100000\r\n"
		"DTSTART;TZID=Office Time:20260127T140000\r\nDTEND;TZID=Office Time:20260127T150000\r\n"
		"SUMMARY:Moved\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char day[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:day@example.com\r\nDTSTART;VALUE=DATE:20260111\r\nDTEND;VALUE=DATE:20260112\r\n"
		"SUMMARY:Holiday\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";

	/* 2026-01-10 09:00 UTC is 1768035600, one hour long. */
	test_one_object(single, CE_ITEM_ONE, "20260110T090000Z 1768035600 1768039200 Once|", __LINE__);

	/*
	 * The clock of the zone is three hours ahead of UTC: 10:00 is 07:00 UTC.
	 * Five Mondays from 01-05, the third removed and the fourth moved.
	 */
	test_one_object(weekly, CE_ITEM_SERIES,
			"20260105T100000 1767596400 1767600000 Weekly|"
			"20260112T100000 1768201200 1768204800 Weekly|"
			"20260126T100000 1769511600 1769515200 Moved|"
			"20260202T100000 1770015600 1770019200 Weekly|",
			__LINE__);

	/* A whole day is shown from midnight to midnight where it is shown. */
	test_one_object(day, CE_ITEM_ONE, "20260111 1768089600 1768176000 Holiday|", __LINE__);
}
