/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One object of a CalDAV calendar as a record of Calendar's table
 * (caldav-item.h).
 *
 * An object holds a whole series: its master and every changed turn.  The
 * record keeps the object's text as it came, and the application reads the
 * turns out of it with the reader of iCalendar files.  What this file adds is
 * what that reader cannot know: who the account's user is among the people,
 * what may be done with the event and whom a change tells, which depend on
 * whether the server sends invitations and answers itself (RFC 6638).
 */

#include "userland/desktop/calendarsync/caldav-item.h"

#include "userland/desktop/calendar/core/record.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The room of a parameter's value; a longer one counts as not there. */
#define CALDAV_PARAMETER_ROOM	256

/* The components of an object, numbered as the reader of files numbers them. */
struct caldav_parts {
	struct ce_part **list;
	size_t count;
	size_t room;
};

/*
 * What the lines of the people of one series tell.  The first organizer read
 * and the first own attendee line decide; the master is read first.
 */
struct caldav_people {
	const struct cd_self *self;
	int others;
	int organizer_found;
	int organizer_self;
	int organizer_client;	/* the organizer's line has the server send nothing */
	int own_row;
	unsigned own_answer;
};

static int caldav_utf8(const char *text, size_t length);
static int caldav_collect(struct ce_ics *ics, struct caldav_parts *parts);
static int caldav_collect_one(struct caldav_parts *parts, struct ce_part *part);
static int caldav_nothing(const struct caldav_parts *parts);
static const char *caldav_uid(struct ce_part *part);
static int caldav_master(struct ce_item *item, const struct ce_group *group, const char *id, const char *etag, int *movable);
static void caldav_detach(const struct ce_group *group, struct ce_when *when);
static int caldav_unknown_zone(const struct ce_when *when);
static int caldav_rules(struct ce_item *item, struct ce_part *part);
static int caldav_rule_lines(struct ce_item *item, const char *text, size_t length, int rules_only);
static int caldav_rule_line(struct ce_item *item, const char *line, int rules_only);
static int caldav_people_read(struct caldav_people *people, struct ce_event *event, struct ce_part *part);
static int caldav_own_person(struct ce_event *event, struct ce_line *line, const char *value, int host);
static const char *caldav_address(const char *value);
static int caldav_is_self(const struct cd_self *self, const char *value);
static unsigned caldav_partstat(struct ce_line *line);
static int caldav_agent_client(struct ce_line *line);
static void caldav_abilities(const struct caldav_people *people, struct ce_item *item, int movable, int frozen);
static void caldav_brief(struct ce_item *item);

/*
 * Reads the whole text of one object as a record.
 *
 * id and etag are the server's name and version of the object; etag may be
 * NULL.  ENOENT tells that the object holds no event (a task or a memo, or
 * one that is cancelled), EINVAL that it cannot be read or is over the limit
 * of a calendar file, EMSGSIZE that a name or a part is too long to keep.
 * On failure *item is NULL.
 */
int
cd_item_read(
	const char *text,
	size_t length,
	const char *id,
	const char *etag,
	const struct cd_self *self,
	struct ce_item **item)
{
	struct caldav_people people;
	struct caldav_parts parts;
	struct ce_group **groups;
	const struct ce_group *group;
	const char *uid;
	const char *other;
	struct ce_ics *ics;
	struct ce_item *made;
	struct ce_part *master;
	const struct ce_line *turn_line;
	const struct ce_line *rule_line;
	const struct ce_line *date_line;
	size_t group_count;
	size_t series_groups;
	size_t length_of;
	size_t at;
	int several;
	int movable;
	int brief;
	int frozen;
	int whole;
	int differs;
	int error;

	/* Refuses missing arguments and empties the output. */
	if (item == NULL)
		return EINVAL;
	*item = NULL;
	if (text == NULL || id == NULL || self == NULL || id[0] == '\0')
		return EINVAL;
	if (self->count != 0 && self->mails == NULL)
		return EINVAL;

	/* The id and the version must fit in a record. */
	length_of = strlen(id);
	if (length_of > CE_ITEM_ID_MAX)
		return EMSGSIZE;
	if (etag != NULL) {
		length_of = strlen(etag);
		if (length_of > CE_ITEM_ETAG_MAX)
			return EMSGSIZE;
	}

	/* An object over the limit of a calendar file, or not UTF-8, is not read. */
	if (length > CE_ICS_MAX)
		return EINVAL;
	error = caldav_utf8(text, length);
	if (error != 0)
		return error;

	/* Reads the object as a file is read; one with a part that never ends is broken. */
	ics = NULL;
	error = ce_ics_read(text, length, &ics);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	whole = ce_ics_whole(ics);
	if (whole == 0) {
		ce_ics_free(ics);
		return EINVAL;
	}

	memset(&parts, 0, sizeof(parts));
	memset(&people, 0, sizeof(people));
	people.self = self;
	groups = NULL;
	group_count = 0;
	made = NULL;

	/* The components in order, and the series they make. */
	error = caldav_collect(ics, &parts);
	if (error != 0)
		goto done;
	error = ce_ics_groups(ics, &groups, &group_count);
	if (error != 0)
		goto done;

	/* The object's first series of events; a memo is none. */
	group = NULL;
	for (at = 0; at < group_count; at++) {
		if (groups[at]->memo == 0) {
			group = groups[at];
			break;
		}
	}

	if (group == NULL) {
		error = caldav_nothing(&parts);
		goto done;
	}

	/* The component the series was made from. */
	if (group->master->source == 0 || group->master->source > parts.count) {
		error = EINVAL;
		goto done;
	}
	master = parts.list[group->master->source - 1];
	uid = caldav_uid(master);

	/* Counts the series of the same event, and looks for one of another. */
	several = 0;
	series_groups = 0;
	for (at = 0; at < parts.count; at++) {
		differs = strcmp(ce_part_name(parts.list[at]), "VEVENT");
		if (differs != 0)
			continue;
		other = caldav_uid(parts.list[at]);
		differs = strcmp(other, uid);
		if (differs != 0)
			several = 1;
	}
	for (at = 0; at < group_count; at++) {
		if (groups[at]->memo != 0)
			continue;
		differs = 1;
		if (groups[at]->master->uid != NULL && group->master->uid != NULL)
			differs = strcmp(groups[at]->master->uid, group->master->uid);
		if (differs == 0)
			series_groups++;
	}

	/* The record's event is the master of the series. */
	made = ce_item_new();
	if (made == NULL) {
		error = ENOMEM;
		goto done;
	}
	error = caldav_master(made, group, id, etag, &movable);
	if (error != 0)
		goto done;

	/* A series repeats by the lines of its master; a single turn does not. */
	turn_line = ce_line_next(master, "RECURRENCE-ID", NULL);
	rule_line = ce_line_next(master, "RRULE", NULL);
	date_line = ce_line_next(master, "RDATE", NULL);
	made->kind = CE_ITEM_ONE;
	if (turn_line == NULL && (rule_line != NULL || date_line != NULL))
		made->kind = CE_ITEM_SERIES;
	if (made->kind == CE_ITEM_SERIES) {
		error = caldav_rules(made, master);
		if (error != 0)
			goto done;
	}

	/* Turns that show only as series of their own are not all in the record. */
	if (series_groups > 1)
		made->partly = 1;

	/* The people of the master first, then of the other turns of the same event. */
	error = caldav_people_read(&people, made->event, master);
	for (at = 0; error == 0 && at < parts.count; at++) {
		if (parts.list[at] == master)
			continue;
		differs = strcmp(ce_part_name(parts.list[at]), "VEVENT");
		if (differs != 0)
			continue;
		other = caldav_uid(parts.list[at]);
		differs = strcmp(other, uid);
		if (differs != 0)
			continue;
		error = caldav_people_read(&people, made->event, parts.list[at]);
	}
	if (error != 0)
		goto done;

	/* Writing back an object of two events would touch the other one. */
	brief = 0;
	if (length > CE_ITEM_RAW_MAX)
		brief = 1;
	frozen = 0;
	if (several != 0 || brief != 0)
		frozen = 1;
	caldav_abilities(&people, made, movable, frozen);

	/* The text stays as it came, when it fits and holds one event. */
	if (brief == 0 && several == 0) {
		made->raw = malloc(length + 1);
		if (made->raw == NULL) {
			error = ENOMEM;
			goto done;
		}
		memcpy(made->raw, text, length);
		made->raw[length] = '\0';
	} else if (made->kind == CE_ITEM_SERIES) {
		made->partly = 1;
	}
	if (brief != 0)
		caldav_brief(made);

done:
	ce_groups_free(groups, group_count);
	ce_ics_free(ics);
	free(parts.list);
	if (error != 0) {
		ce_item_free(made);
		return error;
	}

	/* Succeeded: the caller owns the record. */
	*item = made;
	return 0;
}

/* Checks that the text is UTF-8, as a record holds it. */
static int
caldav_utf8(
	const char *text,
	size_t length)
{
	const unsigned char *bytes;
	uint32_t value;
	uint32_t least;
	size_t more;
	size_t i;
	size_t k;

	/* Walks the characters. */
	bytes = (const unsigned char *)text;
	for (i = 0; i < length; i += more + 1) {
		/* The first byte tells how many follow and the smallest value allowed. */
		if (bytes[i] < 0x80U) {
			more = 0;
			continue;
		}
		if (bytes[i] >= 0xc2U && bytes[i] <= 0xdfU) {
			more = 1;
			value = bytes[i] & 0x1fU;
			least = 0x80U;
		} else if (bytes[i] >= 0xe0U && bytes[i] <= 0xefU) {
			more = 2;
			value = bytes[i] & 0x0fU;
			least = 0x800U;
		} else if (bytes[i] >= 0xf0U && bytes[i] <= 0xf4U) {
			more = 3;
			value = bytes[i] & 0x07U;
			least = 0x10000U;
		} else {
			return EINVAL;
		}

		/* Gathers the continuation bytes, all of them inside the text. */
		if (more >= length - i)
			return EINVAL;
		for (k = 1; k <= more; k++) {
			if ((bytes[i + k] & 0xc0U) != 0x80U)
				return EINVAL;
			value = (value << 6) | (bytes[i + k] & 0x3fU);
		}

		/* Refuses a longer spelling than needed, a surrogate and a value past the last one. */
		if (value < least || value > 0x10ffffU)
			return EINVAL;
		if (value >= 0xd800U && value <= 0xdfffU)
			return EINVAL;
	}

	/* Succeeded: it is UTF-8. */
	return 0;
}

/*
 * Lists the events and memos of an object in the order the reader of files
 * counts them: the children of each VCALENDAR, or a component alone at the top.
 */
static int
caldav_collect(
	struct ce_ics *ics,
	struct caldav_parts *parts)
{
	struct ce_part *root;
	struct ce_part *top;
	struct ce_part *part;
	int differs;
	int error;

	/* Looks at each component at the top, and inside a calendar. */
	root = ce_ics_root(ics);
	for (top = ce_part_next(root, NULL, NULL); top != NULL; top = ce_part_next(root, NULL, top)) {
		differs = strcmp(ce_part_name(top), "VCALENDAR");
		if (differs != 0) {
			error = caldav_collect_one(parts, top);
			if (error != 0)
				return error;
			continue;
		}
		for (part = ce_part_next(top, NULL, NULL); part != NULL; part = ce_part_next(top, NULL, part)) {
			error = caldav_collect_one(parts, part);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the components are listed. */
	return 0;
}

/* Adds a component to the list when it is an event or a memo. */
static int
caldav_collect_one(
	struct caldav_parts *parts,
	struct ce_part *part)
{
	struct ce_part **grown;
	const char *name;
	size_t room;
	int event;
	int memo;

	/* Passes over time zones and anything else. */
	name = ce_part_name(part);
	event = strcmp(name, "VEVENT");
	memo = strcmp(name, "VJOURNAL");
	if (event != 0 && memo != 0)
		return 0;

	/* Grows the list by doubling. */
	if (parts->count == parts->room) {
		room = parts->room * 2 + 8;
		grown = realloc(parts->list, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		parts->list = grown;
		parts->room = room;
	}
	parts->list[parts->count] = part;
	parts->count++;

	/* Succeeded: the component is listed. */
	return 0;
}

/*
 * Tells why no series was made: there is no event, or it is cancelled
 * (ENOENT), or the event cannot be read (EINVAL).
 */
static int
caldav_nothing(
	const struct caldav_parts *parts)
{
	struct ce_line *line;
	const char *value;
	size_t at;
	int events;
	int differs;

	/* Looks for events, and for a cancelled one among them. */
	events = 0;
	for (at = 0; at < parts->count; at++) {
		differs = strcmp(ce_part_name(parts->list[at]), "VEVENT");
		if (differs != 0)
			continue;
		events = 1;
		line = ce_line_next(parts->list[at], "STATUS", NULL);
		if (line == NULL)
			continue;
		value = ce_line_value(line);
		if (value == NULL)
			return ENOMEM;
		differs = strcasecmp(value, "CANCELLED");
		if (differs == 0)
			return ENOENT;
	}

	/* An object without an event has nothing for Calendar. */
	if (events == 0)
		return ENOENT;

	/* An event without a readable start is broken. */
	return EINVAL;
}

/* Gives the UID line of a component, "" when it has none. */
static const char *
caldav_uid(
	struct ce_part *part)
{
	struct ce_line *line;
	const char *value;

	/* The value as it stands, which is what ties the turns of one event. */
	line = ce_line_next(part, "UID", NULL);
	if (line == NULL)
		return "";
	value = ce_line_value(line);
	if (value == NULL)
		return "";

	/* The UID. */
	return value;
}

/*
 * Puts a copy of the series' master into the record, with the server's names.
 * *movable tells whether its times can be moved at all.
 */
static int
caldav_master(
	struct ce_item *item,
	const struct ce_group *group,
	const char *id,
	const char *etag,
	int *movable)
{
	struct ce_event *event;
	unsigned kept;
	unsigned at;
	int unknown_start;
	int unknown_end;
	int error;

	/* Copies the event before letting the empty one go. */
	event = NULL;
	error = ce_event_copy(group->master, &event);
	if (error != 0)
		return error;
	ce_event_free(item->event);
	item->event = event;
	error = ce_event_text(&event->id, id);
	if (error != 0)
		return error;
	error = ce_event_text(&event->etag, etag);
	if (error != 0)
		return error;

	/* A time in a zone nobody knows, or an end that cannot be read, is not moved. */
	unknown_start = caldav_unknown_zone(&event->start);
	unknown_end = caldav_unknown_zone(&event->end);
	*movable = 1;
	if (unknown_start != 0 || unknown_end != 0 || (event->marks & CE_END_UNREAD) != 0)
		*movable = 0;

	/* A zone the object defines lives only as long as the series. */
	caldav_detach(group, &event->start);
	caldav_detach(group, &event->end);

	/* An event that tells no alarm rings nothing. */
	if ((event->marks & CE_ALARM_UNWRITTEN) != 0) {
		event->marks &= ~CE_ALARM_UNWRITTEN;
		event->marks |= CE_ALARM_NONE;
	}

	/* Alarms further from the start than a record holds are left out. */
	kept = 0;
	for (at = 0; at < event->alarm_count; at++) {
		if (event->alarms[at] < -CE_ALARM_FAR || event->alarms[at] > CE_ALARM_FAR)
			continue;
		event->alarms[kept] = event->alarms[at];
		kept++;
	}
	event->alarm_count = kept;

	/* Succeeded: the record holds the master. */
	return 0;
}

/* Leaves a time in a zone only the series defines with its name and moment. */
static void
caldav_detach(
	const struct ce_group *group,
	struct ce_when *when)
{
	const struct ce_zone_set *set;
	size_t at;

	/* A series without zones of its own has none to leave. */
	set = group->zones;
	if (set == NULL || when->zone == NULL)
		return;

	/* The moment was counted from the zone before. */
	for (at = 0; at < set->count; at++) {
		if (when->zone == set->zones[at]) {
			when->zone = NULL;
			return;
		}
	}
}

/* Tells whether a time names a zone nobody knows, not even the object. */
static int
caldav_unknown_zone(
	const struct ce_when *when)
{
	/* A day and a time on the reader's clock name none. */
	if (when->all_day != 0 || when->zone_name[0] == '\0')
		return 0;
	if (when->zone != NULL)
		return 0;

	/* The name stands for nothing here. */
	return 1;
}

/*
 * Keeps the lines of the repetition of the master: each line whole, its
 * folding undone, so that its parameters stay as they came.  The component is
 * copied alone into a calendar of its own to find its text.
 */
static int
caldav_rules(
	struct ce_item *item,
	struct ce_part *part)
{
	static const char empty[] = "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n";
	struct ce_ics *scratch;
	struct ce_part *root;
	struct ce_part *calendar;
	char *text;
	size_t length;
	int error;

	/* A calendar with nothing but the master. */
	scratch = NULL;
	error = ce_ics_read(empty, sizeof(empty) - 1, &scratch);
	if (error != 0)
		return error;
	root = ce_ics_root(scratch);
	calendar = ce_part_next(root, "VCALENDAR", NULL);
	error = ce_part_copy(calendar, part, NULL);
	if (error != 0) {
		ce_ics_free(scratch);
		if (error == ENOMEM)
			return ENOMEM;
		return EINVAL;
	}

	/* Its text, byte for byte. */
	text = NULL;
	length = 0;
	error = ce_ics_write(scratch, &text, &length);
	ce_ics_free(scratch);
	if (error != 0)
		return error;

	/* The rules first, so that they are kept when there are too many lines. */
	item->rules = calloc(CE_ITEM_RULES_MAX, sizeof(*item->rules));
	if (item->rules == NULL) {
		free(text);
		return ENOMEM;
	}
	error = caldav_rule_lines(item, text, length, 1);
	if (error == 0)
		error = caldav_rule_lines(item, text, length, 0);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the lines are kept. */
	return 0;
}

/* Walks the unfolded lines of the calendar and takes the master's own ones. */
static int
caldav_rule_lines(
	struct ce_item *item,
	const char *text,
	size_t length,
	int rules_only)
{
	char *line;
	size_t at;
	size_t used;
	unsigned depth;
	int is_begin;
	int is_end;
	int error;

	/* No line is longer than the text. */
	line = malloc(length + 1);
	if (line == NULL)
		return ENOMEM;

	/* One logical line at a time; a space or a tab carries it on. */
	at = 0;
	depth = 0;
	error = 0;
	while (error == 0 && at < length) {
		used = 0;
		for (;;) {
			while (at < length && text[at] != '\n') {
				line[used] = text[at];
				used++;
				at++;
			}
			if (at < length)
				at++;
			if (used > 0 && line[used - 1] == '\r')
				used--;
			if (at >= length || (text[at] != ' ' && text[at] != '\t'))
				break;
			at++;
		}
		line[used] = '\0';

		/* The master's own lines are inside the calendar and the event only. */
		is_begin = strncasecmp(line, "BEGIN:", 6);
		is_end = strncasecmp(line, "END:", 4);
		if (is_begin == 0) {
			depth++;
		} else if (is_end == 0) {
			if (depth > 0)
				depth--;
		} else if (depth == 2) {
			error = caldav_rule_line(item, line, rules_only);
		}
	}
	free(line);
	if (error != 0)
		return error;

	/* Succeeded: every line was looked at. */
	return 0;
}

/*
 * Keeps a line when it is one of the repetition: RRULE in the first round,
 * the dates in the second.  A line a record cannot hold leaves the series
 * told in part.
 */
static int
caldav_rule_line(
	struct ce_item *item,
	const char *line,
	int rules_only)
{
	static const char *const names[] = { "RRULE", "RDATE", "EXDATE", "EXRULE" };
	const unsigned char *byte;
	char *copy;
	size_t name_length;
	size_t length;
	size_t at;
	size_t k;
	int differs;

	/* RRULE is names[0]; the others are taken in the second round. */
	for (at = 0; at < sizeof(names) / sizeof(names[0]); at++) {
		name_length = strlen(names[at]);
		differs = strncasecmp(line, names[at], name_length);
		if (differs != 0)
			continue;
		if (line[name_length] != ':' && line[name_length] != ';')
			continue;
		break;
	}
	if (at == sizeof(names) / sizeof(names[0]))
		return 0;
	if ((at == 0) != (rules_only != 0))
		return 0;

	/* A line with a control, or too long or one too many, is not kept. */
	length = strlen(line);
	if (length > CE_ITEM_RULE_MAX || item->rule_count >= CE_ITEM_RULES_MAX) {
		item->partly = 1;
		return 0;
	}
	for (byte = (const unsigned char *)line; *byte != '\0'; byte++) {
		if (*byte < 0x20 || *byte == 0x7f) {
			item->partly = 1;
			return 0;
		}
	}

	/* The name is written in capitals, the rest as it came. */
	copy = strdup(line);
	if (copy == NULL)
		return ENOMEM;
	for (k = 0; k < name_length; k++)
		copy[k] = names[at][k];
	item->rules[item->rule_count] = copy;
	item->rule_count++;

	/* Succeeded: the line is kept. */
	return 0;
}

/*
 * Reads who is in one component.  The organizer's line decides who hosts; one
 * line of a person who is not the user makes it a meeting with others.
 */
static int
caldav_people_read(
	struct caldav_people *people,
	struct ce_event *event,
	struct ce_part *part)
{
	struct ce_line *line;
	const char *value;
	const char *name;
	int organizer;
	int mine;
	int error;

	/* The organizer first, then each attendee. */
	for (organizer = 1; organizer >= 0; organizer--) {
		name = "ATTENDEE";
		if (organizer != 0)
			name = "ORGANIZER";
		for (line = ce_line_next(part, name, NULL); line != NULL; line = ce_line_next(part, name, line)) {
			value = ce_line_value(line);
			if (value == NULL)
				return ENOMEM;
			mine = caldav_is_self(people->self, value);
			if (organizer != 0 && people->organizer_found == 0) {
				people->organizer_found = 1;
				people->organizer_self = mine;
				people->organizer_client = caldav_agent_client(line);
			}
			if (mine == 0) {
				people->others = 1;
				continue;
			}

			/* The user's own answer is what the user's attendee line says. */
			if (organizer == 0 && people->own_row == 0) {
				people->own_row = 1;
				people->own_answer = caldav_partstat(line);
			}

			/* The record's master tells which of the people is the user. */
			error = caldav_own_person(event, line, value, organizer);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the component's people are read. */
	return 0;
}

/*
 * Marks the user among the master's people, or adds the user when only a
 * changed turn names them: the application finds the user in the turns by
 * the mails the record marks.
 */
static int
caldav_own_person(
	struct ce_event *event,
	struct ce_line *line,
	const char *value,
	int host)
{
	struct ce_person *grown;
	struct ce_person *person;
	const char *mail;
	const char *held;
	char name[CALDAV_PARAMETER_ROOM];
	size_t at;
	size_t drop;
	int found;
	int differs;
	int error;

	/* Marks every one of the same address. */
	mail = caldav_address(value);
	found = 0;
	for (at = 0; at < event->person_count; at++) {
		if (event->people[at].mail == NULL)
			continue;
		held = caldav_address(event->people[at].mail);
		differs = strcasecmp(held, mail);
		if (differs != 0)
			continue;
		event->people[at].self = 1;
		found = 1;
	}
	if (found != 0)
		return 0;

	/* A full list makes room by leaving out one who is neither the user nor the host. */
	if (event->person_count >= CE_PEOPLE_MAX) {
		drop = event->person_count;
		for (at = event->person_count; at > 0; at--) {
			person = &event->people[at - 1];
			if (person->self == 0 && person->host == 0) {
				drop = at - 1;
				break;
			}
		}
		if (drop == event->person_count)
			return 0;
		free(event->people[drop].name);
		free(event->people[drop].mail);
		memmove(&event->people[drop], &event->people[drop + 1], (event->person_count - drop - 1) * sizeof(*event->people));
		event->person_count--;
	}

	/* Adds the user as the line names them. */
	grown = realloc(event->people, (event->person_count + 1) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	event->people = grown;
	person = &event->people[event->person_count];
	memset(person, 0, sizeof(*person));
	person->self = 1;
	person->host = host;
	person->answer = caldav_partstat(line);
	if (host != 0 && person->answer == CE_ANSWER_NONE)
		person->answer = CE_ANSWER_HOST;
	event->person_count++;
	event->people_all++;
	error = ce_event_text(&person->mail, mail);
	if (error != 0)
		return error;
	error = ce_line_parameter(line, "CN", name, sizeof(name));
	if (error != 0)
		name[0] = '\0';
	error = ce_event_text(&person->name, name);
	if (error != 0)
		return error;

	/* Succeeded: the user is among the people. */
	return 0;
}

/* The mail address of a calendar user address: what follows "mailto:". */
static const char *
caldav_address(
	const char *value)
{
	int differs;

	/* Another kind of address is kept whole. */
	differs = strncasecmp(value, "mailto:", 7);
	if (differs != 0)
		return value;

	/* The address behind the scheme. */
	return value + 7;
}

/* Tells whether a calendar user address is one of the user's. */
static int
caldav_is_self(
	const struct cd_self *self,
	const char *value)
{
	const char *mail;
	size_t at;
	int differs;

	/* Compares without regard to the letters' case. */
	mail = caldav_address(value);
	for (at = 0; at < self->count; at++) {
		differs = strcasecmp(mail, self->mails[at]);
		if (differs == 0)
			return 1;
	}

	/* Another person. */
	return 0;
}

/* Gives the answer an attendee line tells. */
static unsigned
caldav_partstat(
	struct ce_line *line)
{
	char value[CALDAV_PARAMETER_ROOM];
	int error;
	int differs;

	/* A line without the parameter has not answered. */
	error = ce_line_parameter(line, "PARTSTAT", value, sizeof(value));
	if (error != 0)
		return CE_ANSWER_NONE;

	differs = strcasecmp(value, "ACCEPTED");
	if (differs == 0)
		return CE_ANSWER_YES;
	differs = strcasecmp(value, "TENTATIVE");
	if (differs == 0)
		return CE_ANSWER_MAYBE;
	differs = strcasecmp(value, "DECLINED");
	if (differs == 0)
		return CE_ANSWER_NO;

	/* NEEDS-ACTION and the others are no answer. */
	return CE_ANSWER_NONE;
}

/* Tells whether an organizer's line has the client or nobody send the messages. */
static int
caldav_agent_client(
	struct ce_line *line)
{
	char value[CALDAV_PARAMETER_ROOM];
	int error;
	int differs;

	/* Without the parameter the server sends them. */
	error = ce_line_parameter(line, "SCHEDULE-AGENT", value, sizeof(value));
	if (error != 0)
		return 0;

	differs = strcasecmp(value, "CLIENT");
	if (differs == 0)
		return 1;
	differs = strcasecmp(value, "NONE");
	if (differs == 0)
		return 1;

	/* SERVER, or a value nobody knows. */
	return 0;
}

/*
 * Sets the user's answer, what may be done and whom a change tells.  frozen
 * allows nothing: the object cannot be written back.
 */
static void
caldav_abilities(
	const struct caldav_people *people,
	struct ce_item *item,
	int movable,
	int frozen)
{
	struct ce_event *event;
	unsigned own;
	unsigned can;
	unsigned tells;
	int host;

	/* Without an organizer no server sends anything, and the event is the user's. */
	event = item->event;
	host = 1;
	if (people->organizer_found != 0 && people->organizer_self == 0)
		host = 0;
	own = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;

	/* The answer: nobody else means nothing was answered. */
	event->answer = CE_ANSWER_NONE;
	if (people->others != 0) {
		if (people->organizer_found != 0 && people->organizer_self != 0)
			event->answer = CE_ANSWER_HOST;
		else if (people->own_row != 0)
			event->answer = people->own_answer;
	}

	/* What may be done, and whom it tells. */
	tells = 0;
	if (people->others == 0) {
		can = own | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
	} else if (host != 0) {
		can = own | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
		if (people->self->scheduling != 0 && people->organizer_found != 0) {
			can = own;
			tells = CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM;
		}
	} else if (people->self->scheduling != 0 && people->organizer_client == 0) {
		/* Removing one turn would always tell the organizer of a decline. */
		can = CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET;
		if (people->own_row != 0)
			can |= CE_CAN_ANSWER;
		tells = CE_TELLS_DELETE;
	} else {
		can = CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
	}

	/* A time that cannot be moved at all stays, whoever asks. */
	if (movable == 0)
		can &= ~CE_CAN_WHEN;
	if (frozen != 0)
		can = 0;
	event->can = can;
	event->marks &= ~(CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM);
	event->marks |= tells;
}

/*
 * Leaves of an object too large to keep only its title and times; the notes,
 * the place, the people and the alarms stay with the server.
 */
static void
caldav_brief(
	struct ce_item *item)
{
	struct ce_event *event;
	size_t at;

	event = item->event;
	free(event->place);
	event->place = NULL;
	free(event->notes);
	event->notes = NULL;
	free(event->link);
	event->link = NULL;
	for (at = 0; at < event->person_count; at++) {
		free(event->people[at].name);
		free(event->people[at].mail);
	}
	free(event->people);
	event->people = NULL;
	event->person_count = 0;
	event->people_all = 0;

	/* No alarm rings for an event whose details are not here. */
	event->alarm_count = 0;
	event->marks &= ~(CE_ALARM_DEFAULT | CE_NOTES_CUT | CE_NOTES_RICH);
	event->marks |= CE_ALARM_NONE;
}
