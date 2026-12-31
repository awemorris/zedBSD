/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The iCalendar form of Calendar core's events (event.h).
 *
 * Reading gathers the VEVENT and VJOURNAL components of a file into groups by
 * UID.  Writing puts into a component only the lines whose values differ
 * between the group as it was read and the group as it should be, so every
 * other line of the file keeps its bytes.  Each event remembers which
 * component it came from.
 */

#include "event.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Seconds in a day. */
#define CE_DAY_SECONDS 86400

/* The longest value of one line a list is built into. */
#define CE_VALUE_ROOM 24

/* One component as read, before the grouping. */
struct ce_record {
	struct ce_part *part;
	struct ce_event *event;
	char rid_value[CE_ZONE_NAME_ROOM];
	char rid_zone[CE_ZONE_NAME_ROOM];
	int has_rid;
	int cancelled;
	int strange;
	int memo;
	int taken;
};

/* The state of one write into a file. */
struct ce_writing {
	struct ce_ics *ics;
	struct ce_part *calendar;
	struct ce_part **parts;
	size_t part_count;
	int64_t stamp;
};

static int ce_parts_collect(struct ce_ics *ics, struct ce_part ***parts, size_t *count);
static struct ce_part *ce_calendar_of(struct ce_ics *ics);
static int ce_digits(const char *text, size_t count, int *number);
static int ce_time_parse(const char *text, size_t length, struct ce_time *clock, int *is_date, int *is_utc);
static int ce_offset_parse(const char *text, int *offset);
static int ce_duration_parse(const char *text, int64_t *days, int64_t *seconds);
static const char *ce_first_value(struct ce_part *part, const char *name);
static const struct ce_zone *ce_zone_of_file(struct ce_ics *ics, struct ce_zone_set *set, const char *name);
static int ce_zone_build(struct ce_ics *ics, const char *name, struct ce_zone **zone);
static void ce_when_named(struct ce_ics *ics, struct ce_zone_set *set, struct ce_when *when, const char *tzid);
static int ce_when_read(struct ce_ics *ics, struct ce_zone_set *set, struct ce_line *line, struct ce_when *when);
static int ce_text_field(struct ce_part *part, const char *name, char **field, size_t most, int *cut);
static void ce_alarms_read(struct ce_part *part, struct ce_event *event);
static int ce_people_read(struct ce_part *part, struct ce_event *event);
static int ce_event_read(struct ce_ics *ics, struct ce_zone_set *set, struct ce_part *part, struct ce_record *record);
static int ce_series_clock(struct ce_ics *ics, struct ce_zone_set *set, const struct ce_when *start, const char *value, size_t length, const char *tzid, struct ce_time *clock);
static int ce_group_read(struct ce_ics *ics, struct ce_zone_set *set, struct ce_record *records, size_t count, size_t at, struct ce_group **group);
static void ce_stamp_text(int64_t stamp, char *text, size_t room);
static void ce_value_of(const struct ce_when *when, int z, char *text, size_t room);
static void ce_params_of(const struct ce_when *when, char *text, size_t room);
static int ce_when_kind_same(const struct ce_when *a, const struct ce_when *b);
static int ce_when_same(const struct ce_when *a, const struct ce_when *b);
static int ce_zone_component_need(struct ce_writing *writing, const struct ce_when *when);
static int ce_line_put(struct ce_part *part, const char *name, const char *value);
static void ce_lines_remove(struct ce_part *part, const char *name);
static int ce_text_put(struct ce_part *part, const char *name, const char *text, int keep_empty);
static int ce_time_put(struct ce_writing *writing, struct ce_part *part, const char *name, const struct ce_when *before, const struct ce_when *after);
static int ce_end_put(struct ce_writing *writing, struct ce_part *part, const struct ce_when *before, const struct ce_when *start, const struct ce_when *end);
static int ce_alarms_put(struct ce_part *part, const struct ce_event *after);
static int ce_stamps_put(struct ce_writing *writing, struct ce_part *part, int count_sequence);
static int ce_event_write(struct ce_writing *writing, struct ce_part *part, const struct ce_event *before, const struct ce_event *after, int memo, int rules_changed);
static int ce_rules_write(struct ce_part *part, const struct ce_group *before, const struct ce_group *after);
static int ce_dates_write(struct ce_writing *writing, struct ce_part *part, const char *property, const struct ce_group *before, const struct ce_group *after);
static int ce_rid_put(struct ce_writing *writing, struct ce_part *part, const struct ce_when *start, const char *name);
static int ce_group_write(struct ce_writing *writing, const struct ce_group *before, const struct ce_group *after);
static int ce_writing_begin(struct ce_writing *writing, struct ce_ics *ics, int64_t stamp);
static void ce_writing_end(struct ce_writing *writing);
static int ce_names_of(const struct ce_group *group, int exdate, char (**names)[CE_NAME_ROOM], size_t *count);
static int ce_current_find(struct ce_ics *ics, const struct ce_group *before, struct ce_group ***groups, size_t *count, struct ce_group **current);
static int ce_after_translate(const struct ce_group *before, const struct ce_group *current, const struct ce_group *after, struct ce_group **translated);

/*
 * Reads the events of a file into groups, one per UID, in the order of the
 * file.
 */
int
ce_ics_groups(
	struct ce_ics *ics,
	struct ce_group ***groups,
	size_t *count)
{
	struct ce_zone_set *set;
	struct ce_record *records;
	struct ce_part **parts;
	struct ce_group **list;
	struct ce_group *group;
	size_t part_count;
	size_t record_count;
	size_t made;
	size_t i;
	size_t j;
	int has_master;
	int error;

	/* Refuses missing arguments. */
	if (groups == NULL || count == NULL)
		return EINVAL;
	*groups = NULL;
	*count = 0;
	if (ics == NULL)
		return EINVAL;

	error = ce_parts_collect(ics, &parts, &part_count);
	if (error != 0)
		return error;
	set = calloc(1, sizeof(*set));
	records = calloc(part_count + 1, sizeof(*records));
	list = calloc(part_count + 1, sizeof(*list));
	if (set == NULL || records == NULL || list == NULL) {
		free(set);
		free(records);
		free(list);
		free(parts);
		return ENOMEM;
	}
	set->holders = 1;

	/* Reads every component; one without a readable start is left alone. */
	record_count = 0;
	for (i = 0; error == 0 && i < part_count; i++) {
		records[record_count].part = parts[i];
		error = ce_event_read(ics, set, parts[i], &records[record_count]);
		if (error == 0) {
			records[record_count].event->source = (unsigned)(i + 1);
			record_count++;
		} else if (error == EINVAL) {
			error = 0;
		}
	}

	/* A component without RECURRENCE-ID heads a group; an orphan heads its own. */
	made = 0;
	for (i = 0; error == 0 && i < record_count; i++) {
		if (records[i].taken != 0)
			continue;
		has_master = 0;
		if (records[i].has_rid != 0 && records[i].event->uid != NULL && records[i].event->uid[0] != '\0') {
			for (j = 0; j < record_count; j++) {
				if (records[j].has_rid == 0 && records[j].memo == records[i].memo &&
				    records[j].event->uid != NULL && strcmp(records[j].event->uid, records[i].event->uid) == 0)
					has_master = 1;
			}
		}
		if (has_master != 0 || records[i].cancelled != 0)
			continue;

		group = NULL;
		error = ce_group_read(ics, set, records, record_count, i, &group);
		if (error == 0 && group != NULL) {
			if (made >= CE_GROUP_MAX) {
				ce_group_free(group);
				error = EMSGSIZE;
			} else {
				list[made] = group;
				made++;
			}
		}
	}

	for (i = 0; i < record_count; i++)
		ce_event_free(records[i].event);
	free(records);
	free(parts);
	ce_zone_set_release(set);

	if (error != 0) {
		ce_groups_free(list, made);
		return error;
	}

	/* Succeeded: the groups are the caller's. */
	*groups = list;
	*count = made;
	return 0;
}

/*
 * Releases the groups a file was read into.
 */
void
ce_groups_free(
	struct ce_group **groups,
	size_t count)
{
	size_t i;

	if (groups == NULL)
		return;
	for (i = 0; i < count; i++)
		ce_group_free(groups[i]);
	free(groups);
}

/*
 * Writes into a file what differs between before and after; a NULL after
 * takes the group out.  ESTALE says the file no longer holds before.
 */
int
ce_ics_apply(
	struct ce_ics *ics,
	const struct ce_group *before,
	const struct ce_group *after,
	int64_t stamp)
{
	struct ce_writing writing;
	struct ce_group **groups;
	struct ce_group *current;
	struct ce_group *translated;
	size_t count;
	int whole;
	int error;

	if (ics == NULL || before == NULL || before->master == NULL)
		return EINVAL;
	whole = ce_ics_whole(ics);
	if (whole == 0)
		return ENOTSUP;

	error = ce_current_find(ics, before, &groups, &count, &current);
	if (error != 0)
		return error;
	translated = NULL;
	if (after != NULL) {
		error = ce_after_translate(before, current, after, &translated);
		if (error != 0) {
			ce_groups_free(groups, count);
			return error;
		}
	}

	error = ce_writing_begin(&writing, ics, stamp);
	if (error == 0) {
		error = ce_group_write(&writing, current, translated);
		ce_writing_end(&writing);
	}
	ce_group_free(translated);
	ce_groups_free(groups, count);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the change. */
	return 0;
}

/*
 * Makes a file of its own for a group.
 */
int
ce_ics_new(
	const struct ce_group *group,
	int64_t stamp,
	struct ce_ics **ics)
{
	static const char event_form[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Keiland//Calendar//EN\r\nBEGIN:VEVENT\r\nUID:x\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char memo_form[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Keiland//Calendar//EN\r\nBEGIN:VJOURNAL\r\nUID:x\r\nEND:VJOURNAL\r\nEND:VCALENDAR\r\n";
	struct ce_writing writing;
	struct ce_group *base;
	struct ce_group *plain;
	struct ce_group **groups;
	struct ce_group *current;
	struct ce_ics *doc;
	const char *form;
	size_t count;
	size_t i;
	int error;

	if (group == NULL || group->master == NULL || ics == NULL)
		return EINVAL;
	*ics = NULL;

	form = group->memo != 0 ? memo_form : event_form;
	error = ce_ics_read(form, strlen(form), &doc);
	if (error != 0)
		return error;

	/* The master goes in first; the changed turns copy it afterwards. */
	base = ce_group_new();
	plain = NULL;
	groups = NULL;
	count = 0;
	error = base == NULL ? ENOMEM : ce_group_copy(group, &plain);
	if (error == 0) {
		while (plain->change_count != 0) {
			ce_event_free(plain->changes[plain->change_count - 1]);
			plain->change_count--;
		}
		if (plain->gone_source != NULL)
			memset(plain->gone_source, 0, plain->gone_count * sizeof(*plain->gone_source));
		base->memo = group->memo;
		base->master->source = 1;
		plain->master->source = 1;
		error = ce_event_text(&base->master->uid, "x");
	}
	if (error == 0)
		error = ce_writing_begin(&writing, doc, stamp);
	if (error == 0) {
		error = ce_group_write(&writing, base, plain);
		ce_writing_end(&writing);
	}

	/* The changed turns are added against the master just written. */
	if (error == 0 && group->change_count != 0) {
		error = ce_ics_groups(doc, &groups, &count);
		if (error == 0 && count != 1)
			error = ESTALE;
		if (error == 0) {
			current = groups[0];
			ce_group_free(plain);
			plain = NULL;
			error = ce_group_copy(group, &plain);
		}
		if (error == 0) {
			plain->master->source = current->master->source;
			if (plain->gone_source != NULL)
				memset(plain->gone_source, 0, plain->gone_count * sizeof(*plain->gone_source));
			for (i = 0; i < plain->change_count; i++)
				plain->changes[i]->source = 0;
			error = ce_writing_begin(&writing, doc, stamp);
		}
		if (error == 0) {
			error = ce_group_write(&writing, current, plain);
			ce_writing_end(&writing);
		}
	}

	ce_group_free(base);
	ce_group_free(plain);
	ce_groups_free(groups, count);
	if (error != 0) {
		ce_ics_free(doc);
		return error;
	}

	/* Succeeded: the file is the caller's. */
	*ics = doc;
	return 0;
}

/*
 * Makes the file of the later part of a parted series from the bytes of the
 * file the series is in, so what the group does not hold stays in both.  The
 * given file is not changed.
 */
int
ce_ics_split(
	struct ce_ics *ics,
	const struct ce_group *before,
	const struct ce_group *made,
	int64_t stamp,
	struct ce_ics **fresh)
{
	struct ce_writing writing;
	struct ce_group **groups;
	struct ce_group *current;
	struct ce_group *translated;
	struct ce_part **parts;
	struct ce_part *part;
	struct ce_part *next;
	struct ce_ics *doc;
	const char *name;
	unsigned char *ours;
	char *text;
	size_t length;
	size_t part_count;
	size_t count;
	size_t i;
	int error;

	if (ics == NULL || before == NULL || made == NULL || fresh == NULL)
		return EINVAL;
	*fresh = NULL;

	/* A copy of the file, byte for byte. */
	error = ce_ics_write(ics, &text, &length);
	if (error != 0)
		return error;
	error = ce_ics_read(text, length, &doc);
	free(text);
	if (error != 0)
		return error;

	groups = NULL;
	translated = NULL;
	parts = NULL;
	ours = NULL;
	count = 0;
	error = ce_current_find(doc, before, &groups, &count, &current);
	if (error == 0)
		error = ce_after_translate(before, current, made, &translated);
	if (error == 0)
		error = ce_parts_collect(doc, &parts, &part_count);
	if (error == 0) {
		ours = calloc(part_count + 1, 1);
		if (ours == NULL)
			error = ENOMEM;
	}

	/* Every event that is not of this series is taken out of the copy. */
	if (error == 0) {
		ours[current->master->source - 1] = 1;
		for (i = 0; i < current->change_count; i++)
			ours[current->changes[i]->source - 1] = 1;
		for (i = 0; i < current->gone_count; i++) {
			if (current->gone_source[i] != 0)
				ours[current->gone_source[i] - 1] = 1;
		}
		error = ce_writing_begin(&writing, doc, stamp);
	}
	if (error == 0) {
		for (i = 0; i < writing.part_count; i++) {
			if (ours[i] == 0) {
				ce_part_remove(writing.parts[i]);
				writing.parts[i] = NULL;
			}
		}
		for (part = ce_part_next(writing.calendar, NULL, NULL); part != NULL; part = next) {
			next = ce_part_next(writing.calendar, NULL, part);
			name = ce_part_name(part);
			if (strcmp(name, "VTIMEZONE") != 0 && strcmp(name, "VEVENT") != 0 && strcmp(name, "VJOURNAL") != 0)
				ce_part_remove(part);
		}
		error = ce_group_write(&writing, current, translated);
		ce_writing_end(&writing);
	}

	free(ours);
	free(parts);
	ce_group_free(translated);
	ce_groups_free(groups, count);
	if (error != 0) {
		ce_ics_free(doc);
		return error;
	}

	/* Succeeded: the new file is the caller's. */
	*fresh = doc;
	return 0;
}

/*
 * Gives the component of a group's master, in a file that still holds the
 * group (ESTALE when it does not).
 */
int
ce_ics_master(
	struct ce_ics *ics,
	const struct ce_group *group,
	struct ce_part **part)
{
	struct ce_group **groups;
	struct ce_group *current;
	struct ce_part **parts;
	size_t count;
	size_t part_count;
	int error;

	if (ics == NULL || group == NULL || group->master == NULL || part == NULL)
		return EINVAL;
	error = ce_current_find(ics, group, &groups, &count, &current);
	if (error != 0)
		return error;
	error = ce_parts_collect(ics, &parts, &part_count);
	if (error == 0) {
		*part = parts[current->master->source - 1];
		free(parts);
	}
	ce_groups_free(groups, count);
	if (error != 0)
		return error;

	/* Succeeded: the component. */
	return 0;
}

/*
 * Tells whether a file holds something beside a group's components and time
 * zones.
 */
int
ce_ics_foreign(
	struct ce_ics *ics,
	const struct ce_group *group)
{
	struct ce_part *calendar;
	struct ce_part *part;
	const char *uid;
	const char *other;
	const char *name;
	const char *kind;
	unsigned own;

	if (ics == NULL || group == NULL || group->master == NULL)
		return 0;
	uid = group->master->uid == NULL ? "" : group->master->uid;
	kind = group->memo != 0 ? "VJOURNAL" : "VEVENT";
	calendar = ce_calendar_of(ics);
	own = 0;
	for (part = ce_part_next(calendar, NULL, NULL); part != NULL; part = ce_part_next(calendar, NULL, part)) {
		name = ce_part_name(part);
		if (strcmp(name, "VTIMEZONE") == 0)
			continue;
		if (strcmp(name, kind) != 0)
			return 1;
		other = ce_first_value(part, "UID");
		if (uid[0] != '\0') {
			if (other == NULL || strcmp(other, uid) != 0)
				return 1;
		} else if (own != 0) {
			return 1;
		}
		own++;
	}

	return 0;
}

/* Tells whether a file holds nothing but time zones. */
int
ce_ics_empty(
	struct ce_ics *ics)
{
	struct ce_part *calendar;
	struct ce_part *part;

	if (ics == NULL)
		return 0;
	calendar = ce_calendar_of(ics);
	for (part = ce_part_next(calendar, NULL, NULL); part != NULL; part = ce_part_next(calendar, NULL, part)) {
		if (strcmp(ce_part_name(part), "VTIMEZONE") != 0)
			return 0;
	}

	return 1;
}

/* Lists the events and memos of a file in order. */
static int
ce_parts_collect(
	struct ce_ics *ics,
	struct ce_part ***parts,
	size_t *count)
{
	struct ce_part **list;
	struct ce_part **grown;
	struct ce_part *root;
	struct ce_part *top;
	struct ce_part *part;
	const char *name;
	size_t used;
	size_t room;
	int calendar;

	root = ce_ics_root(ics);
	list = NULL;
	used = 0;
	room = 0;

	/* An event may stand in a VCALENDAR or alone at the top. */
	for (top = ce_part_next(root, NULL, NULL); top != NULL; top = ce_part_next(root, NULL, top)) {
		calendar = strcmp(ce_part_name(top), "VCALENDAR") == 0;
		part = top;
		if (calendar != 0)
			part = ce_part_next(top, NULL, NULL);
		while (part != NULL) {
			name = ce_part_name(part);
			if (strcmp(name, "VEVENT") == 0 || strcmp(name, "VJOURNAL") == 0) {
				if (used == room) {
					room = room * 2 + 8;
					grown = realloc(list, room * sizeof(*grown));
					if (grown == NULL) {
						free(list);
						return ENOMEM;
					}
					list = grown;
				}
				list[used] = part;
				used++;
			}
			if (calendar == 0)
				break;
			part = ce_part_next(top, NULL, part);
		}
	}

	/* Succeeded: the list is the caller's. */
	*parts = list;
	*count = used;
	return 0;
}

/* Gives the VCALENDAR of a file, or its root when it has none. */
static struct ce_part *
ce_calendar_of(
	struct ce_ics *ics)
{
	struct ce_part *root;
	struct ce_part *calendar;

	root = ce_ics_root(ics);
	calendar = ce_part_next(root, "VCALENDAR", NULL);
	if (calendar == NULL)
		return root;

	/* Succeeded: the calendar. */
	return calendar;
}

/* Reads a fixed number of decimal digits. */
static int
ce_digits(
	const char *text,
	size_t count,
	int *number)
{
	size_t i;
	int value;

	value = 0;
	for (i = 0; i < count; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		value = value * 10 + (text[i] - '0');
	}

	/* Succeeded: the number. */
	*number = value;
	return 0;
}

/*
 * Reads a DATE or a DATE-TIME.  A time without seconds is taken at second 0
 * and a leap second as the second before it.
 */
static int
ce_time_parse(
	const char *text,
	size_t length,
	struct ce_time *clock,
	int *is_date,
	int *is_utc)
{
	size_t end;
	int error;

	memset(clock, 0, sizeof(*clock));
	*is_date = 0;
	*is_utc = 0;
	end = length;
	if (end > 0 && (text[end - 1] == 'Z' || text[end - 1] == 'z')) {
		*is_utc = 1;
		end--;
	}
	if (end != 8 && end != 13 && end != 15)
		return EINVAL;
	if (end == 8 && *is_utc != 0)
		return EINVAL;

	error = ce_digits(text, 4, &clock->year);
	if (error == 0)
		error = ce_digits(text + 4, 2, &clock->month);
	if (error == 0)
		error = ce_digits(text + 6, 2, &clock->day);
	if (error == 0 && end == 8)
		*is_date = 1;
	if (error == 0 && end != 8) {
		if (text[8] != 'T')
			return EINVAL;
		error = ce_digits(text + 9, 2, &clock->hour);
		if (error == 0)
			error = ce_digits(text + 11, 2, &clock->minute);
		if (error == 0 && end == 15)
			error = ce_digits(text + 13, 2, &clock->second);
	}
	if (error != 0)
		return error;
	if (clock->second == 60)
		clock->second = 59;
	if (ce_time_valid(clock) == 0)
		return EINVAL;

	/* Succeeded: the clock is read. */
	return 0;
}

/* Reads a UTC offset such as +0900 or -043000. */
static int
ce_offset_parse(
	const char *text,
	int *offset)
{
	size_t length;
	int hours;
	int minutes;
	int seconds;
	int error;

	length = strlen(text);
	if ((length != 5 && length != 7) || (text[0] != '+' && text[0] != '-'))
		return EINVAL;
	seconds = 0;
	error = ce_digits(text + 1, 2, &hours);
	if (error == 0)
		error = ce_digits(text + 3, 2, &minutes);
	if (error == 0 && length == 7)
		error = ce_digits(text + 5, 2, &seconds);
	if (error != 0)
		return error;

	*offset = hours * 3600 + minutes * 60 + seconds;
	if (text[0] == '-')
		*offset = -*offset;

	/* Succeeded: the offset. */
	return 0;
}

/* Reads a DURATION into its days and its seconds, both with the sign. */
static int
ce_duration_parse(
	const char *text,
	int64_t *days,
	int64_t *seconds)
{
	int64_t number;
	int sign;
	int in_time;
	int any;

	sign = 1;
	if (*text == '+' || *text == '-') {
		if (*text == '-')
			sign = -1;
		text++;
	}
	if (*text != 'P')
		return EINVAL;
	text++;

	*days = 0;
	*seconds = 0;
	in_time = 0;
	any = 0;
	while (*text != '\0') {
		if (*text == 'T') {
			in_time = 1;
			text++;
			continue;
		}

		if (*text < '0' || *text > '9')
			return EINVAL;
		number = 0;
		while (*text >= '0' && *text <= '9') {
			number = number * 10 + (*text - '0');
			if (number > 100000000)
				return EINVAL;
			text++;
		}

		if (*text == 'W' && in_time == 0)
			*days += number * 7;
		else if (*text == 'D' && in_time == 0)
			*days += number;
		else if (*text == 'H' && in_time != 0)
			*seconds += number * 3600;
		else if (*text == 'M' && in_time != 0)
			*seconds += number * 60;
		else if (*text == 'S' && in_time != 0)
			*seconds += number;
		else
			return EINVAL;
		any = 1;
		text++;
	}
	if (any == 0)
		return EINVAL;

	*days *= sign;
	*seconds *= sign;

	/* Succeeded: the length. */
	return 0;
}

/* Gives the value of a component's first line of a name, or NULL. */
static const char *
ce_first_value(
	struct ce_part *part,
	const char *name)
{
	struct ce_line *line;
	const char *value;

	line = ce_line_next(part, name, NULL);
	if (line == NULL)
		return NULL;
	value = ce_line_value(line);

	/* Succeeded: the unfolded value. */
	return value;
}

/* Finds the zone of a TZID: built in, Windows, or the file's own. */
static const struct ce_zone *
ce_zone_of_file(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	const char *name)
{
	const struct ce_zone *zone;
	struct ce_zone **grown;
	struct ce_zone *built;
	char (*names)[CE_ZONE_NAME_ROOM];
	size_t i;
	int error;

	zone = ce_zone_named(name);
	if (zone != NULL)
		return zone;
	zone = ce_zone_of_windows(name);
	if (zone != NULL)
		return zone;

	for (i = 0; i < set->count; i++) {
		if (strcmp(set->names[i], name) == 0)
			return set->zones[i];
	}

	error = ce_zone_build(ics, name, &built);
	if (error != 0)
		return NULL;
	grown = realloc(set->zones, (set->count + 1) * sizeof(*grown));
	if (grown != NULL)
		set->zones = grown;
	names = realloc(set->names, (set->count + 1) * sizeof(*names));
	if (names != NULL)
		set->names = names;
	if (grown == NULL || names == NULL) {
		ce_zone_free(built);
		return NULL;
	}
	set->zones[set->count] = built;
	snprintf(set->names[set->count], CE_ZONE_NAME_ROOM, "%s", name);
	set->count++;

	/* Succeeded: the file's zone. */
	return built;
}

/* Builds a zone from the VTIMEZONE of a name. */
static int
ce_zone_build(
	struct ce_ics *ics,
	const char *name,
	struct ce_zone **zone)
{
	struct ce_observance list[64];
	struct ce_part *calendar;
	struct ce_part *part;
	struct ce_part *child;
	struct ce_line *line;
	struct ce_time *dates[64];
	struct ce_time clock;
	const char *value;
	const char *item;
	size_t item_length;
	size_t at;
	size_t count;
	size_t dates_count;
	int is_date;
	int is_utc;
	int error;

	calendar = ce_calendar_of(ics);
	for (part = ce_part_next(calendar, "VTIMEZONE", NULL); part != NULL; part = ce_part_next(calendar, "VTIMEZONE", part)) {
		value = ce_first_value(part, "TZID");
		if (value != NULL && strcmp(value, name) == 0)
			break;
	}
	if (part == NULL)
		return ENOENT;

	/* One observance for each STANDARD and DAYLIGHT. */
	count = 0;
	error = 0;
	memset(list, 0, sizeof(list));
	memset(dates, 0, sizeof(dates));
	for (child = ce_part_next(part, NULL, NULL); child != NULL && count < 64; child = ce_part_next(part, NULL, child)) {
		list[count].daylight = strcmp(ce_part_name(child), "DAYLIGHT") == 0;
		value = ce_first_value(child, "TZOFFSETFROM");
		if (value == NULL || ce_offset_parse(value, &list[count].from) != 0)
			continue;
		value = ce_first_value(child, "TZOFFSETTO");
		if (value == NULL || ce_offset_parse(value, &list[count].to) != 0)
			continue;
		value = ce_first_value(child, "DTSTART");
		if (value == NULL || ce_time_parse(value, strlen(value), &list[count].start, &is_date, &is_utc) != 0)
			continue;
		list[count].rule = ce_first_value(child, "RRULE");

		dates_count = 0;
		dates[count] = calloc(512, sizeof(*dates[count]));
		if (dates[count] == NULL) {
			error = ENOMEM;
			break;
		}
		for (line = ce_line_next(child, "RDATE", NULL); line != NULL; line = ce_line_next(child, "RDATE", line)) {
			value = ce_line_value(line);
			if (value == NULL)
				continue;
			at = 0;
			for (;;) {
				at = ce_list_next(value, at, ',', &item, &item_length);
				if (item == NULL)
					break;
				if (dates_count < 512 && ce_time_parse(item, item_length, &clock, &is_date, &is_utc) == 0) {
					dates[count][dates_count] = clock;
					dates_count++;
				}
			}
		}
		list[count].dates = dates[count];
		list[count].date_count = dates_count;
		count++;
	}

	if (error == 0)
		error = count == 0 ? EINVAL : ce_zone_new(name, list, count, zone);
	for (at = 0; at < 64; at++)
		free(dates[at]);
	if (error != 0)
		return error;

	/* Succeeded: the zone is built. */
	return 0;
}

/* Puts a TZID's zone into a time. */
static void
ce_when_named(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	struct ce_when *when,
	const char *tzid)
{
	snprintf(when->zone_name, sizeof(when->zone_name), "%s", tzid);
	when->zone = ce_zone_of_file(ics, set, tzid);
}

/* Reads a DTSTART or DTEND line. */
static int
ce_when_read(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	struct ce_line *line,
	struct ce_when *when)
{
	char tzid[CE_ZONE_NAME_ROOM];
	const char *value;
	int is_date;
	int is_utc;
	int error;

	memset(when, 0, sizeof(*when));
	when->instant = CE_NO_INSTANT;
	value = ce_line_value(line);
	if (value == NULL)
		return ENOMEM;
	error = ce_time_parse(value, strlen(value), &when->clock, &is_date, &is_utc);
	if (error != 0)
		return error;

	when->all_day = is_date;
	if (is_utc != 0) {
		when->zone = ce_zone_utc();
		snprintf(when->zone_name, sizeof(when->zone_name), "UTC");
	} else if (is_date == 0) {
		error = ce_line_parameter(line, "TZID", tzid, sizeof(tzid));
		if (error == 0 && tzid[0] != '\0')
			ce_when_named(ics, set, when, tzid);
	}
	if (when->zone != NULL)
		when->instant = ce_zone_instant(when->zone, &when->clock, NULL);

	/* Succeeded: the time is read. */
	return 0;
}

/* Reads one TEXT property, cut at a character boundary when too long. */
static int
ce_text_field(
	struct ce_part *part,
	const char *name,
	char **field,
	size_t most,
	int *cut)
{
	const char *value;
	char *text;
	size_t length;
	int error;

	value = ce_first_value(part, name);
	if (value == NULL)
		return 0;
	error = ce_text_read(value, &text);
	if (error != 0)
		return error;

	length = strlen(text);
	if (length > most) {
		length = most;
		while (length > 0 && ((unsigned char)text[length] & 0xC0) == 0x80)
			length--;
		text[length] = '\0';
		if (cut != NULL)
			*cut = 1;
	}
	free(*field);
	*field = text;

	/* Succeeded: the text is read. */
	return 0;
}

/* Reads the alarms that a number of minutes before the start says. */
static void
ce_alarms_read(
	struct ce_part *part,
	struct ce_event *event)
{
	struct ce_part *alarm;
	struct ce_line *line;
	struct ce_time clock;
	const char *action;
	const char *value;
	char parameter[32];
	int64_t days;
	int64_t seconds;
	int64_t before;
	int64_t length;
	int is_date;
	int is_utc;
	int any;
	int error;

	any = 0;
	for (alarm = ce_part_next(part, "VALARM", NULL); alarm != NULL; alarm = ce_part_next(part, "VALARM", alarm)) {
		any = 1;
		action = ce_first_value(alarm, "ACTION");
		line = ce_line_next(alarm, "TRIGGER", NULL);
		value = line == NULL ? NULL : ce_line_value(line);
		if (action == NULL || value == NULL || (strcmp(action, "DISPLAY") != 0 && strcmp(action, "AUDIO") != 0)) {
			event->more |= CE_MORE_OTHER;
			continue;
		}

		error = ce_line_parameter(line, "VALUE", parameter, sizeof(parameter));
		if (error == 0 && strcmp(parameter, "DATE-TIME") == 0) {
			error = ce_time_parse(value, strlen(value), &clock, &is_date, &is_utc);
			if (error != 0) {
				event->more |= CE_MORE_OTHER;
				continue;
			}
			before = ce_when_instant(&event->start, NULL) - ce_zone_instant(ce_zone_utc(), &clock, NULL);
		} else {
			error = ce_duration_parse(value, &days, &seconds);
			if (error != 0) {
				event->more |= CE_MORE_OTHER;
				continue;
			}
			before = -(days * CE_DAY_SECONDS + seconds);
			error = ce_line_parameter(line, "RELATED", parameter, sizeof(parameter));
			if (error == 0 && strcmp(parameter, "END") == 0) {
				length = ce_when_instant(&event->end, NULL) - ce_when_instant(&event->start, NULL);
				before -= length;
			}
		}

		if (event->alarm_count >= CE_ALARM_MAX || before > 100000000 || before < -100000000) {
			event->more |= CE_MORE_OTHER;
			continue;
		}
		event->alarms[event->alarm_count] = (int)(before / 60);
		event->alarm_count++;
	}

	if (any != 0)
		return;
	value = ce_first_value(part, "X-KEILAND-ALARM");
	if (value != NULL && strcmp(value, "NONE") == 0) {
		event->marks |= CE_ALARM_NONE;
	} else {
		event->marks |= CE_ALARM_UNWRITTEN;
	}
}

/* Reads the organizer and the attendees. */
static int
ce_people_read(
	struct ce_part *part,
	struct ce_event *event)
{
	struct ce_line *line;
	struct ce_person person;
	struct ce_person *grown;
	const char *value;
	char parameter[256];
	size_t i;
	int differs;
	int host;
	int pass;
	int error;

	/* The organizer first, then each attendee. */
	for (pass = 0; pass < 2; pass++) {
		host = pass == 0;
		for (line = ce_line_next(part, host != 0 ? "ORGANIZER" : "ATTENDEE", NULL); line != NULL;
		     line = ce_line_next(part, host != 0 ? "ORGANIZER" : "ATTENDEE", line)) {
			value = ce_line_value(line);
			if (value == NULL)
				return ENOMEM;

			/* The scheme before the address, in any case, is not part of it. */
			differs = strncasecmp(value, "mailto:", 7U);
			if (differs == 0)
				value += 7;

			/* The organizer listed again as an attendee is one person. */
			for (i = 0; i < event->person_count; i++) {
				if (event->people[i].mail != NULL && strcmp(event->people[i].mail, value) == 0)
					break;
			}
			if (i < event->person_count)
				continue;

			event->people_all++;
			if (event->person_count >= CE_PEOPLE_MAX)
				continue;
			memset(&person, 0, sizeof(person));
			person.host = host;
			error = ce_line_parameter(line, "PARTSTAT", parameter, sizeof(parameter));
			if (error == 0 && strcmp(parameter, "ACCEPTED") == 0)
				person.answer = CE_ANSWER_YES;
			else if (error == 0 && strcmp(parameter, "TENTATIVE") == 0)
				person.answer = CE_ANSWER_MAYBE;
			else if (error == 0 && strcmp(parameter, "DECLINED") == 0)
				person.answer = CE_ANSWER_NO;
			else if (host != 0)
				person.answer = CE_ANSWER_HOST;
			error = ce_line_parameter(line, "ROLE", parameter, sizeof(parameter));
			if (error == 0 && strcmp(parameter, "OPT-PARTICIPANT") == 0)
				person.part = CE_PART_MAY;
			error = ce_line_parameter(line, "CUTYPE", parameter, sizeof(parameter));
			if (error == 0 && (strcmp(parameter, "ROOM") == 0 || strcmp(parameter, "RESOURCE") == 0))
				person.part = CE_PART_ROOM;

			parameter[0] = '\0';
			error = ce_line_parameter(line, "CN", parameter, sizeof(parameter));
			grown = realloc(event->people, (event->person_count + 1) * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			event->people = grown;
			event->people[event->person_count] = person;
			event->person_count++;
			error = ce_event_text(&event->people[event->person_count - 1].mail, value);
			if (error == 0)
				error = ce_event_text(&event->people[event->person_count - 1].name, parameter);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the people are read. */
	return 0;
}

/*
 * Reads one component.  EINVAL says it has no start that can be read and is
 * left alone.
 */
static int
ce_event_read(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	struct ce_part *part,
	struct ce_record *record)
{
	struct ce_event *event;
	struct ce_line *line;
	const char *value;
	int64_t days;
	int64_t seconds;
	int64_t instant;
	char parameter[32];
	int cut;
	int east;
	int length_known;
	int error;

	event = ce_event_new();
	if (event == NULL)
		return ENOMEM;
	record->memo = strcmp(ce_part_name(part), "VJOURNAL") == 0;

	line = ce_line_next(part, "DTSTART", NULL);
	error = line == NULL ? EINVAL : ce_when_read(ics, set, line, &event->start);
	if (error != 0) {
		ce_event_free(event);
		return error;
	}
	if (record->memo == 0) {
		event->can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	} else {
		event->can = CE_CAN_CHANGE | CE_CAN_NOTES | CE_CAN_DELETE;
	}

	/* The end: DTEND, else DURATION, else a day for a date and nothing for a time. */
	event->end = event->start;
	length_known = 0;
	line = ce_line_next(part, "DTEND", NULL);
	if (line != NULL) {
		error = ce_when_read(ics, set, line, &event->end);
		if (error == ENOMEM) {
			ce_event_free(event);
			return error;
		}
		if (error != 0 || event->end.all_day != event->start.all_day) {
			event->end = event->start;
			event->marks |= CE_END_UNREAD;
			event->can &= ~CE_CAN_WHEN;
		}
		length_known = 1;
	} else {
		value = ce_first_value(part, "DURATION");
		if (value != NULL) {
			event->marks |= CE_LENGTH_DURATION;
			error = ce_duration_parse(value, &days, &seconds);
			if (error != 0) {
				event->marks |= CE_END_UNREAD;
				event->can &= ~CE_CAN_WHEN;
			} else if (event->start.all_day != 0) {
				ce_clock_add(&event->end.clock, days + seconds / CE_DAY_SECONDS, 0);
			} else {
				ce_clock_add(&event->end.clock, days, 0);
				if (event->start.zone != NULL) {
					instant = ce_zone_instant(event->start.zone, &event->end.clock, NULL) + seconds;
					ce_zone_clock(event->start.zone, instant, &event->end.clock, &east);
				} else {
					ce_clock_add(&event->end.clock, 0, seconds);
				}
			}
			length_known = 1;
		}
	}
	if (length_known == 0 && event->start.all_day != 0)
		ce_clock_add(&event->end.clock, 1, 0);
	if (event->end.zone != NULL)
		event->end.instant = ce_zone_instant(event->end.zone, &event->end.clock, NULL);
	if (ce_when_instant(&event->end, ce_zone_utc()) < ce_when_instant(&event->start, ce_zone_utc()))
		event->end = event->start;

	/* The texts. */
	cut = 0;
	error = ce_text_field(part, "UID", &event->uid, 1024, NULL);
	if (error == 0)
		error = ce_text_field(part, "SUMMARY", &event->title, CE_TITLE_MAX, NULL);
	if (error == 0)
		error = ce_text_field(part, "LOCATION", &event->place, CE_PLACE_MAX, NULL);
	if (error == 0)
		error = ce_text_field(part, "DESCRIPTION", &event->notes, CE_NOTES_MAX, &cut);
	if (error == 0)
		error = ce_text_field(part, "URL", &event->link, CE_PLACE_MAX, NULL);
	if (error == 0)
		error = ce_text_field(part, "X-KEILAND-COPIED-FROM", &event->copied_from, 1024, NULL);
	if (error != 0) {
		ce_event_free(event);
		return error;
	}
	if (cut != 0)
		event->marks |= CE_NOTES_CUT;

	/* What the form does not hold is noted. */
	if (ce_line_next(part, "X-ALT-DESC", NULL) != NULL) {
		event->marks |= CE_NOTES_RICH;
		event->more |= CE_MORE_RICH;
	}
	if (ce_line_next(part, "ATTACH", NULL) != NULL)
		event->more |= CE_MORE_ATTACHMENTS;
	if (ce_line_next(part, "CATEGORIES", NULL) != NULL)
		event->more |= CE_MORE_CATEGORIES;
	if (ce_line_next(part, "CONFERENCE", NULL) != NULL || ce_line_next(part, "X-GOOGLE-CONFERENCE", NULL) != NULL)
		event->more |= CE_MORE_ONLINE;
	value = ce_first_value(part, "CLASS");
	if (value != NULL && (strcmp(value, "PRIVATE") == 0 || strcmp(value, "CONFIDENTIAL") == 0)) {
		event->marks |= CE_PRIVATE;
		event->more |= CE_MORE_PRIVATE;
	}
	value = ce_first_value(part, "TRANSP");
	if (value != NULL && strcmp(value, "TRANSPARENT") == 0)
		event->show = CE_SHOW_FREE;
	value = ce_first_value(part, "STATUS");
	if (value != NULL && strcmp(value, "TENTATIVE") == 0)
		event->show = CE_SHOW_TENTATIVE;
	if (value != NULL && strcmp(value, "CANCELLED") == 0)
		record->cancelled = 1;

	ce_alarms_read(part, event);
	error = ce_people_read(part, event);
	if (error != 0) {
		ce_event_free(event);
		return error;
	}

	/* Which turn this component stands for. */
	line = ce_line_next(part, "RECURRENCE-ID", NULL);
	if (line != NULL) {
		value = ce_line_value(line);
		if (value != NULL) {
			record->has_rid = 1;
			snprintf(record->rid_value, sizeof(record->rid_value), "%s", value);
			error = ce_line_parameter(line, "TZID", record->rid_zone, sizeof(record->rid_zone));
			if (error != 0)
				record->rid_zone[0] = '\0';
			error = ce_line_parameter(line, "RANGE", parameter, sizeof(parameter));
			if (error == 0)
				record->strange = 1;
		}
	}
	if (ce_line_next(part, "EXRULE", NULL) != NULL)
		record->strange = 1;

	/* Succeeded: the component is read. */
	record->event = event;
	return 0;
}

/* Reads a value of EXDATE, RDATE or RECURRENCE-ID as the series' clock. */
static int
ce_series_clock(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	const struct ce_when *start,
	const char *value,
	size_t length,
	const char *tzid,
	struct ce_time *clock)
{
	const struct ce_zone *zone;
	const struct ce_zone *series;
	int64_t instant;
	int is_date;
	int is_utc;
	int east;
	int error;

	error = ce_time_parse(value, length, clock, &is_date, &is_utc);
	if (error != 0)
		return error;

	if (start->all_day != 0) {
		clock->hour = 0;
		clock->minute = 0;
		clock->second = 0;
		return 0;
	}
	if (is_date != 0) {
		clock->hour = start->clock.hour;
		clock->minute = start->clock.minute;
		clock->second = start->clock.second;
		return 0;
	}

	/* A moment given in another zone is read on the series' clock. */
	zone = NULL;
	if (is_utc != 0)
		zone = ce_zone_utc();
	else if (tzid[0] != '\0' && strcmp(tzid, start->zone_name) != 0)
		zone = ce_zone_of_file(ics, set, tzid);
	if (zone == NULL)
		return 0;

	series = start->zone;
	if (series == NULL && start->zone_name[0] == '\0')
		series = ce_zone_system();
	if (series == NULL || series == zone)
		return 0;
	instant = ce_zone_instant(zone, clock, NULL);
	ce_zone_clock(series, instant, clock, &east);

	/* Succeeded: the clock is the series'. */
	return 0;
}

/* Makes the group headed by one record, with its changes and dates. */
static int
ce_group_read(
	struct ce_ics *ics,
	struct ce_zone_set *set,
	struct ce_record *records,
	size_t count,
	size_t at,
	struct ce_group **group)
{
	struct ce_group *made;
	struct ce_record *master;
	struct ce_record *record;
	struct ce_event **changes;
	struct ce_line *line;
	struct ce_time clock;
	struct ce_time *dates;
	const char *value;
	const char *item;
	const char *slash;
	char tzid[CE_ZONE_NAME_ROOM];
	char name[CE_NAME_ROOM];
	char (*gone)[CE_NAME_ROOM];
	unsigned *sources;
	size_t item_length;
	size_t position;
	size_t i;
	size_t j;
	int pass;
	int error;

	*group = NULL;
	master = &records[at];
	master->taken = 1;

	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->memo = master->memo;
	made->zones = set;
	set->holders++;
	error = ce_event_copy(master->event, &made->master);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}

	/* An orphan is one event standing for its turn; it has no series. */
	if (master->has_rid != 0) {
		error = ce_series_clock(ics, set, &made->master->start, master->rid_value, strlen(master->rid_value), master->rid_zone, &clock);
		if (error == 0 && ce_name_of(&clock, made->master->start.all_day, name) == 0)
			memcpy(made->master->original, name, CE_NAME_ROOM);
		*group = made;
		return 0;
	}
	if (master->strange != 0)
		made->partly |= CE_PARTLY_STRANGE;

	/* The rules. */
	for (line = ce_line_next(master->part, "RRULE", NULL); line != NULL; line = ce_line_next(master->part, "RRULE", line)) {
		value = ce_line_value(line);
		if (value == NULL)
			continue;
		if (made->rule_count >= 4) {
			made->partly |= CE_PARTLY_STRANGE;
			break;
		}
		error = ce_rule_read(value, &made->master->start.clock, made->master->start.all_day, &made->rules[made->rule_count]);
		if (error != 0) {
			memset(&made->rules[made->rule_count], 0, sizeof(made->rules[made->rule_count]));
			made->rules[made->rule_count].strange = 1;
		}
		if (made->rules[made->rule_count].strange != 0)
			made->partly |= CE_PARTLY_STRANGE;
		error = ce_event_text(&made->rule_text[made->rule_count], value);
		if (error != 0) {
			ce_group_free(made);
			return error;
		}
		made->rule_count++;
	}

	/* The added and removed dates, on the series' clock. */
	for (pass = 0; pass < 2; pass++) {
		for (line = ce_line_next(master->part, pass == 0 ? "RDATE" : "EXDATE", NULL); line != NULL;
		     line = ce_line_next(master->part, pass == 0 ? "RDATE" : "EXDATE", line)) {
			value = ce_line_value(line);
			if (value == NULL)
				continue;
			error = ce_line_parameter(line, "TZID", tzid, sizeof(tzid));
			if (error != 0)
				tzid[0] = '\0';
			position = 0;
			for (;;) {
				position = ce_list_next(value, position, ',', &item, &item_length);
				if (item == NULL)
					break;
				slash = memchr(item, '/', item_length);
				if (slash != NULL)
					item_length = (size_t)(slash - item);
				error = ce_series_clock(ics, set, &made->master->start, item, item_length, tzid, &clock);
				if (error != 0)
					continue;

				if (pass == 0) {
					if (made->date_count >= CE_DATE_MAX)
						continue;
					dates = realloc(made->dates, (made->date_count + 1) * sizeof(*dates));
					if (dates == NULL) {
						ce_group_free(made);
						return ENOMEM;
					}
					made->dates = dates;
					made->dates[made->date_count] = clock;
					made->date_count++;
				} else {
					if (made->gone_count >= CE_DATE_MAX || ce_name_of(&clock, made->master->start.all_day, name) != 0)
						continue;
					gone = realloc(made->gone, (made->gone_count + 1) * sizeof(*gone));
					if (gone != NULL)
						made->gone = gone;
					sources = realloc(made->gone_source, (made->gone_count + 1) * sizeof(*sources));
					if (sources != NULL)
						made->gone_source = sources;
					if (gone == NULL || sources == NULL) {
						ce_group_free(made);
						return ENOMEM;
					}
					memset(made->gone[made->gone_count], 0, CE_NAME_ROOM);
					memcpy(made->gone[made->gone_count], name, strlen(name));
					made->gone_source[made->gone_count] = 0;
					made->gone_count++;
				}
			}
		}
	}

	/* The components of the same UID with a RECURRENCE-ID are its changes. */
	for (i = 0; made->master->uid != NULL && made->master->uid[0] != '\0' && i < count; i++) {
		record = &records[i];
		if (record == master || record->taken != 0 || record->has_rid == 0 || record->memo != master->memo)
			continue;
		if (record->event->uid == NULL || strcmp(record->event->uid, made->master->uid) != 0)
			continue;
		record->taken = 1;
		if (record->strange != 0)
			made->partly |= CE_PARTLY_STRANGE;
		error = ce_series_clock(ics, set, &made->master->start, record->rid_value, strlen(record->rid_value), record->rid_zone, &clock);
		if (error != 0 || ce_name_of(&clock, made->master->start.all_day, name) != 0)
			continue;
		for (j = 0; j < made->change_count; j++) {
			if (strcmp(made->changes[j]->original, name) == 0)
				break;
		}
		if (j < made->change_count)
			continue;

		/* A cancelled turn is a removed one, and its component stays. */
		if (record->cancelled != 0) {
			if (made->gone_count >= CE_DATE_MAX)
				continue;
			gone = realloc(made->gone, (made->gone_count + 1) * sizeof(*gone));
			if (gone != NULL)
				made->gone = gone;
			sources = realloc(made->gone_source, (made->gone_count + 1) * sizeof(*sources));
			if (sources != NULL)
				made->gone_source = sources;
			if (gone == NULL || sources == NULL) {
				ce_group_free(made);
				return ENOMEM;
			}
			memset(made->gone[made->gone_count], 0, CE_NAME_ROOM);
			memcpy(made->gone[made->gone_count], name, strlen(name));
			made->gone_source[made->gone_count] = record->event->source;
			made->gone_count++;
			continue;
		}

		if (made->change_count >= CE_CHANGE_MAX) {
			made->partly |= CE_PARTLY_LIMIT;
			continue;
		}
		changes = realloc(made->changes, (made->change_count + 1) * sizeof(*changes));
		if (changes == NULL) {
			ce_group_free(made);
			return ENOMEM;
		}
		made->changes = changes;
		error = ce_event_copy(record->event, &made->changes[made->change_count]);
		if (error != 0) {
			ce_group_free(made);
			return error;
		}
		memcpy(made->changes[made->change_count]->original, name, CE_NAME_ROOM);
		made->change_count++;
	}

	/* Succeeded: the group is read. */
	*group = made;
	return 0;
}

/* Writes a moment as a UTC DATE-TIME. */
static void
ce_stamp_text(
	int64_t stamp,
	char *text,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(ce_zone_utc(), stamp, &clock, &east);
	snprintf(text, room, "%04d%02d%02dT%02d%02d%02dZ", clock.year, clock.month, clock.day, clock.hour, clock.minute, clock.second);
}

/* Writes the value of a time, with a Z when it is UTC. */
static void
ce_value_of(
	const struct ce_when *when,
	int z,
	char *text,
	size_t room)
{
	if (when->all_day != 0) {
		snprintf(text, room, "%04d%02d%02d", when->clock.year, when->clock.month, when->clock.day);
	} else {
		snprintf(text, room, "%04d%02d%02dT%02d%02d%02d%s", when->clock.year, when->clock.month, when->clock.day,
			 when->clock.hour, when->clock.minute, when->clock.second, z != 0 ? "Z" : "");
	}
}

/* Writes the parameters a new line of a time takes. */
static void
ce_params_of(
	const struct ce_when *when,
	char *text,
	size_t room)
{
	text[0] = '\0';
	if (when->all_day != 0) {
		snprintf(text, room, ";VALUE=DATE");
	} else if (when->zone_name[0] != '\0' && strcmp(when->zone_name, "UTC") != 0) {
		if (strpbrk(when->zone_name, ";:,") != NULL) {
			snprintf(text, room, ";TZID=\"%s\"", when->zone_name);
		} else {
			snprintf(text, room, ";TZID=%s", when->zone_name);
		}
	}
}

/* Tells whether two times are written the same way. */
static int
ce_when_kind_same(
	const struct ce_when *a,
	const struct ce_when *b)
{
	return a->all_day == b->all_day && strcmp(a->zone_name, b->zone_name) == 0;
}

/* Tells whether two times are the same. */
static int
ce_when_same(
	const struct ce_when *a,
	const struct ce_when *b)
{
	if (ce_when_kind_same(a, b) == 0)
		return 0;

	return memcmp(&a->clock, &b->clock, sizeof(a->clock)) == 0;
}

/* Adds the VTIMEZONE of a named zone when the file has none for the name. */
static int
ce_zone_component_need(
	struct ce_writing *writing,
	const struct ce_when *when)
{
	struct ce_part *part;
	struct ce_part *copy;
	struct ce_ics *doc;
	const char *value;
	char *text;
	size_t length;
	int error;

	if (when->all_day != 0 || when->zone == NULL || when->zone_name[0] == '\0' || strcmp(when->zone_name, "UTC") == 0)
		return 0;

	for (part = ce_part_next(writing->calendar, "VTIMEZONE", NULL); part != NULL; part = ce_part_next(writing->calendar, "VTIMEZONE", part)) {
		value = ce_first_value(part, "TZID");
		if (value != NULL && strcmp(value, when->zone_name) == 0)
			return 0;
	}

	error = ce_zone_component(when->zone, ce_zone_instant(when->zone, &when->clock, NULL) - CE_DAY_SECONDS, &text, &length);
	if (error != 0)
		return error;
	error = ce_ics_read(text, length, &doc);
	free(text);
	if (error != 0)
		return error;
	part = ce_part_next(ce_ics_root(doc), "VTIMEZONE", NULL);
	error = part == NULL ? EINVAL : ce_part_copy(writing->calendar, part, &copy);
	if (error == 0)
		error = ce_part_set(copy, "TZID", NULL, when->zone_name);
	ce_ics_free(doc);
	if (error != 0)
		return error;

	/* Succeeded: the zone is in the file. */
	return 0;
}

/* Sets one property's value, keeping the line's parameters. */
static int
ce_line_put(
	struct ce_part *part,
	const char *name,
	const char *value)
{
	struct ce_line *line;
	struct ce_line *extra;
	struct ce_line *next;
	int error;

	line = ce_line_next(part, name, NULL);
	if (line == NULL) {
		error = ce_part_add(part, name, NULL, value, NULL);
		if (error != 0)
			return error;
		return 0;
	}

	error = ce_line_replace(line, NULL, value);
	if (error != 0)
		return error;
	for (extra = ce_line_next(part, name, line); extra != NULL; extra = next) {
		next = ce_line_next(part, name, extra);
		ce_line_remove(extra);
	}

	/* Succeeded: one line of the name holds the value. */
	return 0;
}

/* Removes every line of a name. */
static void
ce_lines_remove(
	struct ce_part *part,
	const char *name)
{
	struct ce_line *line;
	struct ce_line *next;

	for (line = ce_line_next(part, name, NULL); line != NULL; line = next) {
		next = ce_line_next(part, name, line);
		ce_line_remove(line);
	}
}

/* Writes a TEXT property; an empty one goes unless it is kept. */
static int
ce_text_put(
	struct ce_part *part,
	const char *name,
	const char *text,
	int keep_empty)
{
	char *value;
	int error;

	if (text == NULL)
		text = "";
	if (text[0] == '\0' && keep_empty == 0) {
		ce_lines_remove(part, name);
		return 0;
	}

	error = ce_text_write(text, &value);
	if (error != 0)
		return error;
	error = ce_line_put(part, name, value);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the text is written. */
	return 0;
}

/* Writes DTSTART or DTEND, keeping the line's form when its kind stays. */
static int
ce_time_put(
	struct ce_writing *writing,
	struct ce_part *part,
	const char *name,
	const struct ce_when *before,
	const struct ce_when *after)
{
	struct ce_line *line;
	const char *old;
	char value[CE_VALUE_ROOM];
	char params[CE_ZONE_NAME_ROOM + 16];
	int z;
	int error;

	line = ce_line_next(part, name, NULL);
	z = strcmp(after->zone_name, "UTC") == 0;
	if (line != NULL && before != NULL && ce_when_kind_same(before, after) != 0) {
		old = ce_line_value(line);
		if (old != NULL && old[0] != '\0')
			z = old[strlen(old) - 1] == 'Z' || old[strlen(old) - 1] == 'z';
		ce_value_of(after, z, value, sizeof(value));
		error = ce_line_replace(line, NULL, value);
		if (error != 0)
			return error;
		return 0;
	}

	ce_value_of(after, z, value, sizeof(value));
	ce_params_of(after, params, sizeof(params));
	if (line == NULL) {
		error = ce_part_add(part, name, params, value, NULL);
	} else {
		error = ce_line_replace(line, params, value);
	}
	if (error == 0)
		error = ce_zone_component_need(writing, after);
	if (error != 0)
		return error;

	/* Succeeded: the time is written. */
	return 0;
}

/*
 * Writes the end of an event.  A time that ends when it starts has no DTEND,
 * which must be later than DTSTART.
 */
static int
ce_end_put(
	struct ce_writing *writing,
	struct ce_part *part,
	const struct ce_when *before,
	const struct ce_when *start,
	const struct ce_when *end)
{
	int same;
	int error;

	ce_lines_remove(part, "DURATION");
	same = ce_when_same(start, end);
	if (same != 0 && start->all_day == 0) {
		ce_lines_remove(part, "DTEND");
		return 0;
	}

	error = ce_time_put(writing, part, "DTEND", before, end);
	if (error != 0)
		return error;

	/* Succeeded: the end is written. */
	return 0;
}

/* Replaces the alarms this form reads with the event's. */
static int
ce_alarms_put(
	struct ce_part *part,
	const struct ce_event *after)
{
	struct ce_part *alarm;
	struct ce_part *next;
	struct ce_part *made;
	const char *action;
	char trigger[48];
	char *description;
	unsigned i;
	int minutes;
	int error;

	for (alarm = ce_part_next(part, "VALARM", NULL); alarm != NULL; alarm = next) {
		next = ce_part_next(part, "VALARM", alarm);
		action = ce_first_value(alarm, "ACTION");
		if (action != NULL && (strcmp(action, "DISPLAY") == 0 || strcmp(action, "AUDIO") == 0) && ce_line_next(alarm, "TRIGGER", NULL) != NULL)
			ce_part_remove(alarm);
	}
	ce_lines_remove(part, "X-KEILAND-ALARM");

	error = ce_text_write(after->title == NULL ? "" : after->title, &description);
	if (error != 0)
		return error;
	for (i = 0; error == 0 && i < after->alarm_count; i++) {
		minutes = after->alarms[i];
		snprintf(trigger, sizeof(trigger), "%sPT%dM", minutes < 0 ? "" : "-", minutes < 0 ? -minutes : minutes);
		error = ce_part_new(part, "VALARM", NULL, &made);
		if (error == 0)
			error = ce_part_add(made, "ACTION", NULL, "DISPLAY", NULL);
		if (error == 0)
			error = ce_part_add(made, "DESCRIPTION", NULL, description, NULL);
		if (error == 0)
			error = ce_part_add(made, "TRIGGER", NULL, trigger, NULL);
	}
	free(description);
	if (error == 0 && after->alarm_count == 0 && (after->marks & CE_ALARM_NONE) != 0)
		error = ce_part_add(part, "X-KEILAND-ALARM", NULL, "NONE", NULL);
	if (error != 0)
		return error;

	/* Succeeded: the alarms are written. */
	return 0;
}

/* Stamps a component that changed. */
static int
ce_stamps_put(
	struct ce_writing *writing,
	struct ce_part *part,
	int count_sequence)
{
	const char *value;
	char text[CE_VALUE_ROOM];
	long sequence;
	int error;

	ce_stamp_text(writing->stamp, text, sizeof(text));
	error = ce_line_put(part, "DTSTAMP", text);
	if (error == 0)
		error = ce_line_put(part, "LAST-MODIFIED", text);
	if (error != 0)
		return error;

	value = ce_first_value(part, "SEQUENCE");
	if (count_sequence != 0 && value != NULL) {
		sequence = strtol(value, NULL, 10);
		snprintf(text, sizeof(text), "%ld", sequence + 1);
		error = ce_line_put(part, "SEQUENCE", text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stamps are written. */
	return 0;
}

/* Writes what differs between two forms of one event into its component. */
static int
ce_event_write(
	struct ce_writing *writing,
	struct ce_part *part,
	const struct ce_event *before,
	const struct ce_event *after,
	int memo,
	int rules_changed)
{
	const char *old_title;
	const char *new_title;
	const char *old_place;
	const char *new_place;
	const char *old_notes;
	const char *new_notes;
	const char *old_uid;
	const char *new_uid;
	const char *old_link;
	const char *new_link;
	int changed;
	int when;
	int alarms;
	unsigned i;
	int error;

	old_title = before->title == NULL ? "" : before->title;
	new_title = after->title == NULL ? "" : after->title;
	old_place = before->place == NULL ? "" : before->place;
	new_place = after->place == NULL ? "" : after->place;
	old_notes = before->notes == NULL ? "" : before->notes;
	new_notes = after->notes == NULL ? "" : after->notes;
	old_uid = before->uid == NULL ? "" : before->uid;
	new_uid = after->uid == NULL ? "" : after->uid;
	old_link = before->link == NULL ? "" : before->link;
	new_link = after->link == NULL ? "" : after->link;

	changed = 0;
	error = 0;
	if (strcmp(old_uid, new_uid) != 0) {
		error = ce_line_put(part, "UID", new_uid);
		changed = 1;
	}
	if (error == 0 && strcmp(old_title, new_title) != 0) {
		error = ce_text_put(part, "SUMMARY", new_title, 1);
		changed = 1;
	}
	if (error == 0 && strcmp(old_place, new_place) != 0) {
		error = ce_text_put(part, "LOCATION", new_place, 0);
		changed = 1;
	}
	if (error == 0 && strcmp(old_link, new_link) != 0) {
		if (new_link[0] == '\0') {
			ce_lines_remove(part, "URL");
		} else {
			error = ce_line_put(part, "URL", new_link);
		}
		changed = 1;
	}
	if (error == 0 && strcmp(old_notes, new_notes) != 0) {
		error = ce_text_put(part, "DESCRIPTION", new_notes, 0);
		ce_lines_remove(part, "X-ALT-DESC");
		changed = 1;
	}

	when = ce_when_same(&before->start, &after->start) == 0 || ce_when_same(&before->end, &after->end) == 0;
	if (error == 0 && when != 0) {
		error = ce_time_put(writing, part, "DTSTART", &before->start, &after->start);
		if (error == 0 && memo == 0)
			error = ce_end_put(writing, part, &before->end, &after->start, &after->end);
		changed = 1;
	}

	alarms = before->alarm_count != after->alarm_count || (before->marks & CE_ALARM_NONE) != (after->marks & CE_ALARM_NONE);
	for (i = 0; alarms == 0 && i < after->alarm_count; i++) {
		if (before->alarms[i] != after->alarms[i])
			alarms = 1;
	}
	if (error == 0 && alarms != 0) {
		error = ce_alarms_put(part, after);
		changed = 1;
	}

	if (error == 0 && (changed != 0 || rules_changed != 0))
		error = ce_stamps_put(writing, part, when != 0 || rules_changed != 0);
	if (error != 0)
		return error;

	/* Succeeded: the component holds the new values. */
	return 0;
}

/* Replaces the RRULE lines when the rule texts differ. */
static int
ce_rules_write(
	struct ce_part *part,
	const struct ce_group *before,
	const struct ce_group *after)
{
	struct ce_line *line;
	struct ce_line *next;
	size_t i;
	int error;

	line = ce_line_next(part, "RRULE", NULL);
	for (i = 0; i < after->rule_count; i++) {
		if (line == NULL) {
			error = ce_part_add(part, "RRULE", NULL, after->rule_text[i], NULL);
			if (error != 0)
				return error;
			continue;
		}
		next = ce_line_next(part, "RRULE", line);
		if (i >= before->rule_count || strcmp(before->rule_text[i], after->rule_text[i]) != 0) {
			error = ce_line_replace(line, NULL, after->rule_text[i]);
			if (error != 0)
				return error;
		}
		line = next;
	}
	while (line != NULL) {
		next = ce_line_next(part, "RRULE", line);
		ce_line_remove(line);
		line = next;
	}

	/* Succeeded: the rules are written. */
	return 0;
}

/* Gives the names of the added dates, or of the EXDATE ones, of a group. */
static int
ce_names_of(
	const struct ce_group *group,
	int exdate,
	char (**names)[CE_NAME_ROOM],
	size_t *count)
{
	char (*list)[CE_NAME_ROOM];
	size_t total;
	size_t used;
	size_t i;

	total = exdate != 0 ? group->gone_count : group->date_count;
	list = calloc(total + 1, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	used = 0;
	for (i = 0; i < total; i++) {
		if (exdate != 0) {
			if (group->gone_source != NULL && group->gone_source[i] != 0)
				continue;
			memcpy(list[used], group->gone[i], CE_NAME_ROOM);
		} else if (ce_name_of(&group->dates[i], group->master->start.all_day, list[used]) != 0) {
			continue;
		}
		used++;
	}

	/* Succeeded: the names. */
	*names = list;
	*count = used;
	return 0;
}

/* Writes the EXDATE or RDATE lines when the set of dates differs. */
static int
ce_dates_write(
	struct ce_writing *writing,
	struct ce_part *part,
	const char *property,
	const struct ce_group *before,
	const struct ce_group *after)
{
	const struct ce_when *start;
	struct ce_line *line;
	struct ce_line *next;
	struct ce_when when;
	struct ce_time clock;
	char (*old_names)[CE_NAME_ROOM];
	char (*new_names)[CE_NAME_ROOM];
	unsigned char *covered;
	char params[CE_ZONE_NAME_ROOM + 16];
	char tzid[CE_ZONE_NAME_ROOM];
	char name[CE_NAME_ROOM];
	const char *value;
	const char *item;
	const char *slash;
	char *joined;
	size_t old_count;
	size_t new_count;
	size_t item_length;
	size_t position;
	size_t used;
	size_t i;
	size_t j;
	int exdate;
	int keep;
	int same;
	int z;
	int error;

	exdate = strcmp(property, "EXDATE") == 0;
	old_names = NULL;
	new_names = NULL;
	covered = NULL;
	joined = NULL;
	error = ce_names_of(before, exdate, &old_names, &old_count);
	if (error == 0)
		error = ce_names_of(after, exdate, &new_names, &new_count);
	if (error != 0)
		goto done;

	/* The same dates in the same form need no new line. */
	start = &after->master->start;
	same = old_count == new_count && ce_when_kind_same(&before->master->start, start) != 0;
	for (i = 0; same != 0 && i < old_count; i++) {
		for (j = 0; j < new_count; j++) {
			if (strcmp(old_names[i], new_names[j]) == 0)
				break;
		}
		if (j == new_count)
			same = 0;
	}
	if (same != 0)
		goto done;

	covered = calloc(new_count + 1, 1);
	joined = malloc((new_count + 1) * (CE_NAME_ROOM + 2));
	if (covered == NULL || joined == NULL) {
		error = ENOMEM;
		goto done;
	}

	/* A line whose every date stays is kept; any other is taken out. */
	for (line = ce_line_next(part, property, NULL); line != NULL; line = next) {
		next = ce_line_next(part, property, line);
		value = ce_line_value(line);
		keep = value != NULL && ce_when_kind_same(&before->master->start, start) != 0;
		if (ce_line_parameter(line, "TZID", tzid, sizeof(tzid)) != 0)
			tzid[0] = '\0';
		position = 0;
		while (keep != 0) {
			position = ce_list_next(value, position, ',', &item, &item_length);
			if (item == NULL)
				break;
			keep = 0;
			slash = memchr(item, '/', item_length);
			if (slash != NULL)
				item_length = (size_t)(slash - item);
			if (ce_series_clock(writing->ics, before->zones, &before->master->start, item, item_length, tzid, &clock) != 0)
				continue;
			if (ce_name_of(&clock, before->master->start.all_day, name) != 0)
				continue;
			for (j = 0; j < new_count; j++) {
				if (strcmp(name, new_names[j]) == 0 && covered[j] == 0) {
					covered[j] = 1;
					keep = 1;
					break;
				}
			}
		}
		if (keep == 0)
			ce_line_remove(line);
	}

	/* The dates no kept line holds go into one new line. */
	used = 0;
	z = strcmp(start->zone_name, "UTC") == 0;
	for (j = 0; j < new_count; j++) {
		if (covered[j] != 0)
			continue;
		used += (size_t)snprintf(joined + used, CE_NAME_ROOM + 2, "%s%s%s", used == 0 ? "" : ",", new_names[j], z != 0 ? "Z" : "");
	}
	if (used != 0) {
		ce_params_of(start, params, sizeof(params));
		error = ce_part_add(part, property, params, joined, NULL);
		if (error == 0) {
			when = *start;
			error = ce_zone_component_need(writing, &when);
		}
	}

done:
	free(old_names);
	free(new_names);
	free(covered);
	free(joined);
	if (error != 0)
		return error;

	/* Succeeded: the dates are written. */
	return 0;
}

/* Writes a RECURRENCE-ID in the form of the series' start. */
static int
ce_rid_put(
	struct ce_writing *writing,
	struct ce_part *part,
	const struct ce_when *start,
	const char *name)
{
	struct ce_line *line;
	char params[CE_ZONE_NAME_ROOM + 16];
	char value[CE_VALUE_ROOM];
	int error;

	snprintf(value, sizeof(value), "%s%s", name, start->all_day == 0 && strcmp(start->zone_name, "UTC") == 0 ? "Z" : "");
	ce_params_of(start, params, sizeof(params));
	line = ce_line_next(part, "RECURRENCE-ID", NULL);
	if (line == NULL) {
		error = ce_part_add(part, "RECURRENCE-ID", params, value, NULL);
	} else {
		error = ce_line_replace(line, params, value);
	}
	if (error == 0)
		error = ce_zone_component_need(writing, start);
	if (error != 0)
		return error;

	/* Succeeded: the turn is named. */
	return 0;
}

/*
 * Writes the difference between before (as the file holds it) and after into
 * the file; after's changes name the components of before by source.
 */
static int
ce_group_write(
	struct ce_writing *writing,
	const struct ce_group *before,
	const struct ce_group *after)
{
	struct ce_part *master;
	struct ce_part *part;
	struct ce_part *copy;
	struct ce_event *base;
	struct ce_event *change;
	struct ce_event *original;
	const char *uid;
	const char *other;
	const char *kind;
	struct ce_time clock;
	int64_t length;
	size_t i;
	size_t j;
	int all_day;
	int rules;
	int renamed;
	int error;

	master = writing->parts[before->master->source - 1];

	/* The whole group goes: every component of its UID. */
	if (after == NULL) {
		uid = before->master->uid == NULL ? "" : before->master->uid;
		kind = before->memo != 0 ? "VJOURNAL" : "VEVENT";
		for (i = 0; i < writing->part_count; i++) {
			part = writing->parts[i];
			if (part == NULL || strcmp(ce_part_name(part), kind) != 0)
				continue;
			other = ce_first_value(part, "UID");
			if (part != master && (uid[0] == '\0' || other == NULL || strcmp(other, uid) != 0))
				continue;
			ce_part_remove(part);
			writing->parts[i] = NULL;
		}
		return 0;
	}

	/* New changed turns copy the master as it still is. */
	for (i = 0; i < after->change_count; i++) {
		change = after->changes[i];
		if (change->source != 0)
			continue;
		error = ce_part_copy(writing->calendar, master, &copy);
		if (error != 0)
			return error;
		ce_lines_remove(copy, "RRULE");
		ce_lines_remove(copy, "RDATE");
		ce_lines_remove(copy, "EXDATE");
		ce_lines_remove(copy, "EXRULE");

		/* It stands as the master at its turn until the change is written. */
		error = ce_event_copy(before->master, &base);
		if (error != 0)
			return error;
		error = ce_name_read(change->original, &clock, &all_day);
		if (error == 0) {
			length = ce_when_instant(&before->master->end, ce_zone_utc()) - ce_when_instant(&before->master->start, ce_zone_utc());
			base->start.clock = clock;
			base->end = before->master->end;
			base->end.clock = clock;
			if (base->start.all_day != 0)
				ce_clock_add(&base->end.clock, length / CE_DAY_SECONDS, 0);
			else
				ce_clock_add(&base->end.clock, 0, length);
			error = ce_time_put(writing, copy, "DTSTART", NULL, &base->start);
			if (error == 0 && after->memo == 0)
				error = ce_end_put(writing, copy, NULL, &base->start, &base->end);
		}
		if (error == 0)
			error = ce_rid_put(writing, copy, &after->master->start, change->original);
		if (error == 0)
			error = ce_event_write(writing, copy, base, change, after->memo, 0);
		if (error == 0)
			error = ce_stamps_put(writing, copy, 0);
		ce_event_free(base);
		if (error != 0)
			return error;
	}

	/* The changed turns already in the file. */
	for (i = 0; i < before->change_count; i++) {
		original = before->changes[i];
		change = NULL;
		for (j = 0; j < after->change_count; j++) {
			if (after->changes[j]->source == original->source)
				change = after->changes[j];
		}
		part = writing->parts[original->source - 1];
		if (change == NULL) {
			ce_part_remove(part);
			writing->parts[original->source - 1] = NULL;
			continue;
		}
		renamed = strcmp(original->original, change->original) != 0 || ce_when_kind_same(&before->master->start, &after->master->start) == 0;
		error = 0;
		if (renamed != 0)
			error = ce_rid_put(writing, part, &after->master->start, change->original);
		if (error == 0)
			error = ce_event_write(writing, part, original, change, after->memo, renamed);
		if (error != 0)
			return error;
	}

	/* The cancelled turns' components move with their names, or go. */
	for (i = 0; i < before->gone_count; i++) {
		if (before->gone_source[i] == 0)
			continue;
		part = writing->parts[before->gone_source[i] - 1];
		for (j = 0; j < after->gone_count; j++) {
			if (after->gone_source != NULL && after->gone_source[j] == before->gone_source[i])
				break;
		}
		if (j == after->gone_count) {
			ce_part_remove(part);
			writing->parts[before->gone_source[i] - 1] = NULL;
			continue;
		}
		if (strcmp(before->gone[i], after->gone[j]) != 0 || ce_when_kind_same(&before->master->start, &after->master->start) == 0) {
			error = ce_rid_put(writing, part, &after->master->start, after->gone[j]);
			if (error != 0)
				return error;
		}
		other = ce_first_value(part, "UID");
		if (other != NULL && after->master->uid != NULL && strcmp(other, after->master->uid) != 0) {
			error = ce_line_put(part, "UID", after->master->uid);
			if (error != 0)
				return error;
		}
	}

	/* The master, its rules and its dates. */
	rules = before->rule_count != after->rule_count || before->date_count != after->date_count || before->gone_count != after->gone_count;
	for (i = 0; rules == 0 && i < after->rule_count; i++) {
		if (strcmp(before->rule_text[i], after->rule_text[i]) != 0)
			rules = 1;
	}
	error = ce_rules_write(master, before, after);
	if (error == 0)
		error = ce_dates_write(writing, master, "RDATE", before, after);
	if (error == 0)
		error = ce_dates_write(writing, master, "EXDATE", before, after);
	if (error == 0)
		error = ce_event_write(writing, master, before->master, after->master, after->memo, rules);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the group. */
	return 0;
}

/* Lists a file's components for one write. */
static int
ce_writing_begin(
	struct ce_writing *writing,
	struct ce_ics *ics,
	int64_t stamp)
{
	int error;

	memset(writing, 0, sizeof(*writing));
	writing->ics = ics;
	writing->calendar = ce_calendar_of(ics);
	writing->stamp = stamp;
	error = ce_parts_collect(ics, &writing->parts, &writing->part_count);
	if (error != 0)
		return error;

	/* Succeeded: the write may start. */
	return 0;
}

/* Releases a write's list. */
static void
ce_writing_end(
	struct ce_writing *writing)
{
	free(writing->parts);
	writing->parts = NULL;
}

/* Finds the group a file still holds that is the same as before. */
static int
ce_current_find(
	struct ce_ics *ics,
	const struct ce_group *before,
	struct ce_group ***groups,
	size_t *count,
	struct ce_group **current)
{
	struct ce_group **list;
	struct ce_group *found;
	const char *uid;
	const char *other;
	size_t total;
	size_t i;
	int matches;
	int same;
	int error;

	error = ce_ics_groups(ics, &list, &total);
	if (error != 0)
		return error;

	uid = before->master->uid == NULL ? "" : before->master->uid;
	found = NULL;
	matches = 0;
	for (i = 0; i < total; i++) {
		other = list[i]->master->uid == NULL ? "" : list[i]->master->uid;
		if (list[i]->memo != before->memo || strcmp(other, uid) != 0)
			continue;
		if (strcmp(list[i]->master->original, before->master->original) != 0)
			continue;
		same = ce_group_same(list[i], before);
		if (same != 0) {
			matches++;
			found = list[i];
		}
	}
	if (matches != 1) {
		ce_groups_free(list, total);
		return ESTALE;
	}

	/* Succeeded: the current group, inside the list. */
	*groups = list;
	*count = total;
	*current = found;
	return 0;
}

/*
 * Gives a copy of after whose sources name components of the current file,
 * found through before.
 */
static int
ce_after_translate(
	const struct ce_group *before,
	const struct ce_group *current,
	const struct ce_group *after,
	struct ce_group **translated)
{
	struct ce_group *copy;
	struct ce_event *change;
	size_t i;
	size_t j;
	size_t k;
	int error;

	error = ce_group_copy(after, &copy);
	if (error != 0)
		return error;
	copy->master->source = current->master->source;
	for (i = 0; i < copy->change_count; i++) {
		change = copy->changes[i];
		if (change->source == 0)
			continue;
		for (j = 0; j < before->change_count; j++) {
			if (before->changes[j]->source == change->source)
				break;
		}
		change->source = 0;
		if (j == before->change_count)
			continue;
		for (k = 0; k < current->change_count; k++) {
			if (strcmp(current->changes[k]->original, before->changes[j]->original) == 0)
				change->source = current->changes[k]->source;
		}
	}
	for (i = 0; i < copy->gone_count; i++) {
		if (copy->gone_source[i] == 0)
			continue;
		for (j = 0; j < before->gone_count; j++) {
			if (before->gone_source[j] == copy->gone_source[i])
				break;
		}
		copy->gone_source[i] = 0;
		if (j == before->gone_count)
			continue;
		for (k = 0; k < current->gone_count; k++) {
			if (strcmp(current->gone[k], before->gone[j]) == 0)
				copy->gone_source[i] = current->gone_source[k];
		}
	}

	/* Succeeded: the translated copy. */
	*translated = copy;
	return 0;
}
