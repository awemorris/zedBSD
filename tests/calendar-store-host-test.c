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
 * and a write that fails leaves the file that was there.
 */

#include "userland/desktop/calendar/calendar.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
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

/* Saves an item under a new title and calendar; returns the store's answer. */
static int
test_save(
	long index,
	const char *title,
	enum cal_list list)
{
	const struct cal_item *items;
	struct cal_item item;
	size_t count;
	long kept;

	items = cal_items(&count);
	if (index < 0 || (size_t)index >= count)
		return -1;
	item = items[index];
	item.text = NULL;
	item.list = list;
	(void)snprintf(item.title, sizeof(item.title), "%s", title);
	return cal_store_save_event(index, &item, &kept);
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

	test_left("two-events", "Work/calendar.ics",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:two\r\nDTSTART:20270109\r\nSUMMARY:Two\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");

	/* A repeating event with one day of it changed, named after its UID. */
	test_left("exception", "Work/series.ics",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:series\r\nDTSTART:20270108T100000\r\nRRULE:FREQ=WEEKLY\r\nSUMMARY:Weekly\r\n"
		"END:VEVENT\r\nBEGIN:VEVENT\r\nUID:series\r\nRECURRENCE-ID:20270115T100000\r\nDTSTART:20270115T110000\r\n"
		"SUMMARY:Weekly, later\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");

	test_left("to-do", "Work/both.ics",
		"BEGIN:VCALENDAR\r\nBEGIN:VTODO\r\nUID:todo\r\nSUMMARY:Buy\r\nEND:VTODO\r\n"
		"BEGIN:VEVENT\r\nUID:event\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");

	/* An alarm never closed: the lines after it were not read. */
	test_left("open-alarm", "Work/broken.ics",
		"BEGIN:VEVENT\r\nUID:broken\r\nDTSTART:20270108\r\nBEGIN:VALARM\r\nSUMMARY:Hidden\r\nEND:VEVENT\r\n");

	/* A file longer than the store reads. */
	at = (size_t)snprintf(long_text, sizeof(long_text), "BEGIN:VEVENT\r\nUID:long\r\nDTSTART:20270108\r\nSUMMARY:Long\r\n");
	while (at < 70000U)
		at += (size_t)snprintf(long_text + at, sizeof(long_text) - at, "ATTACH:0123456789012345678901234567890123456789\r\n");
	(void)snprintf(long_text + at, sizeof(long_text) - at, "END:VEVENT\r\n");
	test_left("long", "Work/long.ics", long_text);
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

	test_alarm();
	test_named();
	test_no_uid();
	test_move();
	test_several();
	test_failed_write();
	test_memo();
	cal_store_close();

	if (test_failures != 0U) {
		printf("calendar-store-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("calendar-store-host-test: PASS\n");
	return 0;
}
