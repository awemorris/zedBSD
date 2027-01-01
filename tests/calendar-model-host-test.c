/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's model (model.c): the turns of each day of repeating, changed
 * and long events in three zones, the hidden calendar, the cap on turns,
 * and the files another program changes, read by the model's thread; and
 * the accounts' events given to the model, shown with the store's.
 *
 *   calendar-model-host-test <folder> [time]
 *
 * With "time" it only reports how long 5,000 files take to show.
 */

#include "calendar.h"
#include "model.h"

#include "userland/desktop/calendar/core/ical.h"
#include "userland/desktop/calendar/core/zone.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failures;

static pthread_mutex_t told_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t told_wake = PTHREAD_COND_INITIALIZER;
static int told;

/* The log the store asks for. */
void
cal_log(
	const char *format,
	...)
{
	(void)format;
}

/* Fails with a message when a condition does not hold. */
static void
check(
	int good,
	const char *what)
{
	if (!good) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Counts the model's notifications. */
static void
notified(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&told_lock);
	told++;
	(void)pthread_cond_signal(&told_wake);
	(void)pthread_mutex_unlock(&told_lock);
}

/* Waits for a notification and takes the picture; NULL after ten seconds. */
static const struct cal_picture *
wait_picture(void)
{
	struct timespec until;
	int got;

	(void)clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += 10;
	(void)pthread_mutex_lock(&told_lock);
	while (told == 0) {
		if (pthread_cond_timedwait(&told_wake, &told_lock, &until) != 0)
			break;
	}
	got = told;
	told = 0;
	(void)pthread_mutex_unlock(&told_lock);
	if (got == 0)
		return NULL;

	return cal_model_take();
}

/* Writes a file of one or more components. */
static void
put(
	const char *root,
	const char *folder,
	const char *name,
	const char *body)
{
	char path[1024];
	FILE *file;

	(void)snprintf(path, sizeof(path), "%s/%s/%s", root, folder, name);
	file = fopen(path, "w");
	if (file == NULL) {
		check(0, "cannot write a test file");
		return;
	}
	fprintf(file, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\n%sEND:VCALENDAR\r\n", body);
	fclose(file);
}

/* One event of a given uid and lines. */
static const char *
event(
	const char *uid,
	const char *title,
	const char *lines)
{
	static char body[4][1024];
	static int next;
	char *made;

	made = body[next++ % 4];
	(void)snprintf(made, sizeof(body[0]), "BEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20270101T000000Z\r\nSUMMARY:%s\r\n%sEND:VEVENT\r\n", uid, title, lines);

	return made;
}

/* Writes a day's turns as words: "title*" all day, "title HH:MM-HH:MM" with times, "; " between. */
static void
day_words(
	const struct cal_picture *picture,
	int year,
	int month,
	int day,
	int every,
	char *words,
	size_t room)
{
	struct cal_turn turns[64];
	struct cal_date date;
	size_t count;
	size_t all;
	size_t index;
	size_t used;

	date.year = year;
	date.month = month;
	date.day = day;
	if (every)
		count = cal_picture_day_every(picture, &date, turns, 64, &all);
	else
		count = cal_picture_day(picture, &date, turns, 64, &all);
	words[0] = '\0';
	used = 0;
	for (index = 0; index < count && used < room; index++) {
		if (turns[index].memo != NULL)
			used += (size_t)snprintf(words + used, room - used, "%smemo %s", index ? "; " : "", turns[index].title);
		else if (turns[index].all_day)
			used += (size_t)snprintf(words + used, room - used, "%s%s*", index ? "; " : "", turns[index].title);
		else
			used += (size_t)snprintf(words + used, room - used, "%s%s %02d:%02d-%02d:%02d", index ? "; " : "", turns[index].title,
				turns[index].start / 60, turns[index].start % 60, turns[index].end / 60, turns[index].end % 60);
	}
}

/* Checks a day of March 2027 against its words. */
static void
day_is(
	const struct cal_picture *picture,
	int day,
	const char *expected)
{
	char words[1024];
	char message[1200];

	day_words(picture, 2027, 3, day, 0, words, sizeof(words));
	(void)snprintf(message, sizeof(message), "2027-03-%02d is \"%s\", expected \"%s\"", day, words, expected);
	check(strcmp(words, expected) == 0, message);
}

/* The events: six kinds of repetition, exceptions, long events and three zones. */
static void
write_events(
	const char *root)
{
	char body[4096];

	put(root, "Work", "a.ics", event("a", "A", "DTSTART;TZID=Asia/Tokyo:20270301T090000\r\nDURATION:PT30M\r\nRRULE:FREQ=DAILY;COUNT=5\r\n"));
	(void)snprintf(body, sizeof(body), "%s%s",
		event("b", "B", "DTSTART;TZID=Asia/Tokyo:20270302T100000\r\nDTEND;TZID=Asia/Tokyo:20270302T110000\r\nRRULE:FREQ=WEEKLY;BYDAY=TU,TH\r\nEXDATE;TZID=Asia/Tokyo:20270304T100000\r\n"),
		event("b", "B moved", "RECURRENCE-ID;TZID=Asia/Tokyo:20270309T100000\r\nDTSTART;TZID=Asia/Tokyo:20270310T150000\r\nDTEND;TZID=Asia/Tokyo:20270310T160000\r\n"));
	put(root, "Work", "b.ics", body);
	put(root, "Work", "c.ics", event("c", "C", "DTSTART:20270303T110000\r\nDTEND:20270303T120000\r\nRRULE:FREQ=WEEKLY;INTERVAL=2\r\n"));
	put(root, "Work", "d.ics", event("d", "D", "DTSTART:20270115T120000\r\nDTEND:20270115T130000\r\nRRULE:FREQ=MONTHLY\r\n"));
	put(root, "Work", "e.ics", event("e", "E", "DTSTART:20270112T130000\r\nDTEND:20270112T140000\r\nRRULE:FREQ=MONTHLY;BYDAY=2TU\r\n"));
	put(root, "Family", "f.ics", event("f", "F", "DTSTART;VALUE=DATE:20200320\r\nDTEND;VALUE=DATE:20200321\r\nRRULE:FREQ=YEARLY\r\n"));
	put(root, "Personal", "g.ics", event("g", "G", "DTSTART;VALUE=DATE:20270308\r\nDTEND;VALUE=DATE:20270311\r\n"));
	put(root, "Personal", "h.ics", event("h", "H", "DTSTART:20270312T220000\r\nDTEND:20270314T010000\r\n"));
	put(root, "Personal", "i.ics", event("i", "I", "DTSTART:20270318T200000\r\nDTEND:20270319T000000\r\n"));
	put(root, "Personal", "j.ics", event("j", "J", "DTSTART;VALUE=DATE:20270227\r\nDTEND;VALUE=DATE:20270303\r\n"));
	put(root, "Personal", "k.ics", event("k", "K", "DTSTART;TZID=America/New_York:20270310T090000\r\nDTEND;TZID=America/New_York:20270310T100000\r\n"));
	put(root, "Personal", "l.ics", event("l", "L", "DTSTART;TZID=Europe/London:20270329T090000\r\nDTEND;TZID=Europe/London:20270329T100000\r\n"));
	put(root, "Personal", "m.ics", event("m", "M", "DTSTART:20270325T200000Z\r\nDTEND:20270325T210000Z\r\n"));
}

/* The days of March 2027 the events give, worked out by hand (the system zone is Asia/Tokyo). */
static void
check_march(
	const struct cal_picture *picture)
{
	day_is(picture, 1, "J*; A 09:00-09:30");
	day_is(picture, 2, "J*; A 09:00-09:30; B 10:00-11:00");
	day_is(picture, 3, "A 09:00-09:30; C 11:00-12:00");
	day_is(picture, 4, "A 09:00-09:30");
	day_is(picture, 5, "A 09:00-09:30");
	day_is(picture, 6, "");
	day_is(picture, 8, "G*");
	day_is(picture, 9, "G*; E 13:00-14:00");
	day_is(picture, 10, "G*; B moved 15:00-16:00; K 23:00-24:00");
	day_is(picture, 11, "B 10:00-11:00");
	day_is(picture, 12, "H 22:00-01:00");
	day_is(picture, 13, "H 22:00-01:00");
	day_is(picture, 14, "H 22:00-01:00");
	day_is(picture, 15, "D 12:00-13:00");
	day_is(picture, 16, "B 10:00-11:00");
	day_is(picture, 17, "C 11:00-12:00");
	day_is(picture, 18, "B 10:00-11:00; I 20:00-24:00");
	day_is(picture, 19, "");
	day_is(picture, 20, "F*");
	day_is(picture, 25, "B 10:00-11:00");
	day_is(picture, 26, "M 05:00-06:00");
	day_is(picture, 29, "L 17:00-18:00");
}

/* The turns of March, the hidden calendar, and the memo. */
static void
test_turns(
	const char *root)
{
	const struct cal_picture *picture;
	const struct cal_calendar *calendars;
	struct cal_turn turns[8];
	struct cal_date first;
	struct cal_date last;
	struct cal_date date;
	char words[1024];
	size_t count;
	size_t calendars_count;

	write_events(root);
	check(cal_store_open(root) == 0, "open");
	first.year = 2027;
	first.month = 3;
	first.day = 1;
	last = first;
	last.day = 31;
	cal_model_range(&first, &last);
	picture = cal_model_take();
	check(picture != NULL, "a picture");
	check_march(picture);

	/* A long event's continuation keeps the first and last days. */
	date = first;
	date.day = 13;
	count = cal_picture_day(picture, &date, turns, 8, NULL);
	check(count == 1 && turns[0].first.day == 12 && turns[0].last.day == 14, "H lies on 12 to 14");

	/* A turn of a series says so; a single event does not. */
	date.day = 2;
	count = cal_picture_day(picture, &date, turns, 8, NULL);
	check(count == 3 && (turns[2].marks & CAL_TURN_REPEATS) != 0 && (turns[0].marks & CAL_TURN_REPEATS) == 0, "marks of B and J");
	check(cal_picture_group(picture, turns[2].event) != NULL, "the group of B");

	/* The Family calendar hidden leaves F out of the shown, not of every. */
	calendars = cal_picture_calendars(picture, &calendars_count);
	check(calendars_count == CAL_LOCAL_MAX && strcmp(calendars[2].key, "local/Family") == 0 && calendars[4].key[0] == '\0', "the four calendars");
	cal_model_show("local/Family", 0);
	picture = cal_model_take();
	day_is(picture, 20, "");
	day_words(picture, 2027, 3, 20, 1, words, sizeof(words));
	check(strcmp(words, "F*") == 0, "every calendar gives F");
	cal_model_show("local/Family", 1);
	picture = cal_model_take();
	day_is(picture, 20, "F*");

	/* A memo comes after the events, and a change made here shows at the next take. */
	date.day = 20;
	check(cal_store_add_memo(&date, "milk\nand bread") == 0, "memo added");
	picture = cal_model_take();
	day_is(picture, 20, "F*; memo milk");
	cal_model_close();
	cal_store_close();
}

/* The files another program changes are read again by the thread. */
static void
test_outside(
	const char *root)
{
	const struct cal_picture *picture;
	const struct cal_item *items;
	const struct cal_item *item;
	struct cal_days before;
	struct cal_days after;
	struct cal_date first;
	struct cal_date last;
	char path[1100];
	FILE *file;
	size_t count;
	size_t at;

	write_events(root);
	check(cal_store_begin(root) == 0, "begin");
	first.year = 2027;
	first.month = 3;
	first.day = 1;
	last = first;
	last.day = 31;
	cal_model_range(&first, &last);
	told = 0;
	check(cal_model_open(root, notified, NULL) == 0, "model open");
	picture = wait_picture();
	check(picture != NULL, "the thread's first picture");
	day_is(picture, 1, "J*; A 09:00-09:30");

	/* A file added, one changed, one removed and one broken. */
	put(root, "Study", "n.ics", event("n", "N", "DTSTART:20270322T080000\r\nDTEND:20270322T090000\r\n"));
	put(root, "Work", "a.ics", event("a", "A changed", "DTSTART;TZID=Asia/Tokyo:20270301T093000\r\nDURATION:PT30M\r\nRRULE:FREQ=DAILY;COUNT=5\r\n"));
	(void)snprintf(path, sizeof(path), "%s/Work/d.ics", root);
	check(unlink(path) == 0, "removed d");
	(void)snprintf(path, sizeof(path), "%s/Personal/g.ics", root);
	file = fopen(path, "w");
	if (file != NULL) {
		fputs("this is no calendar\n", file);
		fclose(file);
	}
	cal_model_rescan();
	picture = wait_picture();
	check(picture != NULL, "a picture after the changes");
	day_is(picture, 1, "J*; A changed 09:30-10:00");
	day_is(picture, 22, "N 08:00-09:00");
	day_is(picture, 15, "");
	day_is(picture, 8, "");

	/* Nothing changed: nothing is read again. */
	cal_model_rescan();
	(void)usleep(200000);
	check(told == 0, "no picture when nothing changed");

	/* The computer in another zone: the times of events that have a zone move, a floating one stays. */
	cal_model_days(&before);
	setenv("TZ", "America/New_York", 1);
	check(ce_zone_system_again() == 1, "another zone is told");
	cal_model_zone();
	cal_model_days(&after);
	check(after.zone != before.zone, "the days wanted are others in another zone");
	picture = wait_picture();
	check(picture != NULL, "a picture for the new zone");
	day_is(picture, 1, "J*; A changed 19:30-20:00; B 20:00-21:00");
	day_is(picture, 22, "N 08:00-09:00; B 21:00-22:00");
	item = NULL;
	items = cal_items(&count);
	for (at = 0; at < count; at++) {
		if (strcmp(items[at].title, "A changed") == 0)
			item = &items[at];
	}
	check(item != NULL && item->date.month == 2 && item->date.day == 28 && item->start == 19 * 60 + 30, "the store's own day and minute are of the new zone");
	setenv("TZ", "Asia/Tokyo", 1);
	check(ce_zone_system_again() == 1, "the first zone again");
	cal_model_close();
	cal_store_close();
}

/* Far too many turns are cut down to those nearest the range's middle. */
static void
test_many(
	const char *root)
{
	const struct cal_picture *picture;
	struct cal_turn turns[4];
	struct cal_date today;
	struct tm local;
	char name[64];
	char uid[64];
	time_t now;
	size_t all;
	int index;

	for (index = 0; index < 100; index++) {
		(void)snprintf(name, sizeof(name), "r%03d.ics", index);
		(void)snprintf(uid, sizeof(uid), "r%03d", index);
		put(root, "Work", name, event(uid, uid, "DTSTART:20000101T120000\r\nDTEND:20000101T130000\r\nRRULE:FREQ=DAILY\r\n"));
	}
	check(cal_store_open(root) == 0, "open many");
	picture = cal_model_take();
	check(picture != NULL && cal_picture_partial(picture), "the picture is partial");
	now = time(NULL);
	(void)localtime_r(&now, &local);
	today.year = local.tm_year + 1900;
	today.month = local.tm_mon + 1;
	today.day = local.tm_mday;
	(void)cal_picture_day(picture, &today, turns, 4, &all);
	check(all == 100, "today has all 100");
	cal_model_close();
	cal_store_close();
}

/* Reports how long 5,000 files with two repeating events each take to show. */
static void
report_time(
	const char *root)
{
	const struct cal_picture *picture;
	struct timespec start;
	struct timespec read_done;
	struct timespec taken;
	char name[64];
	char body[2048];
	char uid[64];
	double first_ms;
	double take_ms;
	int index;

	for (index = 0; index < 5000; index++) {
		(void)snprintf(name, sizeof(name), "t%04d.ics", index);
		(void)snprintf(uid, sizeof(uid), "t%04d", index);
		(void)snprintf(body, sizeof(body), "%s%s",
			event(uid, uid, "DTSTART:20270101T120000\r\nDTEND:20270101T130000\r\nRRULE:FREQ=WEEKLY;COUNT=5\r\n"),
			event("x", uid, "DTSTART:20270201T120000\r\nDTEND:20270201T130000\r\nRRULE:FREQ=MONTHLY;COUNT=2\r\n"));
		put(root, "Work", name, body);
	}
	(void)cal_store_begin(root);
	told = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	(void)cal_model_open(root, notified, NULL);
	(void)pthread_mutex_lock(&told_lock);
	while (told == 0)
		(void)pthread_cond_wait(&told_wake, &told_lock);
	(void)pthread_mutex_unlock(&told_lock);
	(void)clock_gettime(CLOCK_MONOTONIC, &read_done);
	picture = cal_model_take();
	(void)clock_gettime(CLOCK_MONOTONIC, &taken);
	first_ms = (double)(read_done.tv_sec - start.tv_sec) * 1000.0 + (double)(read_done.tv_nsec - start.tv_nsec) / 1e6;
	take_ms = (double)(taken.tv_sec - read_done.tv_sec) * 1000.0 + (double)(taken.tv_nsec - read_done.tv_nsec) / 1e6;
	printf("5000 files: first picture %.0f ms, take on the window thread %.1f ms, picture=%d\n", first_ms, take_ms, picture != NULL);
	cal_model_close();
	cal_store_close();
}

/* The accounts' events a case gives to the model. */
struct test_account {
	struct ce_ics *ics;
	struct ce_group **groups;
	size_t count;
};

/* A day of December 2026. */
static struct cal_date
december(
	int day)
{
	struct cal_date date;

	date.year = 2026;
	date.month = 12;
	date.day = day;

	return date;
}

/* Reads the groups of the components of a text. */
static void
account_read(
	struct test_account *account,
	const char *body)
{
	char text[4096];
	int error;

	memset(account, 0, sizeof(*account));
	(void)snprintf(text, sizeof(text), "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n%sEND:VCALENDAR\r\n", body);
	error = ce_ics_read(text, strlen(text), &account->ics);
	if (error == 0)
		error = ce_ics_groups(account->ics, &account->groups, &account->count);
	check(error == 0 && account->count != 0, "the account's events read");
	if (error != 0 || account->count == 0)
		exit(1);
}

/* Frees what was read. */
static void
account_free(
	struct test_account *account)
{
	ce_groups_free(account->groups, account->count);
	ce_ics_free(account->ics);
	memset(account, 0, sizeof(*account));
}

/* Fills the two calendars of the account: Work shown, Birthdays hidden. */
static void
account_calendars(
	struct cal_calendar *calendars)
{
	memset(calendars, 0, 2U * sizeof(*calendars));
	(void)snprintf(calendars[0].key, sizeof(calendars[0].key), "A1/c1");
	(void)snprintf(calendars[0].name, sizeof(calendars[0].name), "Work");
	calendars[0].color = KL_RGB(0x3b82f6);
	calendars[0].shown = 1;
	(void)snprintf(calendars[1].key, sizeof(calendars[1].key), "A1/c2");
	(void)snprintf(calendars[1].name, sizeof(calendars[1].name), "Birthdays");
	calendars[1].color = KL_RGB(0xef4444);
}

/* The days a case's part is made for: December and January. */
static void
account_days(
	struct cal_days *days)
{
	memset(days, 0, sizeof(*days));
	days->from = december(1);
	days->to.year = 2027;
	days->to.month = 2;
	days->to.day = 1;
	days->today = december(30);
}

/* Writes the titles of a day, "; " between, and the total. */
static void
account_day(
	int day,
	char *words,
	size_t room,
	size_t *all)
{
	struct cal_turn turns[64];
	struct cal_date date;
	const struct cal_picture *picture;
	size_t count;
	size_t at;
	size_t length;

	date = december(day);
	cal_model_range(&date, &date);
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 64, all);
	words[0] = '\0';
	length = 0;
	for (at = 0; at < count; at++) {
		(void)snprintf(words + length, room - length, "%s%s", at == 0 ? "" : "; ", turns[at].title);
		length = strlen(words);
	}
}

/* Checks the titles of a day. */
static void
account_is(
	int day,
	const char *wanted,
	const char *what)
{
	char words[2048];
	size_t all;

	account_day(day, words, sizeof(words), &all);
	if (strcmp(words, wanted) != 0)
		printf("     day %d: \"%s\", wanted \"%s\"\n", day, words, wanted);
	check(strcmp(words, wanted) == 0, what);
}

/* The accounts' events are shown with the store's. */
static void
test_account(
	const char *root)
{
	static const char standup[] =
		"BEGIN:VEVENT\r\nUID:standup\r\nDTSTART;TZID=Asia/Tokyo:20261202T090000\r\nDURATION:PT30M\r\n"
		"RRULE:FREQ=WEEKLY;BYDAY=WE\r\nSUMMARY:Standup\r\nEND:VEVENT\r\n";
	static const char ann[] = "BEGIN:VEVENT\r\nUID:ann\r\nDTSTART;VALUE=DATE:20261230\r\nSUMMARY:Ann\r\nEND:VEVENT\r\n";
	struct test_account work;
	struct test_account birthdays;
	struct cal_calendar calendars[2];
	struct cal_calendar *many_calendars;
	struct cal_joined events[2];
	struct cal_joined *many;
	const struct cal_calendar *shown;
	const struct cal_picture *picture;
	struct cal_turn turns[8];
	struct cal_date date;
	struct cal_days days;
	struct cal_part *part;
	char words[2048];
	size_t count;
	size_t all;
	size_t at;

	put(root, "Work", "lunch.ics", event("lunch", "Lunch", "DTSTART;TZID=Asia/Tokyo:20261230T100000\r\nDURATION:PT1H\r\n"));
	put(root, "Work", "same.ics", event("same", "Same", "DTSTART;TZID=Asia/Tokyo:20261228T100000\r\nDURATION:PT1H\r\n"));
	check(cal_store_open(root) == 0, "open for the account");
	account_read(&work, standup);
	account_read(&birthdays, ann);
	account_calendars(calendars);
	account_days(&days);
	events[0].group = work.groups[0];
	events[0].calendar = 0;
	events[0].marks = CAL_TURN_WAITING;
	events[1].group = birthdays.groups[0];
	events[1].calendar = 1;
	events[1].marks = 0;

	/* The example: the account's before the store's, the hidden one out. */
	part = cal_part_make(&days, calendars, 2, events, 2);
	check(part != NULL, "a part");
	cal_model_join(part);
	account_is(30, "Standup; Lunch", "the account's event with the store's");
	date = december(30);
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 8, &all);
	check(count == 2 && all == 2, "two of them");
	check(turns[0].calendar == CAL_LOCAL_MAX && turns[0].event == -1 && turns[0].item == 0, "the account's numbers");
	check(turns[0].marks == (CAL_TURN_REPEATS | CAL_TURN_WAITING), "the account's marks");
	check(turns[1].calendar < CAL_LISTS && turns[1].marks == 0, "the store's turn as before");
	shown = cal_picture_calendars(picture, &count);
	check(count == CAL_LOCAL_MAX + 2U, "the computer's numbers and two of the account");
	check(count == CAL_LOCAL_MAX + 2U && strcmp(shown[CAL_LOCAL_MAX].key, "A1/c1") == 0 && shown[CAL_LOCAL_MAX].color == KL_RGB(0x3b82f6) && shown[CAL_LOCAL_MAX].shown, "the first of the account");
	check(count == CAL_LOCAL_MAX + 2U && strcmp(shown[CAL_LOCAL_MAX + 1U].name, "Birthdays") == 0 && !shown[CAL_LOCAL_MAX + 1U].shown, "the hidden one");

	/* Shown, it comes first: all day. */
	cal_model_show("A1/c2", 1);
	account_is(30, "Ann; Standup; Lunch", "the calendar shown");
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 8, &all);
	check(count == 3 && turns[0].calendar == CAL_LOCAL_MAX + 1U && turns[0].item == 1, "the second calendar's number");
	cal_model_show("A1/c2", 0);
	account_is(30, "Standup; Lunch", "the calendar hidden");
	count = cal_picture_day_every(cal_model_take(), &date, turns, 8, &all);
	check(count == 3 && all == 3, "every calendar");

	/* An event deleted on the screen is listed nowhere, until shown again. */
	cal_model_conceal(0U, 1);
	account_is(30, "Lunch", "the concealed event out");
	count = cal_picture_day_every(cal_model_take(), &date, turns, 8, &all);
	check(count == 2 && all == 2, "out of every calendar too");
	cal_model_conceal(0U, 0);
	cal_model_conceal(99U, 1);
	account_is(30, "Standup; Lunch", "listed again");

	/* Another color at once. */
	cal_model_color("A1/c1", KL_RGB(0x22c55e));
	shown = cal_picture_calendars(cal_model_take(), &count);
	check(count == CAL_LOCAL_MAX + 2U && shown[CAL_LOCAL_MAX].color == KL_RGB(0x22c55e), "the new color");
	cal_model_days(&days);
	check(days.to.year > days.from.year && days.today.year >= 2026, "the days wanted");

	/* The same day, start and title: the store's first; more than the room are counted. */
	account_free(&work);
	account_read(&work, "BEGIN:VEVENT\r\nUID:same2\r\nDTSTART;TZID=Asia/Tokyo:20261228T100000\r\nDURATION:PT1H\r\nSUMMARY:Same\r\nEND:VEVENT\r\n");
	account_days(&days);
	events[0].group = work.groups[0];
	events[0].marks = 0;
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	date = december(28);
	count = cal_picture_day(cal_model_take(), &date, turns, 8, &all);
	check(count == 2 && turns[0].calendar < CAL_LISTS && turns[1].calendar == CAL_LOCAL_MAX, "the store's first");
	count = cal_picture_day(cal_model_take(), &date, turns, 1, &all);
	check(count == 1 && all == 2 && turns[0].calendar < CAL_LISTS, "room for one, two counted");
	account_free(&work);

	/* A declined turn is out unless refused; an unanswered one is marked. */
	account_read(&work,
		"BEGIN:VEVENT\r\nUID:series\r\nDTSTART;TZID=Asia/Tokyo:20261202T090000\r\nDURATION:PT30M\r\n"
		"RRULE:FREQ=WEEKLY;BYDAY=WE\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:series\r\nRECURRENCE-ID;TZID=Asia/Tokyo:20261216T090000\r\n"
		"DTSTART;TZID=Asia/Tokyo:20261216T090000\r\nDURATION:PT30M\r\nSUMMARY:Skipped\r\nEND:VEVENT\r\n");
	check(work.groups[0]->change_count == 1, "a changed turn");
	work.groups[0]->changes[0]->answer = CE_ANSWER_NO;
	events[0].group = work.groups[0];
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	account_is(16, "", "the declined turn is out");
	account_is(9, "Weekly", "the others are shown");
	work.groups[0]->changes[0]->answer = CE_ANSWER_NONE;
	work.groups[0]->master->answer = CE_ANSWER_NO;
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	account_is(9, "", "a declined series is out");
	events[0].marks = CAL_TURN_REFUSED;
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	date = december(9);
	count = cal_picture_day(cal_model_take(), &date, turns, 8, &all);
	check(count == 1 && (turns[0].marks & CAL_TURN_REFUSED) != 0U, "a refused declining is shown");
	events[0].marks = 0;
	work.groups[0]->master->answer = CE_ANSWER_NONE;
	work.groups[0]->master->can |= CE_CAN_ANSWER;
	work.groups[0]->changes[0]->can &= ~CE_CAN_ANSWER;
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	count = cal_picture_day(cal_model_take(), &date, turns, 8, &all);
	check(count == 1 && (turns[0].marks & CAL_TURN_ASKED) != 0U, "an invitation not answered");
	date = december(16);
	count = cal_picture_day(cal_model_take(), &date, turns, 8, &all);
	check(count == 1 && (turns[0].marks & CAL_TURN_ASKED) == 0U, "a turn that takes no answer");
	work.groups[0]->master->answer = CE_ANSWER_YES;
	cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	date = december(9);
	count = cal_picture_day(cal_model_take(), &date, turns, 8, &all);
	check(count == 1 && (turns[0].marks & CAL_TURN_ASKED) == 0U, "an invitation answered");

	/* What was given may go away. */
	events[0].group = work.groups[0];
	events[1].group = birthdays.groups[0];
	events[1].calendar = 0;
	part = cal_part_make(&days, calendars, 2, events, 2);
	memset(calendars, 'x', sizeof(calendars));
	memset(events, 0, sizeof(events));
	account_free(&work);
	account_free(&birthdays);
	cal_model_join(part);
	account_is(30, "Ann; Weekly; Lunch", "copied");
	shown = cal_picture_calendars(cal_model_take(), &count);
	check(count == CAL_LOCAL_MAX + 2U && strcmp(shown[CAL_LOCAL_MAX].name, "Work") == 0, "the calendars copied");

	/* Parts replaced again and again, taken away, and left to the close. */
	account_read(&birthdays, ann);
	account_calendars(calendars);
	events[0].group = birthdays.groups[0];
	events[0].calendar = 0;
	events[0].marks = 0;
	for (at = 0; at < 100; at++)
		cal_model_join(cal_part_make(&days, calendars, 2, events, 1));
	account_is(30, "Ann; Lunch", "the last part");
	cal_model_join(NULL);
	account_is(30, "Lunch", "only the store's");
	shown = cal_picture_calendars(cal_model_take(), &count);
	check(count == CAL_LOCAL_MAX, "only the store's calendars");

	/* Calendars past the most are left out with their events. */
	many_calendars = calloc(200, sizeof(*many_calendars));
	many = calloc(200, sizeof(*many));
	if (many_calendars == NULL || many == NULL)
		exit(1);
	for (at = 0; at < 200; at++) {
		(void)snprintf(many_calendars[at].key, sizeof(many_calendars[at].key), "A1/m%zu", at);
		many_calendars[at].shown = 1;
		many[at].group = birthdays.groups[0];
		many[at].calendar = (unsigned)at;
	}
	cal_model_join(cal_part_make(&days, many_calendars, 200, many, 200));
	shown = cal_picture_calendars(cal_model_take(), &count);
	check(count == CAL_CALENDARS && strcmp(shown[CAL_CALENDARS - 1U].key, "A1/m127") == 0, "128 calendars of the account");
	account_day(30, words, sizeof(words), &all);
	check(all == CAL_CALENDARS - CAL_LOCAL_MAX + 1U, "their events and the store's");
	free(many_calendars);
	free(many);
	account_free(&birthdays);
	cal_model_close();
	cal_store_close();
}

/* Counts the alarms given, and those of the item of the hidden calendar. */
struct ringing {
	unsigned count;
	unsigned hidden;
	unsigned list;
};

/* Counts one alarm, and whether its item is of the hidden calendar. */
static int
ring_count(
	void *context,
	long item,
	const struct ce_ring *ring)
{
	struct ringing *ringing;

	(void)ring;
	ringing = context;
	ringing->count++;
	if (cal_data_item(cal_store_data(), (size_t)item)->list == ringing->list)
		ringing->hidden++;
	return 0;
}

/* Checks each of forty folders' keys and colors, and the three accounts after them. */
static void
check_folder_calendars(
	const struct cal_picture *picture,
	const unsigned *lists)
{
	const struct cal_calendar *calendars;
	char key[64];
	size_t count;
	size_t at;
	int good;

	calendars = cal_picture_calendars(picture, &count);
	check(count == CAL_LOCAL_MAX + 3U, "the numbers of this computer and three accounts");
	if (count != CAL_LOCAL_MAX + 3U)
		return;
	good = 1;
	for (at = 4; at < 44; at++) {
		(void)snprintf(key, sizeof(key), "local/c%02zu", at - 4U);
		if (strcmp(calendars[lists[at]].key, key) != 0 || calendars[lists[at]].color != cal_list_color(lists[at]))
			good = 0;
	}
	check(good, "each folder's key and color");
	good = strcmp(calendars[CAL_LOCAL_MAX].key, "A1/c1") == 0 && strcmp(calendars[CAL_LOCAL_MAX + 1U].key, "A2/c1") == 0 &&
	       strcmp(calendars[CAL_LOCAL_MAX + 2U].key, "A3/c1") == 0 && calendars[CAL_LOCAL_MAX + 2U].color == KL_RGB(0x22c55e);
	check(good, "the accounts' after this computer's");
}

/* Forty calendars of folders and three accounts'; the fortieth hidden takes only its own out. */
static void
test_folders(
	const char *root)
{
	const struct cal_picture *picture;
	struct cal_calendar calendars[3];
	struct cal_joined events[3];
	struct test_account work;
	struct cal_turn turns[64];
	struct cal_days days;
	struct cal_date date;
	struct ringing ringing;
	struct tm when;
	unsigned lists[CAL_LOCAL_MAX];
	char path[1100];
	char name[32];
	char file[64];
	size_t count;
	size_t all;
	size_t at;
	int64_t after;
	int error;

	for (at = 0; at < 40; at++) {
		(void)snprintf(path, sizeof(path), "%s/c%02zu", root, at);
		check(mkdir(path, 0700) == 0, "a folder");
		(void)snprintf(name, sizeof(name), "c%02zu", at);
		(void)snprintf(file, sizeof(file), "c%02zu.ics", at);
		put(root, name, file, event(name, name, "DTSTART:20261230T100000\r\nDURATION:PT1H\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT10M\r\nDESCRIPTION:x\r\nEND:VALARM\r\n"));
	}
	check(cal_store_open(root) == 0, "open");
	check(cal_lists_sorted(lists) == 44U, "four and forty");

	/* Three accounts, one calendar and one event each. */
	account_read(&work, "BEGIN:VEVENT\r\nUID:joined\r\nDTSTART:20261230T120000\r\nDURATION:PT1H\r\nSUMMARY:Joined\r\nEND:VEVENT\r\n");
	memset(calendars, 0, sizeof(calendars));
	memset(events, 0, sizeof(events));
	for (at = 0; at < 3; at++) {
		(void)snprintf(calendars[at].key, sizeof(calendars[at].key), "A%zu/c1", at + 1U);
		calendars[at].color = KL_RGB(0x22c55e);
		calendars[at].shown = 1;
		events[at].group = work.groups[0];
		events[at].calendar = (unsigned)at;
	}
	account_days(&days);
	cal_model_join(cal_part_make(&days, calendars, 3, events, 3));
	date = december(30);
	cal_model_range(&date, &date);

	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 64, &all);
	check(count == 43 && all == 43, "forty of the folders and three of the accounts");
	check_folder_calendars(picture, lists);

	/* The fortieth folder hidden: only its turn goes, and only its alarm. */
	cal_model_show("local/c39", 0);
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 64, &all);
	check(count == 42, "one turn fewer");
	for (at = 0; at < count; at++)
		check(strcmp(turns[at].title, "c39") != 0, "the hidden folder's turn is out");
	count = cal_picture_day_every(picture, &date, turns, 64, &all);
	check(count == 43, "every calendar");
	check_folder_calendars(picture, lists);

	memset(&when, 0, sizeof(when));
	when.tm_year = 126;
	when.tm_mon = 11;
	when.tm_mday = 29;
	after = (int64_t)mktime(&when);
	memset(&ringing, 0, sizeof(ringing));
	ringing.list = lists[43];
	error = cal_model_rings(after, after + 3 * 86400, (uint64_t)1 << lists[43], ring_count, &ringing);
	check(error == 0 && ringing.count == 39U && ringing.hidden == 0U, "thirty-nine alarms, none of the hidden one");

	cal_model_show("local/c39", 1);
	cal_model_join(NULL);
	account_free(&work);
	cal_model_close();
	cal_store_close();
}

/* The alarms one look found, the store's and the accounts'. */
struct alarms_found {
	struct ce_ring rings[16];
	long items[16];
	size_t count;
};

/* Keeps one alarm and the number it came with. */
static int
alarm_keep(
	void *context,
	long item,
	const struct ce_ring *ring)
{
	struct alarms_found *found;

	found = context;
	if (found->count < 16U) {
		found->rings[found->count] = *ring;
		found->items[found->count] = item;
		found->count++;
	}

	return 0;
}

/* The accounts' events ring beside the store's, with their calendar's alarms, in the order of their starts. */
static void
test_alarmed(
	const char *root)
{
	static const struct ce_words words = { "{1}-{2}", "{1}-{2} {3}", "Started {1}", "All day", "{1} {2}", "{1} events", "Event", "Open" };
	static const int quarter[1] = { 15 };
	struct test_account work;
	struct test_account later;
	struct cal_alarmed alarmed[2];
	struct alarms_found found;
	struct ce_say say[CE_SAY_MAX];
	struct tm when;
	int64_t noon;
	int64_t next;
	size_t says;
	int error;

	put(root, "Work", "mine.ics", event("mine", "Mine", "DTSTART;TZID=Asia/Tokyo:20261230T120000\r\nDURATION:PT1H\r\n"));
	check(cal_store_open(root) == 0, "open for the alarms");

	/* One takes its calendar's alarm (a quarter of an hour before), one has its own at its start. */
	account_read(&work, "BEGIN:VEVENT\r\nUID:first\r\nDTSTART:20261230T031000Z\r\nDURATION:PT1H\r\nSUMMARY:First\r\nEND:VEVENT\r\n");
	account_read(&later, "BEGIN:VEVENT\r\nUID:second\r\nDTSTART:20261230T030500Z\r\nDURATION:PT1H\r\nSUMMARY:Second\r\nEND:VEVENT\r\n");
	work.groups[0]->master->marks |= CE_ALARM_DEFAULT;
	memset(alarmed, 0, sizeof(alarmed));
	alarmed[0].group = work.groups[0];
	alarmed[0].standard = quarter;
	alarmed[0].standard_count = 1U;
	alarmed[0].item = 7;
	alarmed[1].group = later.groups[0];
	alarmed[1].item = 8;

	/* 03:00 UTC is noon in Tokyo: the store's event starts then, First's alarm was at 02:55, Second's is at 03:05. */
	memset(&when, 0, sizeof(when));
	when.tm_year = 126;
	when.tm_mon = 11;
	when.tm_mday = 30;
	when.tm_hour = 12;
	noon = (int64_t)mktime(&when);
	next = cal_model_other_ring_next(alarmed, 2U, noon - 3600);
	check(next == noon - 300, "the accounts' first alarm");
	memset(&found, 0, sizeof(found));
	error = cal_model_rings(noon - 3600, noon + 600, 0U, alarm_keep, &found);
	check(error == 0, "the store's alarms");
	error = cal_model_other_rings(alarmed, 2U, noon - 3600, noon + 600, alarm_keep, &found);
	check(error == 0 && found.count == 3U, "one of the store's and two of the accounts'");
	says = 0;
	error = ce_rings_say(found.rings, found.count, noon + 600, ce_zone_system(), &words, say, &says);
	check(error == 0 && says == 3U, "three notifications");
	check(says == 3U && strcmp(say[0].title, "Mine") == 0 && strcmp(say[1].title, "Second") == 0 && strcmp(say[2].title, "First") == 0, "in the order of their starts");
	check(found.count == 3U && found.items[1] == 7 && found.items[2] == 8, "with their numbers");
	check(cal_model_other_ring_next(alarmed, 0U, noon) == INT64_MAX, "none of no events");

	account_free(&work);
	account_free(&later);
	cal_model_close();
	cal_store_close();
}

int
main(
	int argc,
	char **argv)
{
	char root[1024];

	if (argc < 2)
		return 2;
	setenv("TZ", "Asia/Tokyo", 1);
	tzset();

	if (argc > 2) {
		(void)snprintf(root, sizeof(root), "%s/time", argv[1]);
		(void)mkdir(root, 0700);
		(void)cal_store_begin(root);
		cal_store_close();
		report_time(root);
		return 0;
	}

	(void)snprintf(root, sizeof(root), "%s/turns", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_turns(root);

	(void)snprintf(root, sizeof(root), "%s/outside", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_outside(root);

	(void)snprintf(root, sizeof(root), "%s/many", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_many(root);

	(void)snprintf(root, sizeof(root), "%s/account", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_account(root);

	(void)snprintf(root, sizeof(root), "%s/folders", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_folders(root);

	(void)snprintf(root, sizeof(root), "%s/alarmed", argv[1]);
	(void)mkdir(root, 0700);
	(void)cal_store_begin(root);
	cal_store_close();
	test_alarmed(root);

	if (failures != 0) {
		printf("calendar-model-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendar-model-host-test: PASS\n");
	return 0;
}
