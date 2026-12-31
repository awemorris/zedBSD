/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Puts the items of accounts' events (item.h) into the series every calendar
 * shares (ce_group).
 *
 * The repetition lines of a master are not read here: they are put into a
 * small iCalendar text and given to the reader of files, so that dates, zones
 * and rules are understood in one place only.  An item that carries the whole
 * object of its service is read from that object instead.
 */

#include "userland/desktop/calendar/core/item.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The room of the fixed lines of the text given to the reader. */
#define GROUP_FIXED_ROOM 256U

static const struct ce_item *group_head(const struct ce_item *const *items, size_t count);
static int group_alone(const struct ce_item *const *items, size_t count, struct ce_group **group);
static int group_from_raw(const struct ce_item *head, struct ce_group **group);
static int group_raw_pick(const struct ce_item *head, struct ce_group **group);
static int group_raw_event(struct ce_event *event, const struct ce_event *from);
static void group_raw_self(struct ce_event *event, const struct ce_event *from);
static int group_from_item(const struct ce_item *item, struct ce_group **group);
static int group_parse(const struct ce_item *item, const struct ce_when *start, struct ce_group **group);
static int group_text(const struct ce_item *item, const struct ce_when *start, char **text, size_t *length);
static int group_start_quotable(const char *name);
static void group_append(char *text, size_t *used, const char *piece);
static int group_master(struct ce_group *group, const struct ce_event *event);
static void group_zone(const struct ce_group *group, struct ce_when *when);
static int group_turns(struct ce_group *group, const struct ce_item *const *items, size_t count);
static void group_keep_there(struct ce_group *group, const struct ce_item *const *items, size_t count);
static int group_gone_has(const struct ce_group *group, const char *name);
static int group_change_has(const struct ce_group *group, const char *name);
static int group_add_gone(struct ce_group *group, const char *name);
static int group_add_event(struct ce_group *group, struct ce_event ***list, size_t *count, size_t most, const struct ce_event *event, struct ce_event **added);
static void group_drop_unwalkable(struct ce_group *group);
static void group_forbid(struct ce_group *group);

/*
 * Puts the items of one series together: its master, its changed and removed
 * turns, and the turns the service spread.  The group keeps nothing of the
 * items, and the caller owns it.
 */
int
ce_items_group(
	const struct ce_item *const *items,
	size_t count,
	struct ce_group **group)
{
	const struct ce_item *head;
	struct ce_group *made;
	size_t at;
	int refused;
	int error;

	/* Refuses missing arguments and empties the output. */
	if (group == NULL)
		return EINVAL;
	*group = NULL;
	if (items == NULL || count == 0)
		return EINVAL;
	for (at = 0; at < count; at++) {
		if (items[at] == NULL || items[at]->event == NULL)
			return EINVAL;
	}

	/* Without a master only one turn alone can be shown. */
	head = group_head(items, count);
	if (head == NULL) {
		error = group_alone(items, count, group);
		if (error != 0)
			return error;
		return 0;
	}

	/* The whole object of the service holds the series by itself. */
	made = NULL;
	refused = 0;
	if (head->raw != NULL) {
		error = group_from_raw(head, &made);
		if (error == ENOMEM)
			return ENOMEM;
		if (error == 0) {
			*group = made;
			return 0;
		}
		refused = 1;
	}

	/* The master, with its rules read by the reader of files. */
	error = group_from_item(head, &made);
	if (error != 0)
		return error;

	/* The turns of a series. */
	if (head->kind == CE_ITEM_SERIES) {
		if (head->spread != 0)
			made->spread = 1;
		error = group_turns(made, items, count);
		if (error != 0) {
			ce_group_free(made);
			return error;
		}
	}

	/* What the lines cannot tell is shown in part only. */
	if (head->partly != 0)
		made->partly |= CE_PARTLY_STRANGE;
	group_drop_unwalkable(made);

	/*
	 * A series whose turns cannot be listed shows once.  It must not look
	 * like an event of its own, or removing it would remove the series.
	 */
	if (head->kind == CE_ITEM_SERIES && made->spread == 0 && made->rule_count == 0 && made->date_count == 0) {
		made->master->can = 0;
		made->partly |= CE_PARTLY_STRANGE;
	}

	/* An object that could not be read cannot be written back. */
	if (refused != 0)
		group_forbid(made);
	*group = made;

	/* Succeeded: the caller owns the group. */
	return 0;
}

/* Gives the first event of its own or master among the items, or NULL. */
static const struct ce_item *
group_head(
	const struct ce_item *const *items,
	size_t count)
{
	size_t at;

	/* Looks at the kinds in order. */
	for (at = 0; at < count; at++) {
		if (items[at]->kind == CE_ITEM_ONE || items[at]->kind == CE_ITEM_SERIES)
			return items[at];
	}

	/* No master is among them. */
	return NULL;
}

/*
 * Makes a group of the one changed or spread turn whose master is not there.
 * Its series cannot be reached, so it is only looked at.
 */
static int
group_alone(
	const struct ce_item *const *items,
	size_t count,
	struct ce_group **group)
{
	const struct ce_item *only;
	struct ce_group *made;
	size_t found;
	size_t at;
	int error;

	/* Counts the turns that would show; removed ones show nothing. */
	only = NULL;
	found = 0;
	for (at = 0; at < count; at++) {
		if (items[at]->kind != CE_ITEM_CHANGE && items[at]->kind != CE_ITEM_TURN)
			continue;
		only = items[at];
		found++;
	}

	/* None shows, and several have nothing that holds them together. */
	if (found == 0)
		return ENOENT;
	if (found > 1)
		return EINVAL;

	/* The turn stands as the group's event. */
	made = ce_group_new();
	if (made == NULL)
		return ENOMEM;
	error = group_master(made, only->event);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}
	made->master->can = 0;
	*group = made;

	/* Succeeded: the caller owns the group. */
	return 0;
}

/*
 * Reads the series from the whole object of the service.  The object does not
 * tell what the table adds, which is taken from the record.
 */
static int
group_from_raw(
	const struct ce_item *head,
	struct ce_group **group)
{
	struct ce_group *made;
	size_t at;
	int error;

	/* Takes the series of the record's uid out of the object. */
	error = group_raw_pick(head, &made);
	if (error != 0)
		return error;

	/* The master and every changed turn take the record's part. */
	error = group_raw_event(made->master, head->event);
	for (at = 0; error == 0 && at < made->change_count; at++)
		error = group_raw_event(made->changes[at], head->event);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}

	/* Marks oneself among the people, by the mail the record tells. */
	group_raw_self(made->master, head->event);
	for (at = 0; at < made->change_count; at++)
		group_raw_self(made->changes[at], head->event);

	/* What the service could not hand over is shown in part only. */
	if (head->partly != 0)
		made->partly |= CE_PARTLY_STRANGE;
	*group = made;

	/* Succeeded: the object holds the whole series. */
	return 0;
}

/* Reads the object and keeps the group of the record's uid, or the first. */
static int
group_raw_pick(
	const struct ce_item *head,
	struct ce_group **group)
{
	struct ce_ics *ics;
	struct ce_group **list;
	const char *uid;
	size_t count;
	size_t length;
	size_t pick;
	size_t at;
	int order;
	int error;

	/* Reads the object as a file is read. */
	ics = NULL;
	length = strlen(head->raw);
	error = ce_ics_read(head->raw, length, &ics);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	list = NULL;
	count = 0;
	error = ce_ics_groups(ics, &list, &count);
	ce_ics_free(ics);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	if (count == 0) {
		ce_groups_free(list, count);
		return EINVAL;
	}

	/* Looks for the series of the record's uid. */
	pick = 0;
	for (at = 0; head->event->uid != NULL && at < count; at++) {
		uid = list[at]->master->uid;
		if (uid == NULL)
			continue;
		order = strcmp(uid, head->event->uid);
		if (order == 0) {
			pick = at;
			break;
		}
	}

	/* Keeps that one and lets the others go. */
	*group = list[pick];
	list[pick] = NULL;
	ce_groups_free(list, count);

	/* Succeeded: the caller owns the group. */
	return 0;
}

/* Puts what the table tells onto an event read from the object. */
static int
group_raw_event(
	struct ce_event *event,
	const struct ce_event *from)
{
	int error;

	/* The id and the version are the service's. */
	error = ce_event_text(&event->id, from->id);
	if (error != 0)
		return error;
	error = ce_event_text(&event->etag, from->etag);
	if (error != 0)
		return error;

	/* What may be done, and what a change tells the others. */
	event->can = from->can;
	event->marks |= from->marks & (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM);

	/* A service's event that tells no alarm rings nothing. */
	if ((event->marks & CE_ALARM_UNWRITTEN) != 0) {
		event->marks &= ~CE_ALARM_UNWRITTEN;
		event->marks |= CE_ALARM_NONE;
	}

	/* The object's own answer holds when it tells one. */
	if (event->answer == CE_ANSWER_NONE)
		event->answer = from->answer;

	/* Succeeded: the event is the record's. */
	return 0;
}

/* Marks the people whose mail is one's own in the record. */
static void
group_raw_self(
	struct ce_event *event,
	const struct ce_event *from)
{
	const struct ce_person *self;
	struct ce_person *person;
	size_t at;
	size_t other;
	int order;

	/* For each of one's own mails, looks among the event's people. */
	for (at = 0; at < from->person_count; at++) {
		self = &from->people[at];
		if (self->self == 0 || self->mail == NULL)
			continue;
		for (other = 0; other < event->person_count; other++) {
			person = &event->people[other];
			if (person->mail == NULL)
				continue;
			order = strcasecmp(person->mail, self->mail);
			if (order == 0)
				person->self = 1;
		}
	}
}

/*
 * Makes the group of a master: its rules and dates read by the reader of
 * files, and the master itself taken from the item.
 */
static int
group_from_item(
	const struct ce_item *item,
	struct ce_group **group)
{
	struct ce_group *made;
	struct ce_when start;
	const struct ce_zone *zone;
	int east;
	int error;

	/* The lines are read with the start the record tells. */
	start = item->event->start;
	made = NULL;
	error = group_parse(item, &start, &made);

	/*
	 * A zone only the record defines: the start's clock is a UTC one, so
	 * the lines are read again with the clock of the zone.
	 */
	if (error == 0) {
		zone = made->master->start.zone;
		if (zone != NULL && start.zone == NULL && start.instant != CE_NO_INSTANT) {
			ce_zone_clock(zone, start.instant, &start.clock, &east);
			ce_group_free(made);
			made = NULL;
			error = group_parse(item, &start, &made);
		}
	}

	/* Lines the reader refuses leave the event without them. */
	if (error == EINVAL) {
		made = ce_group_new();
		if (made == NULL)
			return ENOMEM;
		made->partly |= CE_PARTLY_STRANGE;
		error = 0;
	}

	/* Reports why the lines could not be read. */
	if (error != 0)
		return error;

	/* The master is the item's event. */
	error = group_master(made, item->event);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}
	*group = made;

	/* Succeeded: the caller owns the group. */
	return 0;
}

/* Reads the lines of an item with a start into a group of their own. */
static int
group_parse(
	const struct ce_item *item,
	const struct ce_when *start,
	struct ce_group **group)
{
	struct ce_ics *ics;
	struct ce_group **list;
	char *text;
	size_t length;
	size_t count;
	int error;

	/* Writes the small calendar. */
	error = group_text(item, start, &text, &length);
	if (error != 0)
		return error;

	/* Reads it as a file is read. */
	ics = NULL;
	error = ce_ics_read(text, length, &ics);
	free(text);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	list = NULL;
	count = 0;
	error = ce_ics_groups(ics, &list, &count);
	ce_ics_free(ics);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	if (count == 0) {
		ce_groups_free(list, count);
		return EINVAL;
	}

	/* The one event is first; anything else goes. */
	*group = list[0];
	list[0] = NULL;
	ce_groups_free(list, count);

	/* Succeeded: the caller owns the group. */
	return 0;
}

/* Writes a calendar of one event with the zones and lines of an item. */
static int
group_text(
	const struct ce_item *item,
	const struct ce_when *start,
	char **text,
	size_t *length)
{
	char name[CE_NAME_ROOM];
	char *made;
	size_t room;
	size_t used;
	size_t zones;
	size_t line;
	int quotable;
	int error;

	/* The start is written as a name of its clock. */
	*text = NULL;
	*length = 0;
	error = ce_name_of(&start->clock, start->all_day, name);
	if (error != 0)
		return EINVAL;

	/* Measures the zones and the lines before making room. */
	zones = 0;
	if (item->zones != NULL)
		zones = strlen(item->zones);
	room = GROUP_FIXED_ROOM + CE_ZONE_NAME_ROOM + zones;
	for (line = 0; line < item->rule_count; line++)
		room += strlen(item->rules[line]) + 2;
	made = malloc(room);
	if (made == NULL)
		return ENOMEM;

	/* The zones come first, so that the start can name one. */
	used = 0;
	group_append(made, &used, "BEGIN:VCALENDAR\r\n");
	if (zones != 0) {
		group_append(made, &used, item->zones);
		if (item->zones[zones - 1] != '\n')
			group_append(made, &used, "\r\n");
	}
	group_append(made, &used, "BEGIN:VEVENT\r\nUID:x\r\n");

	/* The start: a day, a clock in a named zone, or a clock alone. */
	quotable = group_start_quotable(start->zone_name);
	if (start->all_day != 0) {
		group_append(made, &used, "DTSTART;VALUE=DATE:");
	} else if (quotable == 0) {
		group_append(made, &used, "DTSTART:");
	} else {
		group_append(made, &used, "DTSTART;TZID=\"");
		group_append(made, &used, start->zone_name);
		group_append(made, &used, "\":");
	}
	group_append(made, &used, name);
	group_append(made, &used, "\r\n");

	/* The lines of the repetition. */
	for (line = 0; line < item->rule_count; line++) {
		group_append(made, &used, item->rules[line]);
		group_append(made, &used, "\r\n");
	}
	group_append(made, &used, "END:VEVENT\r\nEND:VCALENDAR\r\n");

	*text = made;
	*length = used;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Tells whether a zone name can stand in a quoted parameter. */
static int
group_start_quotable(
	const char *name)
{
	size_t at;

	/* An empty name names no zone. */
	if (name[0] == '\0')
		return 0;

	/* A quote or a control character would break the line. */
	for (at = 0; name[at] != '\0'; at++) {
		if (name[at] == '"' || (unsigned char)name[at] < 0x20)
			return 0;
	}

	/* Succeeded: the name can be quoted. */
	return 1;
}

/* Adds a piece to a text that has room for it. */
static void
group_append(
	char *text,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* The caller measured the room before. */
	length = strlen(piece);
	memcpy(text + *used, piece, length);
	*used += length;
}

/* Replaces a group's master with a copy of an event. */
static int
group_master(
	struct ce_group *group,
	const struct ce_event *event)
{
	struct ce_event *copy;
	int error;

	/* Copies the event before letting the old one go. */
	error = ce_event_copy(event, &copy);
	if (error != 0)
		return error;
	ce_event_free(group->master);
	group->master = copy;

	/* Its times may be in a zone the group defines. */
	group_zone(group, &copy->start);
	group_zone(group, &copy->end);

	/* Succeeded: the group holds the copy. */
	return 0;
}

/* Gives a time in a zone only the group defines that zone and its clock. */
static void
group_zone(
	const struct ce_group *group,
	struct ce_when *when)
{
	const struct ce_zone_set *set;
	size_t at;
	int order;
	int east;

	/* Only a time with a name nobody knows is looked up. */
	if (when->all_day != 0 || when->zone != NULL || when->zone_name[0] == '\0')
		return;
	set = group->zones;
	if (set == NULL)
		return;

	/* Finds the zone of the same name among the group's own. */
	for (at = 0; at < set->count; at++) {
		order = strcmp(set->names[at], when->zone_name);
		if (order != 0)
			continue;
		when->zone = set->zones[at];
		if (when->instant != CE_NO_INSTANT)
			ce_zone_clock(when->zone, when->instant, &when->clock, &east);
		else
			when->instant = ce_zone_instant(when->zone, &when->clock, NULL);
		return;
	}
}

/*
 * Adds the removed, changed and spread turns, in that order, so that a turn
 * named twice is decided by looking at what is there: a removed one wins over
 * a change, a change over a spread turn, and the first change over the second.
 */
static int
group_turns(
	struct ce_group *group,
	const struct ce_item *const *items,
	size_t count)
{
	static const unsigned kinds[] = { CE_ITEM_GONE, CE_ITEM_CHANGE, CE_ITEM_TURN };
	const struct ce_event *event;
	struct ce_event *added;
	size_t pass;
	size_t at;
	int taken;
	int error;

	/* A removed day of the lines does not hide a turn that is there. */
	if (group->spread != 0)
		group_keep_there(group, items, count);

	/* Goes over the items once for each kind. */
	for (pass = 0; pass < sizeof(kinds) / sizeof(kinds[0]); pass++) {
		/* Turns left from a spreading that ended are not used. */
		if (kinds[pass] == CE_ITEM_TURN && group->spread == 0)
			continue;
		for (at = 0; at < count; at++) {
			if (items[at]->kind != kinds[pass])
				continue;
			event = items[at]->event;

			/* A removed turn is named once and stays removed. */
			taken = group_gone_has(group, event->original);
			if (taken != 0)
				continue;
			if (kinds[pass] == CE_ITEM_GONE) {
				error = group_add_gone(group, event->original);
				if (error != 0)
					return error;
				continue;
			}

			/* A change holds over a spread turn and a later change. */
			taken = group_change_has(group, event->original);
			if (taken != 0)
				continue;
			if (kinds[pass] == CE_ITEM_CHANGE) {
				error = group_add_event(group, &group->changes, &group->change_count, CE_CHANGE_MAX, event, &added);
				if (error != 0)
					return error;
				continue;
			}

			/* A spread turn says what its series says. */
			error = group_add_event(group, &group->turns, &group->turn_count, CE_TURN_MAX, event, &added);
			if (error != 0)
				return error;
			if (added == NULL)
				continue;
			error = ce_event_follow(added, group->master);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the turns are added. */
	return 0;
}

/*
 * Takes out of the removed turns of a spread series those a changed or spread
 * turn is there for: a line of the rule may name the wrong day, and a turn
 * that is there is shown.  Turns removed one by one are added after this.
 */
static void
group_keep_there(
	struct ce_group *group,
	const struct ce_item *const *items,
	size_t count)
{
	size_t at;
	size_t item;
	size_t kept;
	int order;
	int there;

	kept = 0;
	for (at = 0; at < group->gone_count; at++) {
		/* Whether an item of a turn has the removed name. */
		there = 0;
		for (item = 0; item < count && there == 0; item++) {
			if (items[item]->kind != CE_ITEM_CHANGE && items[item]->kind != CE_ITEM_TURN)
				continue;
			order = strcmp(group->gone[at], items[item]->event->original);
			if (order == 0)
				there = 1;
		}
		if (there != 0)
			continue;

		/* The name stays, with where it came from. */
		memmove(group->gone[kept], group->gone[at], CE_NAME_ROOM);
		group->gone_source[kept] = group->gone_source[at];
		kept++;
	}
	group->gone_count = kept;
}

/* Tells whether a turn's name is among the removed ones. */
static int
group_gone_has(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	/* Compares the names one by one. */
	for (at = 0; at < group->gone_count; at++) {
		order = strcmp(group->gone[at], name);
		if (order == 0)
			return 1;
	}

	/* The turn is not removed. */
	return 0;
}

/* Tells whether a turn's name is among the changed ones. */
static int
group_change_has(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	/* Compares the names one by one. */
	for (at = 0; at < group->change_count; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			return 1;
	}

	/* The turn is not changed. */
	return 0;
}

/* Adds a removed turn, unless there are too many. */
static int
group_add_gone(
	struct ce_group *group,
	const char *name)
{
	char (*gone)[CE_NAME_ROOM];
	unsigned *sources;
	size_t length;

	/* What passes the limit is left out and told. */
	if (group->gone_count >= CE_DATE_MAX) {
		group->partly |= CE_PARTLY_LIMIT;
		return 0;
	}

	/* Grows the two lists together before counting. */
	gone = realloc(group->gone, (group->gone_count + 1) * sizeof(*gone));
	if (gone == NULL)
		return ENOMEM;
	group->gone = gone;
	sources = realloc(group->gone_source, (group->gone_count + 1) * sizeof(*sources));
	if (sources == NULL)
		return ENOMEM;
	group->gone_source = sources;

	/* A record's removed turn came from no component of a file. */
	length = strlen(name);
	if (length >= CE_NAME_ROOM)
		length = CE_NAME_ROOM - 1;
	memset(group->gone[group->gone_count], 0, CE_NAME_ROOM);
	memcpy(group->gone[group->gone_count], name, length);
	group->gone_source[group->gone_count] = 0;
	group->gone_count++;

	/* Succeeded: the turn is removed. */
	return 0;
}

/*
 * Adds a copy of an event to the changed or spread turns, unless there are
 * too many.  *added is the copy, or NULL when it was left out.
 */
static int
group_add_event(
	struct ce_group *group,
	struct ce_event ***list,
	size_t *count,
	size_t most,
	const struct ce_event *event,
	struct ce_event **added)
{
	struct ce_event **grown;
	struct ce_event *copy;
	int error;

	*added = NULL;

	/* What passes the limit is left out and told. */
	if (*count >= most) {
		group->partly |= CE_PARTLY_LIMIT;
		return 0;
	}

	/* Grows the list by one. */
	grown = realloc(*list, (*count + 1) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	*list = grown;

	/* Copies the event into it, in the group's zones. */
	error = ce_event_copy(event, &copy);
	if (error != 0)
		return error;
	group_zone(group, &copy->start);
	group_zone(group, &copy->end);
	grown[*count] = copy;
	(*count)++;
	*added = copy;

	/* Succeeded: the group owns the copy. */
	return 0;
}

/*
 * Lets the rules of a series in a zone nobody knows go: walked on the clock
 * they have, the turns would fall on wrong days and times.
 */
static void
group_drop_unwalkable(
	struct ce_group *group)
{
	const struct ce_when *start;
	size_t at;

	/* Spread turns carry their own moments. */
	if (group->spread != 0)
		return;
	start = &group->master->start;
	if (start->all_day != 0 || start->zone != NULL || start->zone_name[0] == '\0')
		return;

	/* Releases the lines and counts no rule and no date. */
	for (at = 0; at < group->rule_count; at++) {
		free(group->rule_text[at]);
		group->rule_text[at] = NULL;
	}
	group->rule_count = 0;
	group->date_count = 0;
	group->partly |= CE_PARTLY_STRANGE;
}

/* Allows nothing on any event of a group. */
static void
group_forbid(
	struct ce_group *group)
{
	size_t at;

	/* The master and every turn are only looked at. */
	group->master->can = 0;
	for (at = 0; at < group->change_count; at++)
		group->changes[at]->can = 0;
	for (at = 0; at < group->turn_count; at++)
		group->turns[at]->can = 0;
}
