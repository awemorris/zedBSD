/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the notifications' rules
 * (userland/desktop/wayland/notify-rules.c): the lines of the log grouped
 * by application, and the words of when one came; with the times the model
 * (notify.c) keeps and the dates of the compositor's language
 * (language.c), over the catalogs of the tree.
 *
 * The expected results are worked out by hand from the rules.  A log comes
 * newest first; the notifications of one application are one line with how
 * many more it hides, or, for the one application opened, a line each.
 * Under a minute is "Now", under an hour "{1} min ago", then the time of
 * the day on the same day, "Yesterday" on the day before by the local
 * calendar, and the month and day before that.
 *
 * Built and run by tests/wayland-notify-rules-host-test.sh.
 */

#include "userland/desktop/wayland/notify-rules.c"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The checks made that failed. */
static unsigned failures;

/* A log of hand-made notifications, newest first, and the lines made of it. */
static struct kwl_notification items[100];
static const struct kwl_notification *entries[100];
static struct kwl_notify_line lines[100];

static void expect(int condition, const char *what);
static void expect_text(const char *got, const char *wanted, const char *what);
static void item_set(unsigned index, uint64_t client, const char *app);
static void expect_line(size_t line, unsigned item, unsigned more, unsigned member, const char *what);
static int64_t at_time(int year, int month, int day, int hour, int minute);
static void expect_when(int64_t at, int64_t now, const char *wanted, const char *what);
static void zone(const char *name);
static void language(const char *code);
static void check_groups(void);
static void check_apps(void);
static void check_many(void);
static void check_when_short(void);
static void check_when_days(const char *name);
static void check_when_summer(void);
static void check_dates(const char *code, const char *short_date, const char *long_date, const char *day_date);
static void check_words(void);
static void check_model(void);

int
main(void)
{
	/* The grouping, in English. */
	check_groups();
	check_apps();
	check_many();

	/* The words of a time, in two zones. */
	zone("Asia/Tokyo");
	check_when_short();
	check_when_days("Tokyo");
	zone("America/New_York");
	check_when_short();
	check_when_days("New York");
	check_when_summer();

	/* The dates in each language: the bar's and the login screen's as they were, and the month and day. */
	check_dates("en", "Mon Oct 5  14:05", "Monday, October 5", "Oct 5");
	check_dates("ja", "10月5日(月)  14:05", "10月5日 月曜日", "10月5日");
	check_dates("de", "Mo 5. Okt  14:05", "Montag, 5. Oktober", "5. Okt");
	check_dates("fr", "lun 5 oct.  14:05", "lundi 5 octobre", "5 oct.");
	check_dates("es", "lun 5 oct  14:05", "lunes, 5 de octubre", "5 oct");
	check_dates("zh", "10月5日 周一  14:05", "10月5日 星期一", "10月5日");

	/* The new words in Japanese, and the times the model keeps. */
	check_words();
	check_model();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("FAIL (%u)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Records a check. */
static void
expect(
	int condition,
	const char *what)
{
	/* One line for each. */
	if (condition) {
		printf("ok: %s\n", what);
		return;
	}
	printf("FAIL: %s\n", what);
	failures++;
}

/* Records a check of a text. */
static void
expect_text(
	const char *got,
	const char *wanted,
	const char *what)
{
	int differs;

	/* The text as it is, shown when it is another. */
	differs = strcmp(got, wanted);
	if (differs == 0) {
		printf("ok: %s \"%s\"\n", what, wanted);
		return;
	}
	printf("FAIL: %s: \"%s\", wanted \"%s\"\n", what, got, wanted);
	failures++;
}

/* Puts a notification of a client and an application in the log at a place. */
static void
item_set(
	unsigned index,
	uint64_t client,
	const char *app)
{
	/* The fields the rules read. */
	memset(&items[index], 0, sizeof(items[index]));
	items[index].id = index + 1U;
	items[index].client = client;
	(void)snprintf(items[index].app, sizeof(items[index].app), "%s", app);
	entries[index] = &items[index];
}

/* Checks one line made. */
static void
expect_line(
	size_t line,
	unsigned item,
	unsigned more,
	unsigned member,
	const char *what)
{
	int same;

	/* The notification, what it hides and whether it is a member. */
	same = 0;
	if (lines[line].item == &items[item] && lines[line].more == more && lines[line].member == member)
		same = 1;
	expect(same, what);
}

/* The wall clock's seconds of a local time of the zone set. */
static int64_t
at_time(
	int year,
	int month,
	int day,
	int hour,
	int minute)
{
	struct tm local;
	time_t at;

	/* The parts, summer time as the zone has it. */
	memset(&local, 0, sizeof(local));
	local.tm_year = year - 1900;
	local.tm_mon = month - 1;
	local.tm_mday = day;
	local.tm_hour = hour;
	local.tm_min = minute;
	local.tm_isdst = -1;
	at = mktime(&local);
	return (int64_t)at;
}

/* Checks the words of a time. */
static void
expect_when(
	int64_t at,
	int64_t now,
	const char *wanted,
	const char *what)
{
	char text[64];

	/* Filled over what was there. */
	(void)snprintf(text, sizeof(text), "unset");
	kwl_notify_when(at, now, text, sizeof(text));
	expect_text(text, wanted, what);
}

/* Takes a time zone. */
static void
zone(
	const char *name)
{
	/* The zone of the calls after. */
	(void)setenv("TZ", name, 1);
	tzset();
	printf("zone %s\n", name);
}

/* Takes a language's catalogs of the tree. */
static void
language(
	const char *code)
{
	int error;
	int differs;

	/* English has no catalog. */
	differs = strcmp(code, "en");
	if (differs == 0) {
		kl_tr_close();
		return;
	}
	error = kl_tr_open_directory("userland/desktop/locale", "wayland", code);
	expect(error == 0, "the catalog is read");
}

/* The example of the rules: Mail three times, a calendar and a screenshot between. */
static void
check_groups(void)
{
	uint32_t mail;
	uint32_t calendar;
	uint32_t other;
	size_t count;

	item_set(0U, 1U, "Mail");
	item_set(1U, 2U, "Calendar");
	item_set(2U, 1U, "Mail");
	item_set(3U, 0U, "Screenshot");
	item_set(4U, 1U, "Mail");
	mail = kwl_notify_group_key(&items[0]);
	calendar = kwl_notify_group_key(&items[1]);
	other = kwl_notify_group_key(&items[3]);
	expect(mail != 0U && calendar != 0U && other != 0U, "a key is never 0");
	expect(mail == kwl_notify_group_key(&items[4]), "one application, one key");
	expect(mail != calendar && mail != other, "other applications, other keys");

	/* Closed: a line each application, the newest of it. */
	count = kwl_notify_lines(entries, 5U, 0U, lines, 100U);
	expect(count == 3U, "closed: three lines");
	expect_line(0U, 0U, 2U, 0U, "closed: Mail with two more");
	expect_line(1U, 1U, 0U, 0U, "closed: the calendar");
	expect_line(2U, 3U, 0U, 0U, "closed: the screenshot");

	/* Mail opened: each of it where it stood. */
	count = kwl_notify_lines(entries, 5U, mail, lines, 100U);
	expect(count == 5U, "Mail opened: five lines");
	expect_line(0U, 0U, 0U, 0U, "Mail opened: the newest");
	expect_line(1U, 2U, 0U, 1U, "Mail opened: the second is a member");
	expect_line(2U, 4U, 0U, 1U, "Mail opened: the third is a member");
	expect_line(3U, 1U, 0U, 0U, "Mail opened: the calendar after");
	expect_line(4U, 3U, 0U, 0U, "Mail opened: the screenshot last");

	/* A group of one is the same opened or closed; a key of none opens nothing. */
	count = kwl_notify_lines(entries, 5U, calendar, lines, 100U);
	expect(count == 3U, "one of a kind opened: three lines");
	expect_line(1U, 1U, 0U, 0U, "one of a kind opened: the same line");
	count = kwl_notify_lines(entries, 5U, mail + 1U, lines, 100U);
	expect(count == 3U, "a key of none: closed");

	/* No more lines than there is room for, and none of no log. */
	count = kwl_notify_lines(entries, 5U, 0U, lines, 2U);
	expect(count == 2U, "room for two");
	count = kwl_notify_lines(entries, 5U, mail, lines, 0U);
	expect(count == 0U, "no room");
	count = kwl_notify_lines(entries, 0U, mail, lines, 100U);
	expect(count == 0U, "no log");
}

/* What makes two notifications one application's. */
static void
check_apps(void)
{
	uint32_t first;
	size_t count;

	/* A named one goes by its name, whatever the client. */
	item_set(0U, 7U, "Mail");
	item_set(1U, 8U, "Mail");
	count = kwl_notify_lines(entries, 2U, 0U, lines, 100U);
	expect(count == 1U, "one name, two clients: one group");
	expect_line(0U, 0U, 1U, 0U, "one name, two clients: one more");

	/* An unnamed one goes by its client; the compositor's (0) make one. */
	item_set(0U, 7U, "");
	item_set(1U, 8U, "");
	item_set(2U, 7U, "");
	item_set(3U, 0U, "");
	item_set(4U, 0U, "");
	item_set(5U, 7U, "Mail");
	count = kwl_notify_lines(entries, 6U, 0U, lines, 100U);
	expect(count == 4U, "unnamed: by client, apart from a named one");
	expect_line(0U, 0U, 1U, 0U, "unnamed: client 7");
	expect_line(1U, 1U, 0U, 0U, "unnamed: client 8");
	expect_line(2U, 3U, 1U, 0U, "unnamed: the compositor's");
	expect_line(3U, 5U, 0U, 0U, "unnamed: client 7's named one is its own");
	expect(kwl_notify_group_key(&items[0]) == kwl_notify_group_key(&items[2]), "unnamed: one client, one key");
	expect(kwl_notify_group_key(&items[0]) != kwl_notify_group_key(&items[1]), "unnamed: two clients, two keys");
	expect(kwl_notify_group_key(&items[3]) != 0U, "unnamed: the compositor's key is not 0");

	/*
	 * The key is the 32-bit FNV-1a of the name; "costarring" and "liquid"
	 * share one.  They stay two groups, and the key opens the first only.
	 */
	item_set(0U, 1U, "a");
	expect(kwl_notify_group_key(&items[0]) == 0xe40c292cU, "the key of \"a\"");
	item_set(0U, 1U, "costarring");
	item_set(1U, 1U, "liquid");
	item_set(2U, 1U, "costarring");
	item_set(3U, 1U, "liquid");
	first = kwl_notify_group_key(&items[0]);
	expect(first == kwl_notify_group_key(&items[1]), "two names of one key");
	count = kwl_notify_lines(entries, 4U, 0U, lines, 100U);
	expect(count == 2U, "one key, two groups");
	count = kwl_notify_lines(entries, 4U, first, lines, 100U);
	expect(count == 3U, "one key opens one group");
	expect_line(0U, 0U, 0U, 0U, "the first group opened");
	expect_line(1U, 2U, 0U, 1U, "its member");
	expect_line(2U, 1U, 1U, 0U, "the second stays closed");
}

/* A full log. */
static void
check_many(void)
{
	char app[16];
	size_t count;
	unsigned index;

	/* A hundred of ten applications in turn. */
	for (index = 0U; index < 100U; index++) {
		(void)snprintf(app, sizeof(app), "app%u", index % 10U);
		item_set(index, 1U, app);
	}
	count = kwl_notify_lines(entries, 100U, 0U, lines, 100U);
	expect(count == 10U, "a hundred: ten groups");
	expect_line(9U, 9U, 9U, 0U, "a hundred: the tenth hides nine");
	count = kwl_notify_lines(entries, 100U, kwl_notify_group_key(&items[3]), lines, 100U);
	expect(count == 19U, "a hundred, one opened: nineteen lines");
	expect_line(3U, 3U, 0U, 0U, "a hundred: the opened one's newest");
	expect_line(12U, 93U, 0U, 1U, "a hundred: its oldest");
	expect_line(13U, 4U, 9U, 0U, "a hundred: the next group after it");

	/* A hundred unnamed of a hundred clients: a line each. */
	for (index = 0U; index < 100U; index++)
		item_set(index, index + 1U, "");
	count = kwl_notify_lines(entries, 100U, 0U, lines, 100U);
	expect(count == 100U, "a hundred groups");
	expect_line(99U, 99U, 0U, 0U, "a hundred groups: the last");
}

/* The words of the last hour and of no time. */
static void
check_when_short(void)
{
	int64_t now;

	now = at_time(2027, 1, 2, 14, 0);
	expect_when(0, now, "", "no time known");
	expect_when(now, now, "Now", "this second");
	expect_when(now - 59, now, "Now", "59 seconds");
	expect_when(now + 30, now, "Now", "the clock went back");
	expect_when(now + 7200, now, "Now", "the clock went back far");
	expect_when(now - 60, now, "1 min ago", "a minute");
	expect_when(now - 119, now, "1 min ago", "under two minutes");
	expect_when(now - 3599, now, "59 min ago", "under an hour");
	expect_when(now - 3600, now, "13:00", "an hour, the same day");
	expect_when(at_time(2027, 1, 2, 9, 5), now, "09:05", "the morning");
	expect_when(at_time(2027, 1, 2, 0, 0), now, "00:00", "midnight of the day");
}

/* The words across the ends of days and of the year. */
static void
check_when_days(
	const char *name)
{
	char what[64];

	/* The last hour is minutes whatever the day. */
	(void)snprintf(what, sizeof(what), "%s: 20 minutes over midnight", name);
	expect_when(at_time(2027, 1, 1, 23, 50), at_time(2027, 1, 2, 0, 10), "20 min ago", what);

	/* The day before, however many hours. */
	(void)snprintf(what, sizeof(what), "%s: 90 minutes, the day before", name);
	expect_when(at_time(2027, 1, 1, 23, 0), at_time(2027, 1, 2, 0, 30), "Yesterday", what);
	(void)snprintf(what, sizeof(what), "%s: 48 hours less, the day before", name);
	expect_when(at_time(2027, 1, 1, 0, 1), at_time(2027, 1, 2, 23, 59), "Yesterday", what);

	/* Two days before is a date. */
	(void)snprintf(what, sizeof(what), "%s: 24 hours and a minute, two days before", name);
	expect_when(at_time(2026, 12, 31, 23, 59), at_time(2027, 1, 2, 0, 0), "Dec 31", what);
	(void)snprintf(what, sizeof(what), "%s: months before", name);
	expect_when(at_time(2026, 10, 5, 12, 0), at_time(2027, 1, 2, 12, 0), "Oct 5", what);

	/* The year's end. */
	(void)snprintf(what, sizeof(what), "%s: the day before, the year before", name);
	expect_when(at_time(2026, 12, 31, 12, 0), at_time(2027, 1, 1, 12, 0), "Yesterday", what);
	(void)snprintf(what, sizeof(what), "%s: a year and more", name);
	expect_when(at_time(2026, 1, 1, 12, 0), at_time(2027, 1, 1, 12, 0), "Jan 1", what);
}

/* New York's days of 23 hours (2027-03-14) and of 25 (2027-11-07). */
static void
check_when_summer(void)
{
	expect_when(at_time(2027, 3, 13, 12, 0), at_time(2027, 3, 14, 12, 0), "Yesterday", "summer begins: the day before, 23 hours");
	expect_when(at_time(2027, 3, 14, 0, 10), at_time(2027, 3, 15, 0, 10), "Yesterday", "after the short day: the day before");
	expect_when(at_time(2027, 3, 13, 23, 30), at_time(2027, 3, 15, 0, 10), "Mar 13", "under 24 hours and two days before");
	expect_when(at_time(2027, 11, 7, 0, 10), at_time(2027, 11, 7, 23, 50), "00:10", "summer ends: 24 hours and more, the same day");
	expect_when(at_time(2027, 11, 7, 0, 30), at_time(2027, 11, 8, 0, 10), "Yesterday", "after the long day: the day before");
	expect_when(at_time(2027, 11, 6, 23, 30), at_time(2027, 11, 8, 0, 0), "Nov 6", "over the long day: two days before");
}

/* The dates of a language: 2026-10-05 was a Monday. */
static void
check_dates(
	const char *code,
	const char *short_date,
	const char *long_date,
	const char *day_date)
{
	struct tm local;
	char text[64];

	memset(&local, 0, sizeof(local));
	local.tm_year = 2026 - 1900;
	local.tm_mon = 9;
	local.tm_mday = 5;
	local.tm_wday = 1;
	local.tm_hour = 14;
	local.tm_min = 5;
	language(code);
	printf("language %s\n", code);

	kwl_language_date(&local, KWL_LANGUAGE_DATE_SHORT, text, sizeof(text));
	expect_text(text, short_date, "the short date");
	kwl_language_date(&local, KWL_LANGUAGE_DATE_LONG, text, sizeof(text));
	expect_text(text, long_date, "the long date");
	kwl_language_date(&local, KWL_LANGUAGE_DATE_DAY, text, sizeof(text));
	expect_text(text, day_date, "the month and day");
	kl_tr_close();
}

/* The words of a time in Japanese. */
static void
check_words(void)
{
	int64_t now;

	zone("Asia/Tokyo");
	language("ja");
	now = at_time(2027, 1, 2, 14, 0);
	expect_when(now, now, "今", "ja: now");
	expect_when(now - 300, now, "5 分前", "ja: five minutes");
	expect_when(at_time(2027, 1, 1, 14, 0), now, "昨日", "ja: the day before");
	expect_when(at_time(2026, 10, 5, 14, 0), now, "10月5日", "ja: a date");
	kl_tr_close();
}

/* The model keeps when a notification was posted or last replaced. */
static void
check_model(void)
{
	struct kwl_notify_model model;
	struct kwl_notify_closed closed[2];
	const struct kwl_notification *item;
	size_t count;
	uint32_t id;
	uint32_t again;
	int error;

	kwl_notify_model_init(&model);
	id = 0U;
	error = kwl_notify_post(&model, 5U, 9U, 0U, "Mail", "One", "", 0U, 1000, &id, closed, &count);
	expect(error == 0, "posted");
	item = kwl_notify_find(&model, id);
	expect(item != NULL && item->at == 1000, "the time of the post");

	/* A replacement takes the new time, and keeps it in the log. */
	again = 0U;
	error = kwl_notify_post(&model, 5U, 9U, id, "Mail", "Two", "", 0U, 2000, &again, closed, &count);
	expect(error == 0 && again == id, "replaced");
	item = kwl_notify_find(&model, id);
	expect(item != NULL && item->at == 2000, "the time of the replacement");
	error = kwl_notify_show_next(&model, &again);
	expect(error == 0, "shown");
	error = kwl_notify_hide(&model, closed, &count);
	expect(error == 0, "logged");
	item = kwl_notify_find(&model, id);
	expect(item != NULL && item->where == KWL_NOTIFY_LOGGED && item->at == 2000, "the log keeps the time");
	kwl_notify_model_free(&model);
}
