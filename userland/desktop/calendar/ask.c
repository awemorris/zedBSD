/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is asked before an account's event is changed or removed (ask.h).
 * A service sends its mail to the others of a meeting at once and cannot
 * take it back, so the editor asks first who is told.  The rules look at
 * the turn alone when only it is changed, and at every part of the series
 * otherwise, since one turn may have a guest of its own.
 */

#include "ask.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>

/* What ends words cut short. */
#define ASK_ELLIPSIS		"\xe2\x80\xa6"

/* The words of the CE_MORE_* marks, in the order of their bits (also in locale/calendar.keys). */
static const char *const ask_more_words[] = {
	"Attachments", "Online meeting", "Categories", "Color", "Private", "Shown as", "Formatted details", "Items of other apps"
};

static const struct ce_event *ask_turn(const struct ce_group *group, const char *name);
static const struct ce_event *ask_part(const struct ce_group *group, size_t index);
static int ask_hosts(const struct ce_event *event);
static size_t ask_people(const struct ce_group *group, const struct ce_event *only);
static int ask_unaddressed(const struct ce_event *event);
static void ask_add(char *text, size_t room, size_t *used, const char *piece);

/*
 * Tells what an operation on an account's event brings to the others: the
 * removal, or the change of the fields given, of the turn of a name at a
 * reach (CE_REACH_*).
 */
void
cal_tell_of(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	int remove,
	unsigned fields,
	struct cal_tell *tell)
{
	const struct ce_event *event;
	const struct ce_event *only;
	unsigned marks;
	unsigned can;
	unsigned quiet;
	size_t index;
	int hosts;

	tell->what = CAL_TELL_NONE;
	tell->people = 0U;
	tell->quiet = 0;
	if (group == NULL || group->master == NULL)
		return;

	/* This turn's marks and permissions, or the whole series's. */
	only = NULL;
	if (reach == CE_REACH_ONE)
		only = ask_turn(group, name);
	if (only != NULL) {
		marks = only->marks;
		can = only->can;
		quiet = CE_CAN_QUIET_ONE;
		hosts = ask_hosts(only);
	} else {
		marks = ce_group_tells(group);
		can = group->master->can;
		quiet = CE_CAN_QUIET;
		hosts = 0;
		for (index = 0U; !hosts; index++) {
			event = ask_part(group, index);
			if (event == NULL)
				break;
			hosts = ask_hosts(event);
		}
	}

	/* The question the marks ask: of a removal by who holds the meeting, of a change by what changes. */
	if (remove) {
		if ((marks & CE_TELLS_DELETE) == 0U)
			return;
		tell->what = hosts ? CAL_TELL_CANCEL : CAL_TELL_DECLINE;
		if (tell->what == CAL_TELL_DECLINE)
			tell->quiet = (can & quiet) != 0U;
	} else if ((fields & ~CE_F_ALARMS) != 0U && (marks & CE_TELLS_CHANGE) != 0U) {
		tell->what = CAL_TELL_CHANGE;
	} else if ((fields & CE_F_ALARMS) != 0U && (marks & CE_TELLS_ALARM) != 0U) {
		tell->what = CAL_TELL_ALARM;
	} else {
		return;
	}

	/* The others it reaches. */
	tell->people = ask_people(group, only);
}

/*
 * Writes the words of the CE_MORE_* marks, with the list's separator, cut
 * at a word with an ellipsis when the room is too small.
 */
size_t
cal_more_words(
	unsigned more,
	char *text,
	size_t room)
{
	const char *separator;
	const char *word;
	size_t length;
	size_t tail;
	size_t used;
	size_t at;
	size_t count;

	if (room == 0U)
		return 0U;
	text[0] = '\0';
	used = 0U;
	count = sizeof(ask_more_words) / sizeof(ask_more_words[0]);
	more &= (1U << count) - 1U;

	/* Each mark's word, while it and the ellipsis a later one may need fit. */
	for (at = 0U; at < count; at++) {
		if ((more & (1U << at)) == 0U)
			continue;
		word = kl_tr(ask_more_words[at]);
		separator = "";
		if (used != 0U)
			separator = kl_tr(", ");
		length = strlen(separator) + strlen(word);
		tail = 0U;
		if ((more >> (at + 1U)) != 0U)
			tail = strlen(ASK_ELLIPSIS);
		if (used + length + tail >= room) {
			ask_add(text, room, &used, ASK_ELLIPSIS);
			break;
		}
		ask_add(text, room, &used, separator);
		ask_add(text, room, &used, word);
	}

	return used;
}

/* The turn of a name as it was changed on its own, else the master. */
static const struct ce_event *
ask_turn(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	for (at = 0U; at < group->change_count && name[0] != '\0'; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			return group->changes[at];
	}

	return group->master;
}

/* The master, the changed turns and the spread turns, by index; NULL past them. */
static const struct ce_event *
ask_part(
	const struct ce_group *group,
	size_t index)
{
	if (index == 0U)
		return group->master;
	index--;
	if (index < group->change_count)
		return group->changes[index];
	index -= group->change_count;
	if (index < group->turn_count)
		return group->turns[index];

	return NULL;
}

/* Tells whether the meeting is the account's own at this event. */
static int
ask_hosts(
	const struct ce_event *event)
{
	size_t at;

	if (event->answer == CE_ANSWER_HOST)
		return 1;
	for (at = 0U; at < event->person_count; at++) {
		if (event->people[at].self && event->people[at].host)
			return 1;
	}

	return 0;
}

/*
 * The others with an address, each once: of one event, or (only NULL) of
 * every part of the series.  The core counts those without an address as
 * one, which is taken off.
 */
static size_t
ask_people(
	const struct ce_group *group,
	const struct ce_event *only)
{
	const struct ce_event *event;
	struct ce_group one;
	size_t people;
	size_t index;
	int unaddressed;

	/* A group of one event, to count that event alone. */
	if (only != NULL) {
		memset(&one, 0, sizeof(one));
		one.master = (struct ce_event *)only;
		group = &one;
	}
	people = ce_group_people(group);

	/* Whether one of those counted has no address. */
	unaddressed = 0;
	for (index = 0U; !unaddressed; index++) {
		event = ask_part(group, index);
		if (event == NULL)
			break;
		unaddressed = ask_unaddressed(event);
	}
	if (unaddressed && people != 0U)
		people--;

	return people;
}

/* Tells whether another in the event has no address. */
static int
ask_unaddressed(
	const struct ce_event *event)
{
	const char *mail;
	size_t at;

	for (at = 0U; at < event->person_count; at++) {
		mail = event->people[at].mail;
		if (!event->people[at].self && (mail == NULL || mail[0] == '\0'))
			return 1;
	}

	return 0;
}

/* Adds a piece to a text where it fits whole. */
static void
ask_add(
	char *text,
	size_t room,
	size_t *used,
	const char *piece)
{
	size_t length;

	length = strlen(piece);
	if (*used + length >= room)
		return;
	memcpy(text + *used, piece, length + 1U);
	*used += length;
}
