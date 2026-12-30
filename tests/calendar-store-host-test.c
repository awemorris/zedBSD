/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's store (userland/desktop/calendar/store.c): events
 * other programs put in its folders -- with an alarm inside, in a file not
 * named after the UID, without a UID, several in one file, too long to be
 * read whole -- are read, kept and removed without losing or doubling one,
 * a change keeps the lines the store does not hold, and a write that fails
 * leaves the file that was there.  Other folders of the root are calendars
 * of their own, numbered once each.
 */

#include "userland/desktop/calendar/calendar.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest file the test reads back. */
#define TEST_FILE_MAX		131072U

/* The folder the test works in, and the store's root of the case. */
static const char *test_folder;
static char test_root[1024];

/* How many checks failed. */
static unsigned test_failures;

/* Reports a check that failed. */
static void
test_check(
	int held,
	const char *what,
	int line)
{
	/* A check that held says nothing. */
	if (held)
		return;

	/* One that did not is counted. */
	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(held)	test_check((held) != 0, #held, __LINE__)

/* The store says how many folders were left out; the test counts the lines. */
static unsigned test_logs;

/*
 * The log of the program, only counted here.
 */
void
cal_log(
	const char *format,
	...)
{
	UNUSED_PARAMETER(format);
	test_logs++;
}

/* Starts a case: a store of its own with its folders, closed again. */
static void
test_begin(
	const char *name)
{
	int error;

	(void)snprintf(test_root, sizeof(test_root), "%s/%s", test_folder, name);
	error = cal_store_open(test_root);
	CHECK(error == 0);
	cal_store_close();
}

/* Makes the path of a file under the case's root. */
static const char *
test_path(
	const char *name)
{
	static char path[2048];

	(void)snprintf(path, sizeof(path), "%s/%s", test_root, name);
	return path;
}

/* Writes a file under the case's root. */
static void
test_put(
	const char *name,
	const char *text)
{
	FILE *file;

	file = fopen(test_path(name), "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(text, file);
	CHECK(fclose(file) == 0);
}

/* Reports whether a file under the case's root holds exactly a text. */
static int
test_holds(
	const char *name,
	const char *text)
{
	static char read_back[TEST_FILE_MAX];
	size_t length;
	FILE *file;

	file = fopen(test_path(name), "r");
	if (file == NULL)
		return 0;
	length = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	(void)fclose(file);
	read_back[length] = '\0';
	return strcmp(read_back, text) == 0;
}

/* Reports whether a file under the case's root is there. */
static int
test_there(
	const char *name)
{
	return access(test_path(name), F_OK) == 0;
}

/* Opens the case's store again, as the program does when it starts. */
static size_t
test_open(void)
{
	size_t count;
	int error;

	cal_store_close();
	error = cal_store_open(test_root);
	CHECK(error == 0);
	(void)cal_items(&count);
	return count;
}

/* Finds the item of a title, or -1. */
static long
test_find(
	const char *title)
{
	const struct cal_item *items;
	size_t count;
	size_t index;

	items = cal_items(&count);
	for (index = 0; index < count; index++) {
		if (strcmp(items[index].title, title) == 0)
			return (long)index;
	}

	return -1;
}

/*
 * Saves an item under a title, a calendar and times (minutes of the day; -1
 * keeps its own), as the editor does: its words as they are kept, an end
 * before the start is the start.  Returns the store's answer.
 */
static int
test_change(
	long index,
	const char *title,
	unsigned list,
	int start,
	int end)
{
	const struct cal_item *items;
	struct cal_item item;
	size_t count;
	long kept;

	items = cal_items(&count);
	if (index < 0 || (size_t)index >= count)
		return -1;
	item = items[index];
	item.list = list;
	(void)snprintf(item.title, sizeof(item.title), "%s", title);
	if (start >= 0)
		item.start = start;
	if (end >= 0)
		item.end = end;
	if (!item.all_day && item.end < item.start)
		item.end = item.start;
	return cal_store_save_event(index, &item, &kept);
}

/* Saves an item under a new title and calendar; returns the store's answer. */
static int
test_save(
	long index,
	const char *title,
	unsigned list)
{
	return test_change(index, title, list, -1, -1);
}

/* An event's file as another program writes it. */
#define EVENT(uid, title) \
	"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:" uid "\r\nDTSTART:20270108T140000\r\n" \
	"DTEND:20270108T150000\r\nSUMMARY:" title "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"

/* An alarm's lines do not become the event's. */
static void
test_alarm(void)
{
	const struct cal_item *items;
	size_t count;

	test_begin("alarm");
	test_put("Work/real-uid.ics",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:real-uid\r\nDTSTART:20270108T140000\r\nSUMMARY:Lunch\r\n"
		"DESCRIPTION:real details\r\nBEGIN:VALARM\r\nUID:alarm-uid\r\nDESCRIPTION:Reminder\r\nSUMMARY:Alarm title\r\n"
		"DTSTART:19990101T000000\r\nBEGIN:X-INNER\r\nSUMMARY:Inner\r\nEND:X-INNER\r\nUID:alarm-uid-2\r\nEND:VALARM\r\n"
		"DTEND:20270108T153000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	CHECK(test_open() == 1U);
	items = cal_items(&count);
	if (count == 0U)
		return;
	CHECK(strcmp(items[0].uid, "real-uid") == 0);
	CHECK(strcmp(items[0].title, "Lunch") == 0);
	CHECK(items[0].text != NULL && strcmp(items[0].text, "real details") == 0);
	CHECK(items[0].date.year == 2027 && items[0].start == 14 * 60);
	CHECK(items[0].end == 15 * 60 + 30);
	CHECK(test_save(0, "Lunch moved", CAL_WORK) == 0);
	CHECK(test_open() == 1U);
	CHECK(test_find("Lunch moved") == 0);
}

/* A file not named after the UID is written over and removed itself. */
static void
test_named(void)
{
	test_begin("named");
	test_put("Work/invite.ics", EVENT("abc@example", "Invite"));
	CHECK(test_open() == 1U);
	CHECK(test_save(0, "Changed", CAL_WORK) == 0);
	CHECK(!test_there("Work/abc@example.ics"));
	CHECK(test_open() == 1U);
	CHECK(test_find("Changed") == 0);

	/* Saved twice in one run: still one file. */
	CHECK(test_save(0, "Again", CAL_WORK) == 0);
	CHECK(test_save(0, "Once more", CAL_WORK) == 0);
	CHECK(test_open() == 1U);

	/* Deleted: it does not come back. */
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/invite.ics"));
	CHECK(test_open() == 0U);
}

/* Events without a UID stay apart. */
static void
test_no_uid(void)
{
	test_begin("no-uid");
	test_put("Work/a.ics", "BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:First\r\nEND:VEVENT\r\n");
	test_put("Work/b.ics", "BEGIN:VEVENT\r\nDTSTART:20270109\r\nSUMMARY:Second\r\nEND:VEVENT\r\n");
	CHECK(test_open() == 2U);
	CHECK(test_save(test_find("First"), "First changed", CAL_WORK) == 0);
	CHECK(test_save(test_find("Second"), "Second changed", CAL_WORK) == 0);
	CHECK(test_open() == 2U);
	CHECK(test_find("First changed") >= 0);
	CHECK(test_find("Second changed") >= 0);
}

/* A move to another calendar keeps the name, unless a file of that name is there. */
static void
test_move(void)
{
	test_begin("move");
	test_put("Work/invite.ics", EVENT("work-uid", "Of work"));
	test_put("Work/free.ics", EVENT("free-uid", "Free name"));
	test_put("Personal/invite.ics", EVENT("home-uid", "Of home"));
	CHECK(test_open() == 3U);
	CHECK(test_save(test_find("Free name"), "Free moved", CAL_PERSONAL) == 0);
	CHECK(test_there("Personal/free.ics"));
	CHECK(!test_there("Work/free.ics"));
	CHECK(test_save(test_find("Of work"), "Work moved", CAL_PERSONAL) == 0);
	CHECK(test_holds("Personal/invite.ics", EVENT("home-uid", "Of home")));
	CHECK(!test_there("Work/invite.ics"));
	CHECK(test_open() == 3U);
	CHECK(test_find("Of home") >= 0);
	CHECK(test_find("Work moved") >= 0);
	CHECK(test_find("Free moved") >= 0);

	/* The moved one is removed by its new name; the other stays. */
	CHECK(cal_store_delete(test_find("Work moved")) == 0);
	CHECK(test_open() == 2U);
	CHECK(test_find("Of home") >= 0);
}

/* Reads a file under the case's root without its DTSTAMP and LAST-MODIFIED lines (the time it was written). */
static const char *
test_read(
	const char *name)
{
	static char read_back[TEST_FILE_MAX];
	char *stamp;
	char *after;
	size_t length;
	FILE *file;

	read_back[0] = '\0';
	file = fopen(test_path(name), "r");
	if (file == NULL)
		return read_back;
	length = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	(void)fclose(file);
	read_back[length] = '\0';
	for (;;) {
		stamp = strstr(read_back, "DTSTAMP:");
		if (stamp == NULL)
			stamp = strstr(read_back, "LAST-MODIFIED:");
		if (stamp == NULL)
			break;
		after = strchr(stamp, '\n');
		if (after == NULL)
			break;
		memmove(stamp, after + 1, strlen(after + 1) + 1U);
	}

	return read_back;
}

/* Reports whether a file holds exactly a text, its DTSTAMP lines apart; prints it when not. */
static int
test_became(
	const char *name,
	const char *text)
{
	const char *read_back;

	read_back = test_read(name);
	if (strcmp(read_back, text) == 0)
		return 1;
	printf("--- %s holds:\n%s--- instead of:\n%s---\n", name, read_back, text);
	return 0;
}

/* A calendar of one file around its components. */
#define CALENDAR(body) "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n" body "END:VCALENDAR\r\n"

/* A time zone as other programs put it in a file. */
#define ZONE "BEGIN:VTIMEZONE\r\nTZID:Asia/Tokyo\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\n" \
	"TZOFFSETFROM:+0900\r\nTZOFFSETTO:+0900\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"

/* The lines of an event the store does not hold, before its alarm, and the alarm. */
#define OTHERS_BEFORE "DESCRIPTION:A long line that another program folded in two so that it\r\n  stays short\r\n" \
	"LOCATION:Room 1\r\nATTENDEE;CN=\"A: B\":mailto:a@example.org\r\nX-EXTRA:1\r\n"
#define OTHERS OTHERS_BEFORE "SEQUENCE:3\r\n"

/* A changed time raises the revision number. */
#define OTHERS_MOVED OTHERS_BEFORE "SEQUENCE:4\r\n"
#define ALARM "BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:Reminder\r\nSUMMARY:Alarm\r\nTRIGGER:-PT10M\r\nEND:VALARM\r\n"

/* A change keeps every line the store does not hold, and the lines of values not changed. */
static void
test_kept_lines(void)
{
	test_begin("kept");
	test_put("Work/invite.ics", CALENDAR(ZONE
		"BEGIN:VEVENT\r\nUID:kept\r\nDTSTAMP:20000101T000000Z\r\nDTSTART;TZID=Asia/Tokyo:20270108T140000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270108T150000\r\nSUMMARY;LANGUAGE=ja:Old\r\nCATEGORIES:Work,Project\r\n" OTHERS ALARM "END:VEVENT\r\n"));
	CHECK(test_open() == 1U);

	/* The title changed: only the SUMMARY's value is written anew, where it stands. */
	CHECK(test_save(0, "New", CAL_WORK) == 0);
	CHECK(test_became("Work/invite.ics", CALENDAR(ZONE
		"BEGIN:VEVENT\r\nUID:kept\r\nDTSTART;TZID=Asia/Tokyo:20270108T140000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270108T150000\r\nSUMMARY;LANGUAGE=ja:New\r\nCATEGORIES:Work,Project\r\n" OTHERS ALARM "END:VEVENT\r\n")));
	CHECK(strstr(test_read("Work/invite.ics"), "20000101") == NULL);

	/* The times changed: the zone's name stays with them, the rest stays. */
	CHECK(test_change(0, "New", CAL_WORK, 16 * 60, 17 * 60 + 30) == 0);
	CHECK(test_became("Work/invite.ics", CALENDAR(ZONE
		"BEGIN:VEVENT\r\nUID:kept\r\nDTSTART;TZID=Asia/Tokyo:20270108T160000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270108T173000\r\nSUMMARY;LANGUAGE=ja:New\r\nCATEGORIES:Work,Project\r\n" OTHERS_MOVED ALARM "END:VEVENT\r\n")));

	/* Moved: the category is the new calendar, the file goes with everything in it. */
	CHECK(test_save(0, "New", CAL_FAMILY) == 0);
	CHECK(!test_there("Work/invite.ics"));
	CHECK(test_became("Family/invite.ics", CALENDAR(ZONE
		"BEGIN:VEVENT\r\nUID:kept\r\nDTSTART;TZID=Asia/Tokyo:20270108T160000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270108T173000\r\nSUMMARY;LANGUAGE=ja:New\r\nCATEGORIES:Family\r\n" OTHERS_MOVED ALARM "END:VEVENT\r\n")));
	CHECK(test_open() == 1U);
}

/* A time in UTC is written back in UTC (the test's zone is nine hours east). */
static void
test_utc(void)
{
	const struct cal_item *items;
	size_t count;

	test_begin("utc");
	test_put("Work/utc.ics", "BEGIN:VEVENT\r\nUID:utc\r\nDTSTART:20270108T050000Z\r\nDTEND:20270108T060000Z\r\nSUMMARY:U\r\nEND:VEVENT\r\n");
	CHECK(test_open() == 1U);
	items = cal_items(&count);
	CHECK(count == 1U && items[0].start == 14 * 60);
	CHECK(test_change(0, "U", CAL_WORK, 16 * 60, 17 * 60) == 0);
	CHECK(test_became("Work/utc.ics", "BEGIN:VEVENT\r\nUID:utc\r\nDTSTART:20270108T070000Z\r\nDTEND:20270108T080000Z\r\nSUMMARY:U\r\nEND:VEVENT\r\n"));
	CHECK(test_open() == 1U);
	items = cal_items(&count);
	CHECK(count == 1U && items[0].start == 16 * 60 && items[0].end == 17 * 60);
}

/* A file whose times cannot be changed: the title and the calendar can, the times cannot. */
static void
test_times_refused(
	const char *name,
	const char *lines)
{
	static char text[4096];

	test_begin(name);
	(void)snprintf(text, sizeof(text), "BEGIN:VEVENT\r\nUID:r\r\n%sSUMMARY:R\r\nEND:VEVENT\r\n", lines);
	test_put("Work/r.ics", text);
	CHECK(test_open() == 1U);
	CHECK(test_change(0, "R", CAL_WORK, 16 * 60, 17 * 60) > 0);
	CHECK(test_holds("Work/r.ics", text));
	CHECK(test_save(0, "Renamed", CAL_WORK) == 0);
	CHECK(strstr(test_read("Work/r.ics"), lines) != NULL);
	CHECK(test_save(0, "Renamed", CAL_STUDY) == 0);
	CHECK(strstr(test_read("Study/r.ics"), lines) != NULL);
	CHECK(test_open() == 1U);
}

/* A repeating event, and one whose end is not on its day. */
static void
test_refused_times(void)
{
	test_times_refused("rrule", "DTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRRULE:FREQ=WEEKLY\r\n");
	test_times_refused("rdate", "DTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRDATE:20270120T140000\r\n");
	test_times_refused("exdate", "DTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nEXDATE:20270115T140000\r\n");
	test_times_refused("recurrence-id", "DTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRECURRENCE-ID:20270108T100000\r\n");
	test_times_refused("duration", "DTSTART:20270108T140000\r\nDURATION:PT2H\r\n");
	test_times_refused("days", "DTSTART:20270108T140000\r\nDTEND:20270110T100000\r\n");
}

/* A file that became another event's after it was read is not touched. */
static void
test_identity(void)
{
	static const char other[] = EVENT("other-uid", "Other");
	static const char later[] = "BEGIN:VEVENT\r\nDTSTART:20270109\r\nSUMMARY:Later\r\nEND:VEVENT\r\n";

	test_begin("identity");
	test_put("Work/a.ics", EVENT("mine", "Mine"));
	CHECK(test_open() == 1U);
	test_put("Work/a.ics", other);
	CHECK(test_save(0, "Changed", CAL_WORK) > 0);
	CHECK(test_save(0, "Changed", CAL_STUDY) > 0);
	CHECK(cal_store_delete(0) > 0);
	CHECK(test_holds("Work/a.ics", other));
	CHECK(!test_there("Study/a.ics"));

	/* Without a UID: the day it is on. */
	test_begin("identity-no-uid");
	test_put("Work/a.ics", "BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:First\r\nEND:VEVENT\r\n");
	CHECK(test_open() == 1U);
	test_put("Work/a.ics", later);
	CHECK(test_save(0, "Changed", CAL_WORK) > 0);
	CHECK(cal_store_delete(0) > 0);
	CHECK(test_holds("Work/a.ics", later));
}

/* Deleting takes the event and its changed days out of its file, and nothing else. */
static void
test_delete(void)
{
	static char text[8192];
	static char expected[8192];
	char prefix[121];

#define SERIES "BEGIN:VEVENT\r\nUID:series\r\nDTSTART:20270108T100000\r\nRRULE:FREQ=WEEKLY\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\n"
#define CHANGED "BEGIN:VEVENT\r\nUID:series\r\nRECURRENCE-ID:20270115T100000\r\nDTSTART:20270115T110000\r\nSUMMARY:Later\r\nEND:VEVENT\r\n"
#define APART "BEGIN:VEVENT\r\nUID:apart\r\nDTSTART:20270120\r\nSUMMARY:Apart\r\nEND:VEVENT\r\n"
	test_begin("delete-series");
	test_put("Work/s.ics", CALENDAR(ZONE SERIES APART CHANGED));
	CHECK(test_open() == 2U);
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_became("Work/s.ics", CALENDAR(ZONE APART)));
	CHECK(test_open() == 1U);
	CHECK(test_find("Apart") == 0);

	/* Only the time zone left: the file goes. */
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/s.ics"));
	CHECK(test_open() == 0U);

	/* Without a UID only the one read goes. */
	test_begin("delete-no-uid");
	test_put("Work/n.ics", CALENDAR("BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:Two\r\nEND:VEVENT\r\n"));
	CHECK(test_open() == 2U);
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_became("Work/n.ics", CALENDAR("BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:Two\r\nEND:VEVENT\r\n")));

	/* UIDs that differ only far in are two events. */
	test_begin("delete-long-uid");
	memset(prefix, 'u', sizeof(prefix) - 1U);
	prefix[sizeof(prefix) - 1U] = '\0';
	(void)snprintf(text, sizeof(text), "BEGIN:VEVENT\r\nUID:%s-1\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:%s-2\r\nDTSTART:20270109\r\nSUMMARY:Two\r\nEND:VEVENT\r\n", prefix, prefix);
	(void)snprintf(expected, sizeof(expected), "BEGIN:VEVENT\r\nUID:%s-2\r\nDTSTART:20270109\r\nSUMMARY:Two\r\nEND:VEVENT\r\n", prefix);
	test_put("Work/l.ics", text);
	CHECK(test_open() == 2U);
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_became("Work/l.ics", expected));
}

/* Added lines end as the file's do, and a file that would grow past what is read is left. */
static void
test_line_ends(void)
{
	static char long_text[TEST_FILE_MAX];
	char title[128];
	size_t at;

	test_begin("line-ends");
	test_put("Work/lf.ics", "BEGIN:VEVENT\nUID:lf\nDTSTART:20270108T140000\nDTEND:20270108T150000\nSUMMARY:L\nLOCATION:a\n b\nEND:VEVENT\n");
	CHECK(test_open() == 1U);
	CHECK(test_change(0, "Changed", CAL_WORK, 16 * 60, 17 * 60) == 0);
	CHECK(test_became("Work/lf.ics", "BEGIN:VEVENT\nUID:lf\nDTSTART:20270108T160000\nDTEND:20270108T170000\nSUMMARY:Changed\nLOCATION:a\n b\nEND:VEVENT\n"));

	/* A title longer than a line is folded with the file's line ends too. */
	memset(title, 't', sizeof(title) - 1U);
	title[sizeof(title) - 1U] = '\0';
	CHECK(test_save(0, title, CAL_WORK) == 0);
	CHECK(strchr(test_read("Work/lf.ics"), '\r') == NULL);
	CHECK(test_open() == 1U);
	CHECK(test_find(title) == 0);

	test_begin("grown");
	at = (size_t)snprintf(long_text, sizeof(long_text), "BEGIN:VEVENT\r\nUID:big\r\nDTSTART:20270108\r\nSUMMARY:B\r\n");
	while (at < 65450U)
		at += (size_t)snprintf(long_text + at, sizeof(long_text) - at, "X-A:0123456789012345678901234567890123456789\r\n");
	(void)snprintf(long_text + at, sizeof(long_text) - at, "END:VEVENT\r\n");
	test_put("Work/big.ics", long_text);
	CHECK(test_open() == 1U);
	CHECK(test_save(0, title, CAL_WORK) == 0);
	CHECK(test_open() == 1U);
	CHECK(test_find(title) == 0);
}

/* A rewrite that fails leaves a file of several events as it was. */
static void
test_failed_rewrite(void)
{
	static const char text[] = CALENDAR("BEGIN:VEVENT\r\nUID:a\r\nDTSTART:20270108\r\nSUMMARY:A\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:b\r\nDTSTART:20270109\r\nSUMMARY:B\r\nEND:VEVENT\r\n");
	struct rlimit limit;
	struct rlimit small;

	test_begin("failed-rewrite");
	test_put("Work/two.ics", text);
	CHECK(test_open() == 2U);
	CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
	small = limit;
	small.rlim_cur = 20;
	(void)signal(SIGXFSZ, SIG_IGN);
	CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
	CHECK(cal_store_delete(0) > 0);
	CHECK(test_save(0, "Changed", CAL_WORK) > 0);
	CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
	CHECK(test_holds("Work/two.ics", text));
	CHECK(test_find("A") == 0);
}

/* A file the store would cut is left as it is: neither written over nor removed. */
static void
test_left(
	const char *name,
	const char *file,
	const char *text)
{
	test_begin(name);
	test_put(file, text);
	CHECK(test_open() == 1U);
	CHECK(test_save(0, "Changed", CAL_WORK) > 0);
	CHECK(test_holds(file, text));
	CHECK(test_save(0, "Changed", CAL_PERSONAL) > 0);
	CHECK(test_holds(file, text));
	CHECK(cal_store_delete(0) > 0);
	CHECK(test_holds(file, text));
	CHECK(test_open() == 1U);
}

/* Several components in one file, and files not read whole. */
static void
test_several(void)
{
	static char long_text[TEST_FILE_MAX];
	size_t at;

#define FIRST_EVENT "BEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
#define SECOND_EVENT "BEGIN:VEVENT\r\nUID:two\r\nDTSTART:20270109\r\nSUMMARY:Two\r\nX-B:2\r\nEND:VEVENT\r\n"
#define TO_DO "BEGIN:VTODO\r\nUID:todo\r\nSUMMARY:Buy\r\nEND:VTODO\r\n"
	test_begin("two-events");
	test_put("Work/calendar.ics", CALENDAR(TO_DO FIRST_EVENT SECOND_EVENT));
	CHECK(test_open() == 2U);

	/* Moving the file would move the others too: refused. */
	CHECK(test_save(0, "One", CAL_PERSONAL) > 0);
	CHECK(test_holds("Work/calendar.ics", CALENDAR(TO_DO FIRST_EVENT SECOND_EVENT)));

	/* Changed: the others stay as they are. */
	CHECK(test_save(0, "Changed", CAL_WORK) == 0);
	CHECK(test_became("Work/calendar.ics", CALENDAR(TO_DO
		"BEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:Changed\r\nEND:VEVENT\r\n" SECOND_EVENT)));

	/* Deleted: the others stay, and the next is the file's event. */
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_became("Work/calendar.ics", CALENDAR(TO_DO SECOND_EVENT)));
	CHECK(test_open() == 1U);
	CHECK(test_find("Two") == 0);

	/* An alarm never closed: where the event ends is not known. */
	test_left("open-alarm", "Work/broken.ics",
		"BEGIN:VEVENT\r\nUID:broken\r\nDTSTART:20270108\r\nBEGIN:VALARM\r\nSUMMARY:Hidden\r\nEND:VEVENT\r\n");

	/* The event read is whole, but what follows it is not: a later one not closed, or the calendar cut. */
	test_left("open-later", "Work/later.ics", CALENDAR(FIRST_EVENT "BEGIN:VEVENT\r\nUID:two\r\n"));
	test_left("cut-calendar", "Work/cut.ics", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n" FIRST_EVENT);

	/* A file longer than the store reads. */
	at = (size_t)snprintf(long_text, sizeof(long_text), "BEGIN:VEVENT\r\nUID:long\r\nDTSTART:20270108\r\nSUMMARY:Long\r\n");
	while (at < 70000U)
		at += (size_t)snprintf(long_text + at, sizeof(long_text) - at, "ATTACH:0123456789012345678901234567890123456789\r\n");
	(void)snprintf(long_text + at, sizeof(long_text) - at, "END:VEVENT\r\n");
	test_begin("long");
	test_put("Work/long.ics", long_text);
	CHECK(test_open() == 1U);
	CHECK(test_save(0, "Changed", CAL_WORK) == 0);
	CHECK(test_open() == 1U);
	CHECK(test_find("Changed") == 0);
	CHECK(strstr(test_read("Work/long.ics"), "END:VEVENT\r\n") != NULL);
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/long.ics"));
}

/* A write that fails leaves the file that was there. */
static void
test_failed_write(void)
{
	struct rlimit limit;
	struct rlimit small;
	struct cal_item item;
	long kept;
	size_t count;

	test_begin("failed");
	test_put("Work/invite.ics", EVENT("abc", "Kept"));
	CHECK(test_open() == 1U);

	/* The new file cannot be written to its end. */
	CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
	small = limit;
	small.rlim_cur = 20;
	(void)signal(SIGXFSZ, SIG_IGN);
	CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
	CHECK(test_save(0, "Changed", CAL_WORK) > 0);
	CHECK(test_save(0, "Changed", CAL_PERSONAL) > 0);
	CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
	CHECK(test_holds("Work/invite.ics", EVENT("abc", "Kept")));
	CHECK(!test_there("Personal/invite.ics"));
	(void)cal_items(&count);
	CHECK(count == 1U && test_find("Kept") == 0);

	/* The folder cannot be written (a user who is not root). */
	if (geteuid() != 0) {
		CHECK(chmod(test_path("Work"), 0500) == 0);
		CHECK(test_save(0, "Changed", CAL_WORK) > 0);
		CHECK(cal_store_delete(0) > 0);
		CHECK(chmod(test_path("Work"), 0700) == 0);
		CHECK(test_holds("Work/invite.ics", EVENT("abc", "Kept")));

		/* The folder moved to cannot be written. */
		CHECK(chmod(test_path("Personal"), 0500) == 0);
		CHECK(test_save(0, "Changed", CAL_PERSONAL) > 0);
		CHECK(chmod(test_path("Personal"), 0700) == 0);
		CHECK(test_holds("Work/invite.ics", EVENT("abc", "Kept")));
		CHECK(test_open() == 1U);
	}

	/* A new event is written to its own file and kept there. */
	memset(&item, 0, sizeof(item));
	item.date.year = 2027;
	item.date.month = 1;
	item.date.day = 8;
	item.all_day = 1;
	(void)snprintf(item.title, sizeof(item.title), "%s", "New one");
	CHECK(cal_store_save_event(-1, &item, &kept) == 0);
	CHECK(test_save(kept, "New one changed", CAL_WORK) == 0);
	CHECK(test_save(kept, "New one moved", CAL_FAMILY) == 0);
	CHECK(test_open() == 2U);
	CHECK(test_find("New one moved") >= 0);
	CHECK(cal_store_delete(test_find("New one moved")) == 0);
	CHECK(test_open() == 1U);
}

/* A memo kept on a day is written and removed. */
static void
test_memo(void)
{
	struct cal_date date;

	test_begin("memo");
	CHECK(test_open() == 0U);
	date.year = 2027;
	date.month = 1;
	date.day = 8;
	CHECK(cal_store_add_memo(&date, "A memo\nof two lines") == 0);
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_open() == 0U);
	CHECK(cal_store_add_memo(&date, "Another") == 0);
	CHECK(test_open() == 1U);
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_open() == 0U);

	/* A memo of another program: its words stay with a new title. */
	test_put("Memos/other.ics", "BEGIN:VJOURNAL\r\nUID:m\r\nDTSTART;VALUE=DATE:20270108\r\nSUMMARY:M\r\n"
		"DESCRIPTION:Words\r\nCATEGORIES:x\r\nEND:VJOURNAL\r\n");
	CHECK(test_open() == 1U);
	CHECK(test_save(0, "Renamed", CAL_WORK) == 0);
	CHECK(test_became("Memos/other.ics", "BEGIN:VJOURNAL\r\nUID:m\r\nDTSTART;VALUE=DATE:20270108\r\n"
		"SUMMARY:Renamed\r\nDESCRIPTION:Words\r\nCATEGORIES:x\r\nEND:VJOURNAL\r\n"));
}

/* Short, non-digit and out-of-range dates and times are rejected without losing user data. */
static void
test_time_validation(void)
{
	static const char *const bad_starts[] = {
		"1-1-1",
		"1 2 3",
		"2026",
		"2026010a",
		"20260101X",
		"20260101T1",
		"20260101T12ab",
		"20260101T12000",
		"20260101T120000X",
		"20260101T120000ZZ",
		"00000101",
		"-0010101",
		"20260001",
		"20261301",
		"20260100",
		"20260132",
		"20260229",
		"20260230",
		"20260431",
		"20260101T240000",
		"20260101T126000",
		"20260101T120061"
	};
	static const char *const bad_ends[] = {
		"1-1-1",
		"20270008T150000",
		"20270108T250000",
		"20270108T156000",
		"20270229T150000"
	};
	static char text[TEST_FILE_MAX];
	static char padded[65536];
	const struct cal_item *items;
	struct cal_date bad_date;
	size_t count;
	size_t index;
	size_t pad;
	long found;
	int weekday;

	/* Short DTSTART right at the end of the file buffer must not read past the buffer. */
	test_begin("short-eof");
	pad = (size_t)snprintf(padded, sizeof(padded), "BEGIN:VEVENT\r\nUID:short\r\nSUMMARY:S\r\nX-P:");
	while (pad + 17U < 65535U) {
		padded[pad] = 'a';
		pad++;
	}
	(void)snprintf(padded + pad, sizeof(padded) - pad, "\r\nDTSTART:1-1-1");
	test_put("Work/short.ics", padded);
	CHECK(test_open() == 0U);
	CHECK(test_holds("Work/short.ics", padded));

	/* Each invalid DTSTART is ignored and its file stays untouched. */
	for (index = 0; index < sizeof(bad_starts) / sizeof(bad_starts[0]); index++) {
		char case_name[32];

		(void)snprintf(case_name, sizeof(case_name), "bad-start-%zu", index);
		test_begin(case_name);
		(void)snprintf(text, sizeof(text),
			"BEGIN:VEVENT\r\nUID:bad\r\nDTSTART:%s\r\nSUMMARY:Bad\r\nEND:VEVENT\r\n",
			bad_starts[index]);
		test_put("Work/bad.ics", text);
		CHECK(test_open() == 0U);
		items = cal_items(&count);
		if (count > 0U) {
			weekday = cal_weekday(&items[0].date);
			CHECK(weekday >= 0 && weekday <= 6);
		}
		CHECK(test_holds("Work/bad.ics", text));
	}

	/* Valid boundary dates and times still read with the expected values. */
	test_begin("valid-bounds");
	test_put("Work/leap.ics", "BEGIN:VEVENT\r\nUID:leap\r\nDTSTART:20280229\r\nSUMMARY:Leap\r\nEND:VEVENT\r\n");
	test_put("Work/dayend.ics",
		"BEGIN:VEVENT\r\nUID:dayend\r\nDTSTART:20270108T000000\r\nDTEND:20270108T235959\r\nSUMMARY:DayEnd\r\nEND:VEVENT\r\n");
	test_put("Work/hm.ics",
		"BEGIN:VEVENT\r\nUID:hm\r\nDTSTART:20270108T0915\r\nDTEND:20270108T1045\r\nSUMMARY:HM\r\nEND:VEVENT\r\n");
	test_put("Work/leapsec.ics",
		"BEGIN:VEVENT\r\nUID:leapsec\r\nDTSTART:20270108T050060Z\r\nSUMMARY:LeapSec\r\nEND:VEVENT\r\n");
	test_put("Work/year1.ics", "BEGIN:VEVENT\r\nUID:year1\r\nDTSTART:00010101\r\nSUMMARY:Year1\r\nEND:VEVENT\r\n");
	CHECK(test_open() == 5U);
	items = cal_items(&count);
	for (index = 0; index < count; index++) {
		weekday = cal_weekday(&items[index].date);
		CHECK(weekday >= 0 && weekday <= 6);
	}
	found = test_find("Leap");
	CHECK(found >= 0 && items[found].date.year == 2028 && items[found].date.month == 2 && items[found].date.day == 29 && items[found].all_day == 1);
	if (found >= 0)
		CHECK(cal_weekday(&items[found].date) == 2);
	found = test_find("DayEnd");
	CHECK(found >= 0 && items[found].all_day == 0 && items[found].start == 0 && items[found].end == 23 * 60 + 59);
	found = test_find("HM");
	CHECK(found >= 0 && items[found].all_day == 0 && items[found].start == 9 * 60 + 15 && items[found].end == 10 * 60 + 45);
	found = test_find("LeapSec");
	CHECK(found >= 0 && items[found].all_day == 0 && items[found].start == 14 * 60);
	found = test_find("Year1");
	CHECK(found >= 0 && items[found].date.year == 1 && items[found].date.month == 1 && items[found].date.day == 1);
	if (found >= 0)
		CHECK(cal_weekday(&items[found].date) == 1);

	/* Invalid DTEND: event loads without bad end time, time edits are refused, title edits keep DTEND. */
	for (index = 0; index < sizeof(bad_ends) / sizeof(bad_ends[0]); index++) {
		char case_name[32];
		char line[64];

		(void)snprintf(case_name, sizeof(case_name), "bad-end-%zu", index);
		(void)snprintf(line, sizeof(line), "DTEND:%s\r\n", bad_ends[index]);
		test_begin(case_name);
		(void)snprintf(text, sizeof(text),
			"BEGIN:VEVENT\r\nUID:be\r\nDTSTART:20270108T140000\r\n%sSUMMARY:BE\r\nEND:VEVENT\r\n",
			line);
		test_put("Work/be.ics", text);
		CHECK(test_open() == 1U);
		items = cal_items(&count);
		CHECK(count == 1U && items[0].start == 14 * 60 && items[0].end == 0);
		CHECK(test_change(0, "BE", CAL_WORK, 16 * 60, 17 * 60) > 0);
		CHECK(test_holds("Work/be.ics", text));
		CHECK(test_save(0, "Renamed", CAL_WORK) == 0);
		CHECK(strstr(test_read("Work/be.ics"), line) != NULL);
	}

	/* Unreadable sibling events in the same file are kept across save and delete. */
#define GOOD_EVT "BEGIN:VEVENT\r\nUID:good\r\nDTSTART:20270108T140000\r\nSUMMARY:Good\r\nEND:VEVENT\r\n"
#define BAD_EVT_1 "BEGIN:VEVENT\r\nUID:bad1\r\nDTSTART:1-1-1\r\nSUMMARY:Bad1\r\nEND:VEVENT\r\n"
#define BAD_EVT_2 "BEGIN:VEVENT\r\nUID:bad2\r\nDTSTART:20261301\r\nSUMMARY:Bad2\r\nEND:VEVENT\r\n"
	test_begin("keep-unreadable");
	test_put("Work/mixed.ics", CALENDAR(GOOD_EVT BAD_EVT_1 BAD_EVT_2));
	CHECK(test_open() == 1U);
	CHECK(test_find("Good") == 0);
	CHECK(test_save(0, "Good", CAL_PERSONAL) > 0);
	CHECK(test_holds("Work/mixed.ics", CALENDAR(GOOD_EVT BAD_EVT_1 BAD_EVT_2)));
	CHECK(!test_there("Personal/mixed.ics"));
	CHECK(test_save(0, "Good edited", CAL_WORK) == 0);
	CHECK(test_became("Work/mixed.ics", CALENDAR(
		"BEGIN:VEVENT\r\nUID:good\r\nDTSTART:20270108T140000\r\nSUMMARY:Good edited\r\nEND:VEVENT\r\n"
		BAD_EVT_1 BAD_EVT_2)));
	CHECK(cal_store_delete(0) == 0);
	CHECK(test_there("Work/mixed.ics"));
	CHECK(test_became("Work/mixed.ics", CALENDAR(BAD_EVT_1 BAD_EVT_2)));
	CHECK(test_open() == 0U);
	CHECK(test_became("Work/mixed.ics", CALENDAR(BAD_EVT_1 BAD_EVT_2)));

	/* Direct cal_weekday guard on invalid months or NULL. */
	bad_date.year = 2026;
	bad_date.month = 0;
	bad_date.day = 1;
	weekday = cal_weekday(&bad_date);
	CHECK(weekday >= 0 && weekday <= 6);
	bad_date.month = 13;
	weekday = cal_weekday(&bad_date);
	CHECK(weekday >= 0 && weekday <= 6);
	bad_date.year = 0;
	bad_date.month = 1;
	weekday = cal_weekday(&bad_date);
	CHECK(weekday >= 0 && weekday <= 6);
	weekday = cal_weekday(NULL);
	CHECK(weekday >= 0 && weekday <= 6);
}

/*
 * A file the old store wrote is read, changed and removed, and the file as it
 * was before the first change is kept.
 */
static void
test_original(void)
{
	static const char old[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Keiland//Calendar//EN\r\nBEGIN:VEVENT\r\nUID:1700000000-1-42@keiland\r\n"
		"DTSTAMP:20261001T000000Z\r\nDTSTART:20270108T090000\r\nDTEND:20270108T100000\r\nSUMMARY:Old one\r\n"
		"DESCRIPTION:Bring the map\r\nCATEGORIES:Work\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	const struct cal_item *items;
	size_t count;

	test_begin("original");
	test_put("Work/old.ics", old);
	CHECK(test_open() == 1U);
	items = cal_items(&count);
	CHECK(count == 1U && strcmp(items[0].title, "Old one") == 0 && items[0].start == 9 * 60 && items[0].end == 10 * 60);
	CHECK(count == 1U && items[0].text != NULL && strcmp(items[0].text, "Bring the map") == 0);
	CHECK(test_holds("Work/old.ics", old));
	CHECK(!test_there(".original/Work/old.ics"));
	CHECK(test_save(0, "First change", CAL_WORK) == 0);
	CHECK(test_holds(".original/Work/old.ics", old));
	CHECK(test_save(0, "Second change", CAL_WORK) == 0);
	CHECK(test_holds(".original/Work/old.ics", old));
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/old.ics"));
	CHECK(test_holds(".original/Work/old.ics", old));

	/* What was deleted is there too, as it was last. */
	CHECK(strstr(test_read(".original/Work/old.ics.removed"), "SUMMARY:Second change") != NULL);
	CHECK(test_open() == 0U);
}

/* Makes a folder of the case's root. */
static void
test_folder_make(
	const char *name)
{
	CHECK(mkdir(test_path(name), 0700) == 0);
}

/* Renames a folder of the case's root (test_path's room is one). */
static void
test_folder_rename(
	const char *from,
	const char *to)
{
	char source[2048];

	(void)snprintf(source, sizeof(source), "%s", test_path(from));
	CHECK(rename(source, test_path(to)) == 0);
}

/* Finds the number of a calendar shown, or CAL_LOCAL_MAX. */
static unsigned
test_number(
	const char *name)
{
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	size_t at;

	count = cal_lists_sorted(lists);
	for (at = 0; at < count; at++) {
		if (strcmp(cal_list_name(lists[at]), name) == 0)
			return lists[at];
	}

	return CAL_LOCAL_MAX;
}

/* Reads the case's root again into the open store, as the model does. */
static void
test_reload(void)
{
	struct cal_data *data;

	data = cal_store_read(test_root);
	CHECK(data != NULL);
	if (data != NULL)
		CHECK(cal_store_adopt(data) == 0);
}

/* Calendars made, renamed and removed here; the four are kept. */
static void
test_calendars(void)
{
	static const char event[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:made-1\r\nSUMMARY:Ferry\r\n"
		"DTSTART:20270108T090000\r\nDTEND:20270108T100000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	const struct cal_item *items;
	struct stat found;
	size_t count;
	size_t left;
	unsigned list;
	unsigned other;
	unsigned now;
	uint64_t revision;
	long index;

	test_begin("calendars");
	CHECK(test_open() == 0U);

	/* A new one is shown at once, and the store needs no new reading. */
	revision = cal_store_revision();
	list = CAL_LOCAL_MAX;
	CHECK(cal_store_make("Trips", &list) == 0);
	CHECK(list >= CAL_LISTS && list < CAL_LOCAL_MAX);
	CHECK(stat(test_path("Trips"), &found) == 0 && S_ISDIR(found.st_mode) && (found.st_mode & 0777) == 0700);
	CHECK(strcmp(cal_list_name(list), "Trips") == 0);
	CHECK(cal_list_there(list));
	CHECK(test_number("Trips") == list);
	CHECK(cal_store_revision() != revision);
	CHECK(!cal_store_stale());

	/* A name there already, the memos' and nothing are refused. */
	CHECK(cal_store_make("trips", &other) == EEXIST);
	CHECK(cal_store_make("work", &other) == EEXIST);
	CHECK(cal_store_make("Memos", &other) == EINVAL);
	CHECK(cal_store_make("  ", &other) == EINVAL);
	CHECK(cal_store_make("a/b", &other) == 0);
	CHECK(test_there("a-b"));

	/* Renaming takes every file along. */
	test_put("Trips/one.ics", event);
	test_put("Trips/broken.ics", "nonsense\r\n");
	test_put("Trips/note.txt", "keep me\n");
	CHECK(test_open() == 1U);
	list = test_number("Trips");
	CHECK(cal_store_rename(list, "Work", &now) == EEXIST);
	CHECK(cal_store_rename(list, "A-B", &now) == EEXIST);
	CHECK(cal_store_rename(list, "Journeys", &now) == 0);
	CHECK(now != list && now >= CAL_LISTS);
	CHECK(!test_there("Trips"));
	CHECK(test_there("Journeys/one.ics") && test_there("Journeys/broken.ics") && test_there("Journeys/note.txt"));
	items = cal_items(&count);
	CHECK(count == 1U && items[0].list == now);
	CHECK(!cal_list_there(list));
	CHECK(cal_store_rename(now, "journeys", &list) == 0);
	CHECK(test_there("journeys/one.ics"));

	/* The four stay as they are. */
	CHECK(cal_store_rename(CAL_WORK, "Elsewhere", &other) == EPERM);
	CHECK(cal_store_remove(CAL_WORK, &left) == EPERM);
	CHECK(test_there("Work"));

	/* Removing takes the events read, a copy kept first, and nothing else. */
	CHECK(cal_store_remove(list, &left) == 0);
	CHECK(left == 2U);
	CHECK(!test_there("journeys/one.ics"));
	CHECK(test_holds(".original/journeys/one.ics", event));
	CHECK(test_there("journeys/broken.ics") && test_there("journeys/note.txt"));
	CHECK(test_find("Ferry") < 0);
	CHECK(cal_list_there(list));

	/* A calendar with nothing else goes with its folder. */
	CHECK(cal_store_make("Short", &other) == 0);
	test_put("Short/one.ics", event);
	CHECK(test_open() == 1U);
	other = test_number("Short");
	index = test_find("Ferry");
	CHECK(index >= 0);
	left = 9U;
	CHECK(cal_store_remove(other, &left) == 0);
	CHECK(left == 0U);
	CHECK(!test_there("Short"));
	CHECK(!cal_list_there(other));
	CHECK(test_find("Ferry") < 0);
	CHECK(!cal_store_stale());

	/* A file that cannot be removed stops it, and its event stays. */
	CHECK(cal_store_make("Locked", &other) == 0);
	test_put("Locked/one.ics", event);
	CHECK(test_open() == 1U);
	other = test_number("Locked");
	CHECK(chmod(test_path("Locked"), 0500) == 0);
	if (geteuid() != 0) {
		CHECK(cal_store_remove(other, &left) != 0);
		CHECK(test_there("Locked/one.ics"));
		CHECK(test_find("Ferry") >= 0);
	}
	CHECK(chmod(test_path("Locked"), 0700) == 0);
}

/* Copies a file under the case's root to another name, byte for byte. */
static void
test_copy(
	const char *from,
	const char *to)
{
	static char bytes[TEST_FILE_MAX];
	size_t length;
	size_t written;
	FILE *file;

	file = fopen(test_path(from), "r");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(bytes, 1U, sizeof(bytes), file);
	CHECK(fclose(file) == 0);
	file = fopen(test_path(to), "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	written = fwrite(bytes, 1U, length, file);
	CHECK(written == length);
	CHECK(fclose(file) == 0);
}

/* A removal is put back byte for byte while the file is as it was left, and not over a change made since. */
static void
test_undo(void)
{
	static const char one[] = EVENT("solo", "Ferry");
	static const char two[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:a\r\nDTSTART:20270108T140000\r\nSUMMARY:Alpha\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:b\r\nDTSTART:20270109T140000\r\nX-OWN:kept\r\nSUMMARY:Beta\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char other[] = EVENT("solo", "Changed elsewhere");
	static const char weekly[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:w\r\nDTSTART:20270108T100000\r\nRRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	const struct ce_group *group;
	struct ce_group *left;
	struct stat found;
	long index;

	test_begin("undo");
	CHECK(test_open() == 0U);
	CHECK(!cal_store_can_undo());
	CHECK(cal_store_undo() == ENOENT);

	/* The only event of a file: the file comes back with its bytes and its mode. */
	test_put("Work/one.ics", one);
	CHECK(chmod(test_path("Work/one.ics"), 0640) == 0);
	CHECK(test_open() == 1U);
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/one.ics"));
	CHECK(cal_store_can_undo());
	CHECK(cal_store_undo() == 0);
	CHECK(test_holds("Work/one.ics", one));
	CHECK(lstat(test_path("Work/one.ics"), &found) == 0 && (found.st_mode & 0777) == 0640);
	CHECK(test_find("Ferry") >= 0);
	CHECK(!cal_store_can_undo() && !cal_store_stale());

	/* One of two in a file: the file written anew is as before. */
	test_put("Work/two.ics", two);
	CHECK(test_open() == 2U + 1U);
	index = test_find("Alpha");
	CHECK(index >= 0 && cal_store_delete(index) == 0);
	CHECK(!test_holds("Work/two.ics", two));
	CHECK(cal_store_undo() == 0);
	CHECK(test_holds("Work/two.ics", two));
	CHECK(test_find("Alpha") >= 0 && test_find("Beta") >= 0);

	/* Changed by another program since: nothing is put back. */
	index = test_find("Ferry");
	CHECK(index >= 0 && cal_store_delete(index) == 0);
	test_put("Work/one.ics", other);
	CHECK(cal_store_undo() == ESTALE);
	CHECK(test_holds("Work/one.ics", other));
	CHECK(!cal_store_can_undo());

	/* Only the last removal is put back, and a forgotten one is not. */
	index = test_find("Alpha");
	CHECK(index >= 0 && cal_store_delete(index) == 0);
	index = test_find("Beta");
	CHECK(index >= 0 && cal_store_delete(index) == 0);
	cal_store_undo_forget();
	CHECK(cal_store_undo() == ENOENT);
	CHECK(!test_there("Work/two.ics"));

	/* One turn of a series written out of the file. */
	test_put("Work/w.ics", weekly);
	(void)test_open();
	index = test_find("Weekly");
	CHECK(index >= 0);
	group = cal_store_group(index);
	left = NULL;
	CHECK(group != NULL && ce_group_remove(group, CE_REACH_ONE, "20270115T100000", &left) == 0);
	CHECK(left != NULL && cal_store_delete_turns(index, left) == 0);
	ce_group_free(left);
	CHECK(!test_holds("Work/w.ics", weekly));
	CHECK(cal_store_can_undo() && cal_store_undo() == 0);
	CHECK(test_holds("Work/w.ics", weekly));
}

/* The last content of what is deleted stays with the files as they were, and nothing kept there is written over. */
static void
test_removed(void)
{
	static const char first[] = EVENT("trip", "Ferry");
	static const char second[] = EVENT("ride", "Bus");
	static const char two[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:a\r\nDTSTART:20270108T140000\r\nSUMMARY:Alpha\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:b\r\nDTSTART:20270109T140000\r\nSUMMARY:Beta\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static char last[TEST_FILE_MAX];
	const struct cal_item *items;
	unsigned list;
	size_t count;
	size_t left;
	long index;

	test_begin("removed");
	CHECK(test_open() == 0U);

	/* A calendar with a changed event: the first copy and the last content both stay. */
	CHECK(cal_store_make("Voyage", &list) == 0);
	test_put("Voyage/one.ics", first);
	CHECK(test_open() == 1U);
	list = test_number("Voyage");
	CHECK(test_save(0, "Ferry home", list) == 0);
	(void)snprintf(last, sizeof(last), "%s", test_read("Voyage/one.ics"));
	CHECK(cal_store_remove(list, &left) == 0);
	CHECK(left == 0U && !test_there("Voyage"));
	CHECK(test_holds(".original/Voyage/one.ics", first));
	CHECK(strcmp(test_read(".original/Voyage/one.ics.removed"), last) == 0);
	CHECK(test_open() == 0U);

	/* The same names again: what was kept before stays beside the new. */
	CHECK(cal_store_make("Voyage", &list) == 0);
	test_put("Voyage/one.ics", second);
	CHECK(test_open() == 1U);
	list = test_number("Voyage");
	CHECK(cal_store_remove(list, &left) == 0);
	CHECK(test_holds(".original/Voyage/one.ics", first));
	CHECK(strcmp(test_read(".original/Voyage/one.ics.removed"), last) == 0);
	CHECK(test_holds(".original/Voyage/one.ics.removed-2", second));
	CHECK(test_open() == 0U);
	CHECK(cal_store_make("Voyage", &list) == 0);
	CHECK(test_open() == 0U);

	/* A file copied back into the folder, under a name ending in .ics, shows again as it was last. */
	test_copy(".original/Voyage/one.ics.removed", "Voyage/back.ics");
	CHECK(test_open() == 1U);
	index = test_find("Ferry home");
	CHECK(index >= 0);
	CHECK(cal_store_delete(index) == 0);
	CHECK(test_open() == 0U);

	/* One event of a file of two, never changed: the file is copied first. */
	test_put("Work/two.ics", two);
	CHECK(test_open() == 2U);
	index = test_find("Alpha");
	CHECK(index >= 0 && cal_store_delete(index) == 0);
	CHECK(test_holds(".original/Work/two.ics", two));
	CHECK(!test_there(".original/Work/two.ics.removed"));
	CHECK(strstr(test_read("Work/two.ics"), "SUMMARY:Alpha") == NULL);

	/* Changed and then deleted: the content as it was last is kept as well. */
	items = cal_items(&count);
	CHECK(count == 1U && strcmp(items[0].title, "Beta") == 0);
	CHECK(test_save(0, "Beta changed", CAL_WORK) == 0);
	(void)snprintf(last, sizeof(last), "%s", test_read("Work/two.ics"));
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/two.ics"));
	CHECK(test_holds(".original/Work/two.ics", two));
	CHECK(strcmp(test_read(".original/Work/two.ics.removed"), last) == 0);

	/* Before turns are written out of a file, it is kept the same way. */
	test_put("Work/series.ics", first);
	CHECK(test_open() == 1U);
	CHECK(test_save(0, "Ferry later", CAL_WORK) == 0);
	(void)snprintf(last, sizeof(last), "%s", test_read("Work/series.ics"));
	CHECK(cal_store_keep(0) == 0);
	CHECK(test_holds(".original/Work/series.ics", first));
	CHECK(strcmp(test_read(".original/Work/series.ics.removed"), last) == 0);
	CHECK(strcmp(test_read("Work/series.ics"), last) == 0);
	CHECK(test_open() == 1U);
}

/* A folder of its own is a calendar; what is not one is not shown. */
static void
test_folders(void)
{
	const struct cal_item *items;
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	unsigned music;

	test_begin("folders");
	test_folder_make("Music");
	test_folder_make(".x");
	test_folder_make("MEMOS");
	test_folder_make(".outside");
	CHECK(symlink(".outside", test_path("Link")) == 0);
	test_put("NotADir", "text\n");
	test_put("Music/song.ics", EVENT("song", "Song"));
	test_put(".x/hidden.ics", EVENT("hidden", "Hidden"));
	test_put("MEMOS/upper.ics", EVENT("upper", "Upper"));
	test_put(".outside/linked.ics", EVENT("linked", "Linked"));
	CHECK(test_open() == 1U);
	music = test_number("Music");
	CHECK(music >= CAL_LISTS && music < CAL_LOCAL_MAX);
	items = cal_items(&count);
	CHECK(count == 1U && items[0].list == music && strcmp(items[0].title, "Song") == 0);
	CHECK(cal_list_count() == (int)music + 1);
	CHECK(cal_list_there(music) == 1 && cal_list_there(CAL_WORK) == 1);
	CHECK(cal_lists_sorted(lists) == 5U && lists[0] == CAL_WORK && lists[3] == CAL_STUDY && lists[4] == music);

	/* The color of the name's bytes: 513 is 1 past a multiple of 8. */
	CHECK(cal_list_color(music) == KL_RGB(0xef4444));
}

/* A folder that appears keeps the others' numbers; the order is by name. */
static void
test_folder_added(void)
{
	const struct cal_item *items;
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	unsigned alpha;
	unsigned music;
	long song;

	test_begin("insert");
	test_folder_make("Music");
	test_put("Music/song.ics", EVENT("song", "Song"));
	CHECK(test_open() == 1U);
	music = test_number("Music");
	CHECK(music < CAL_LOCAL_MAX);
	CHECK(cal_store_stale() == 0);
	test_folder_make("Empty");
	CHECK(cal_store_stale() == 1);
	test_folder_make("Alpha");
	test_put("Alpha/first.ics", EVENT("first", "First"));
	test_reload();
	CHECK(cal_store_stale() == 0);
	song = test_find("Song");
	items = cal_items(&count);
	CHECK(count == 2U && song >= 0 && items[song].list == music && strcmp(cal_list_name(music), "Music") == 0);
	alpha = test_number("Alpha");
	CHECK(alpha != music && alpha < CAL_LOCAL_MAX);
	CHECK(cal_lists_sorted(lists) == 7U);
	CHECK(strcmp(cal_list_name(lists[4]), "Alpha") == 0 && strcmp(cal_list_name(lists[5]), "Empty") == 0 && lists[6] == music);
}

/* An event of an added calendar is saved, moved and deleted. */
static void
test_folder_events(void)
{
	static char read_back[TEST_FILE_MAX];
	const struct cal_item *items;
	struct cal_item item;
	size_t count;
	size_t length;
	unsigned alpha;
	unsigned comma;
	unsigned music;
	long kept;
	long song;
	FILE *file;

	test_begin("added");
	test_folder_make("Music");
	test_folder_make("Alpha");
	test_folder_make("A,b");
	test_put("Music/song.ics", EVENT("song", "Song"));
	CHECK(test_open() == 1U);
	music = test_number("Music");
	alpha = test_number("Alpha");
	comma = test_number("A,b");
	CHECK(music < CAL_LOCAL_MAX && alpha < CAL_LOCAL_MAX && comma < CAL_LOCAL_MAX);

	/* Saved in place, then moved to another added calendar and to Work. */
	CHECK(test_save(0, "Song two", music) == 0);
	CHECK(test_there(".original/Music/song.ics"));
	CHECK(test_save(0, "Song two", alpha) == 0);
	CHECK(!test_there("Music/song.ics") && test_there("Alpha/song.ics"));
	CHECK(test_open() == 1U);
	items = cal_items(&count);
	CHECK(count == 1U && items[0].list == alpha);
	CHECK(test_save(0, "Song two", CAL_WORK) == 0);
	CHECK(test_there("Work/song.ics") && !test_there("Alpha/song.ics"));
	CHECK(cal_store_delete(0) == 0);
	CHECK(!test_there("Work/song.ics"));

	/* A new event goes into the folder, its name as the category (escaped). */
	memset(&item, 0, sizeof(item));
	item.list = comma;
	item.date.year = 2027;
	item.date.month = 1;
	item.date.day = 9;
	item.all_day = 1;
	(void)snprintf(item.title, sizeof(item.title), "New");
	CHECK(cal_store_save_event(-1, &item, &kept) == 0);
	items = cal_items(&count);
	CHECK(count == 1U && items[0].list == comma);
	if (count != 1U)
		return;
	(void)snprintf(read_back, sizeof(read_back), "A,b/%s", items[0].file);
	file = fopen(test_path(read_back), "r");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	(void)fclose(file);
	read_back[length] = '\0';
	CHECK(strstr(read_back, "CATEGORIES:A\\,b\r\n") != NULL);

	/* A folder gone while its event is open: the save is of a file changed elsewhere. */
	test_put("Music/song.ics", EVENT("song", "Song"));
	CHECK(test_open() == 2U);
	song = test_find("Song");
	CHECK(song >= 0);
	test_folder_rename("Music", ".gone");
	CHECK(test_save(song, "Late", music) == ESTALE);
	test_reload();
	CHECK(cal_list_there(music) == 0 && test_find("Song") < 0);
	test_folder_rename(".gone", "Music");
	test_reload();
	CHECK(cal_list_there(music) == 1 && test_number("Music") == music);
}

/*
 * More folders than are shown: the first sixty by name, and a number once
 * given stays with its name, so none is left for a later one.  Its own
 * process, as the numbers are the process's.
 */
static void
test_folder_many(void)
{
	static char name[64];
	unsigned lists[CAL_LOCAL_MAX];
	size_t count;
	int at;

	test_begin("many");
	for (at = 0; at < 70; at++) {
		(void)snprintf(name, sizeof(name), "d%02d", at);
		test_folder_make(name);
		(void)snprintf(name, sizeof(name), "d%02d/e.ics", at);
		test_put(name, EVENT("e", "E"));
	}
	test_logs = 0U;
	CHECK(test_open() == 60U);
	count = cal_lists_sorted(lists);
	CHECK(count == CAL_LOCAL_MAX);
	CHECK(count == CAL_LOCAL_MAX && strcmp(cal_list_name(lists[4]), "d00") == 0 && strcmp(cal_list_name(lists[63]), "d59") == 0);
	CHECK(test_logs != 0U);

	/* The first moved away: the next has no number left for it. */
	test_folder_rename("d00", ".d00");
	test_reload();
	CHECK(cal_lists_sorted(lists) == 63U && test_number("d60") == CAL_LOCAL_MAX);
}

/* Runs the many-folders case in a process of its own. */
static void
test_apart(void)
{
	pid_t child;
	int status;

	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		test_folder_many();
		cal_store_close();
		(void)fflush(stdout);
		_exit(test_failures != 0U ? 1 : 0);
	}
	if (child < 0)
		return;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* Runs the cases in the folder given. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2)
		return 2;
	test_folder = argv[1];

	/* A zone nine hours east, so that the times in UTC are the same everywhere. */
	(void)setenv("TZ", "JST-9", 1);
	tzset();

	/* First, while no number but the four is given. */
	test_apart();
	test_alarm();
	test_named();
	test_no_uid();
	test_move();
	test_several();
	test_failed_write();
	test_memo();
	test_kept_lines();
	test_utc();
	test_refused_times();
	test_identity();
	test_delete();
	test_line_ends();
	test_failed_rewrite();
	test_time_validation();
	test_original();
	test_removed();
	test_undo();
	test_folders();
	test_folder_added();
	test_folder_events();
	test_calendars();
	cal_store_close();

	if (test_failures != 0U) {
		printf("calendar-store-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("calendar-store-host-test: PASS\n");
	return 0;
}
