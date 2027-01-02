/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the notifications as they are listed (notify-rules.h).
 *
 * The notifications of one application make one group: those of the same
 * application name, or, without a name, those of the same client.  A group
 * is one line, its newest with how many more there are, except for the one
 * group that was opened, which is a line each.  A group has a key the
 * caller keeps to say which is opened; two groups may share one, so what
 * belongs together is always told by the name and the client, never by the
 * key.
 *
 * Every walk is over the whole log again for each line, which is small
 * enough for a log of KWL_NOTIFY_LOG and needs no memory of its own.
 */

#include "notify-rules.h"

#include "language.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

/* The seconds of a minute and of an hour. */
#define NOTIFY_MINUTE		60
#define NOTIFY_HOUR		3600

/* The 32-bit FNV-1a hash's start and multiplier, which make a group's key. */
#define NOTIFY_KEY_BASIS	2166136261U
#define NOTIFY_KEY_PRIME	16777619U

static int notify_same_application(const struct kwl_notification *one, const struct kwl_notification *other);
static void notify_line(struct kwl_notify_line *line, const struct kwl_notification *item, unsigned more, unsigned member);
static int notify_day_before(const struct tm *today, const struct tm *then);

/*
 * Gives the key of the group a notification belongs to: a hash of its
 * application's name, or of its client's number without one.  It is never
 * 0, which is left to say that no group is opened.
 */
uint32_t
kwl_notify_group_key(
	const struct kwl_notification *item)
{
	unsigned char number[8];
	const unsigned char *bytes;
	size_t length;
	size_t index;
	uint32_t key;

	/* A named application is its name's bytes. */
	bytes = (const unsigned char *)item->app;
	length = strlen(item->app);

	/* An unnamed one is its client's number, its lowest byte first. */
	if (length == 0U) {
		for (index = 0U; index < sizeof(number); index++)
			number[index] = (unsigned char)(item->client >> (8U * index));

		/* Those bytes are hashed in the name's place. */
		bytes = number;
		length = sizeof(number);
	}

	/* Hashes the bytes. */
	key = NOTIFY_KEY_BASIS;
	for (index = 0U; index < length; index++) {
		key ^= bytes[index];
		key *= NOTIFY_KEY_PRIME;
	}

	/* A hash of 0 would say none. */
	if (key == 0U)
		return 1U;

	/* Succeeded: the group's key. */
	return key;
}

/*
 * Makes the lines of a log given newest first: a line a group, in the order
 * of each group's newest, and a line for every notification of the group
 * opened (the first whose key is opened; 0 opens none).  At most capacity
 * lines are written.  Returns how many were.
 */
size_t
kwl_notify_lines(
	const struct kwl_notification *const *log,
	size_t count,
	uint32_t opened,
	struct kwl_notify_line *lines,
	size_t capacity)
{
	size_t made;
	size_t first;
	size_t index;
	uint32_t key;
	unsigned more;
	unsigned member;
	int listed;
	int opening;
	int found;
	int same;

	/* Each group is met at its newest. */
	made = 0U;
	found = 0;
	for (first = 0U; first < count && made < capacity; first++) {
		/* A group met before has had its lines. */
		listed = 0;
		for (index = 0U; index < first && !listed; index++)
			listed = notify_same_application(log[index], log[first]);

		/* Its lines were made with its newest. */
		if (listed)
			continue;

		/* The group opened is the first of that key. */
		key = kwl_notify_group_key(log[first]);
		opening = 0;
		if (!found && key == opened) {
			opening = 1;
			found = 1;
		}

		/* Opened: a line for each of the group, newest first. */
		if (opening) {
			for (index = first; index < count && made < capacity; index++) {
				same = notify_same_application(log[first], log[index]);
				if (!same)
					continue;

				/* All after the newest are its members. */
				member = 0U;
				if (index != first)
					member = 1U;

				/* One line for it, hiding nothing. */
				notify_line(&lines[made], log[index], 0U, member);
				made++;
			}

			/* The opened group has its lines. */
			continue;
		}

		/* Closed: how many of the group are under the newest. */
		more = 0U;
		for (index = first + 1U; index < count; index++) {
			same = notify_same_application(log[first], log[index]);
			if (same)
				more++;
		}

		/* The newest stands for them. */
		notify_line(&lines[made], log[first], more, 0U);
		made++;
	}

	/* Succeeded: how many lines there are. */
	return made;
}

/*
 * Writes the words of when a notification came (at) as seen at now, both in
 * seconds of the wall clock: "Now" within a minute (also when the clock has
 * gone back), the whole minutes within an hour, then by the local calendar
 * the time of the day on the same day, "Yesterday" on the day before, and
 * the month and day before that.  A time not known (0) has no words.
 */
void
kwl_notify_when(
	int64_t at,
	int64_t now,
	char *text,
	size_t size)
{
	struct tm today;
	struct tm then;
	struct tm *broken;
	const char *word;
	char minutes[24];
	time_t seconds;
	int64_t age;
	int yesterday;

	/* Nothing is written into no room. */
	if (size == 0U)
		return;

	/* A time not known has no words. */
	text[0] = '\0';
	if (at == 0)
		return;

	/* Under a minute, or from later than now. */
	age = now - at;
	if (age < NOTIFY_MINUTE) {
		word = kl_tr("Now");
		(void)snprintf(text, size, "%s", word);
		return;
	}

	/* Under an hour: the whole minutes. */
	if (age < NOTIFY_HOUR) {
		(void)snprintf(minutes, sizeof(minutes), "%d", (int)(age / NOTIFY_MINUTE));
		word = kl_tr("{1} min ago");
		(void)kl_tr_format(text, size, word, minutes, (const char *)NULL);
		return;
	}

	/* The day it came on, by the local calendar. */
	seconds = (time_t)at;
	broken = localtime_r(&seconds, &then);
	if (broken == NULL)
		return;

	/* The day it is now. */
	seconds = (time_t)now;
	broken = localtime_r(&seconds, &today);
	if (broken == NULL)
		return;

	/* The same day: its time of the day, as the bar's clock writes it. */
	if (then.tm_year == today.tm_year && then.tm_yday == today.tm_yday) {
		(void)snprintf(text, size, "%02d:%02d", then.tm_hour, then.tm_min);
		return;
	}

	/* The day before. */
	yesterday = notify_day_before(&today, &then);
	if (yesterday) {
		word = kl_tr("Yesterday");
		(void)snprintf(text, size, "%s", word);
		return;
	}

	/* Succeeded: an older one's month and day. */
	kwl_language_date(&then, KWL_LANGUAGE_DATE_DAY, text, size);
}

/* Tells whether two notifications are of one application: the same name, and without one the same client. */
static int
notify_same_application(
	const struct kwl_notification *one,
	const struct kwl_notification *other)
{
	int differs;

	/* Another name is another application. */
	differs = strcmp(one->app, other->app);
	if (differs != 0)
		return 0;

	/* Without a name, the client tells them apart. */
	if (one->app[0] == '\0' && one->client != other->client)
		return 0;

	/* Succeeded: one application. */
	return 1;
}

/* Fills one line. */
static void
notify_line(
	struct kwl_notify_line *line,
	const struct kwl_notification *item,
	unsigned more,
	unsigned member)
{
	/* The notification and its place in its group. */
	line->item = item;
	line->more = more;
	line->member = member;
}

/* Tells whether a day of the local calendar is the one before today. */
static int
notify_day_before(
	const struct tm *today,
	const struct tm *then)
{
	struct tm day;
	time_t noon;

	/*
	 * The noon of the day before: mktime carries the date over the start
	 * of a month or a year, and a noon stays on its day when summer time
	 * makes a day of 23 or 25 hours.
	 */
	day = *today;
	day.tm_mday--;
	day.tm_hour = 12;
	day.tm_min = 0;
	day.tm_sec = 0;
	day.tm_isdst = -1;
	noon = mktime(&day);
	if (noon == (time_t)-1)
		return 0;

	/* Another year. */
	if (day.tm_year != then->tm_year)
		return 0;

	/* Another day of that year. */
	if (day.tm_yday != then->tm_yday)
		return 0;

	/* Succeeded: the day before. */
	return 1;
}
