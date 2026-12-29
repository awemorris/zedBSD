/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Lays the changes that wait over the series the service has (overlay.h).
 *
 * Each change is run on a copy with the series arithmetic of event.c, the way
 * the user's own operation was.  A time is moved from the series' start as it
 * is to the start of the change, not from the change's old value, so that a
 * change the service already has is not moved twice.  A change that does not
 * fit any more is left out: one bad change must not make an event vanish from
 * the screen.
 */

#include "userland/desktop/calendar/core/overlay.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/libonline/json.h"

/* The most alarms a value holds, and how far before the start one may ring. */
#define OVERLAY_ALARM_LIMIT 1666666L

/* The most added days, and the most removed days, a creation carries. */
#define OVERLAY_DAY_MAX 5000U

/* What may be done with an event that has not reached the service yet. */
#define OVERLAY_NEW_CAN (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM)

static int overlay_skipped(const struct ol_change *change);
static int overlay_one(const struct ce_group *now, const struct ol_change *change, struct ce_group **next);
static int overlay_change(const struct ce_group *now, struct mj_value *patch, struct ce_group **next);
static int overlay_change_one(const struct ce_group *now, struct mj_value *patch, struct ce_group **next);
static int overlay_delete_one(const struct ce_group *now, struct mj_value *patch, struct ce_group **next);
static int overlay_answer(const struct ce_group *now, struct mj_value *patch, struct ce_group **next);
static int overlay_create(struct mj_value *patch, struct ce_group **next);
static int overlay_turn(const struct ce_group *now, const char *name, struct ce_group **group, struct ce_event **turn);
static void overlay_answered(struct ce_event *event, unsigned answer);
static int overlay_values(struct mj_value *values, int creation, struct ce_event *event, unsigned *fields, char **rule);
static int overlay_days(struct mj_value *dates, struct mj_value *gone, struct ce_group *group);
static int overlay_day_count(const struct mj_value *list, int all_day, size_t *count);
static int overlay_field(struct mj_value *value, struct ce_event *event, unsigned *fields, char **rule);
static int overlay_text(struct mj_value *value, char **field);
static int overlay_when(struct mj_value *value, struct ce_event *event);
static int overlay_rules(struct mj_value *value, char **rule);
static int overlay_alarms(struct mj_value *value, struct ce_event *event);

/*
 * Lays the changes that wait for one item over the event the service has.
 */
int
ce_overlay(
	const struct ce_group *base,
	const struct ol_change *const *changes,
	size_t count,
	struct ce_group **shown,
	unsigned *marks)
{
	const struct ol_change *change;
	struct ce_group *now;
	struct ce_group *next;
	size_t at;
	int hidden;
	int skipped;
	int error;

	/* Empties the outputs before anything else. */
	if (shown != NULL)
		*shown = NULL;
	if (marks != NULL)
		*marks = 0;
	if (shown == NULL || marks == NULL || (changes == NULL && count != 0))
		return EINVAL;
	for (at = 0; at < count; at++) {
		if (changes[at] == NULL)
			return EINVAL;
	}

	/* What the service has, when it has anything. */
	now = NULL;
	if (base != NULL) {
		error = ce_group_copy(base, &now);
		if (error != 0)
			return error;
	}

	/* Each change in the order of the queue. */
	hidden = 0;
	for (at = 0; at < count; at++) {
		change = changes[at];
		if (change->state == OL_CHANGE_BLOCKED)
			*marks |= CE_REFUSED;
		else
			*marks |= CE_WAITING;

		/* A refused change that is not shown, and what follows a removal. */
		skipped = overlay_skipped(change);
		if (skipped != 0 || hidden != 0)
			continue;

		/* The removal of the whole event leaves nothing to show. */
		if (change->op == CE_OP_DELETE) {
			ce_group_free(now);
			now = NULL;
			hidden = 1;
			continue;
		}

		/* The rest makes a new series from the one of now. */
		next = NULL;
		error = overlay_one(now, change, &next);
		if (error == ENOMEM) {
			ce_group_free(now);
			return ENOMEM;
		}
		if (error != 0 || next == NULL)
			continue;
		ce_group_free(now);
		now = next;
	}
	*shown = now;

	/* Succeeded: the caller owns what is shown. */
	return 0;
}

/*
 * Tells whether a refused change is left out of what is shown: a removal or an
 * answer that did not get through, and a cut whose new series is gone.
 */
static int
overlay_skipped(
	const struct ol_change *change)
{
	struct mj_value *cut;
	struct mj_value *part;
	int order;

	/* A change that waits is shown. */
	if (change->state != OL_CHANGE_BLOCKED)
		return 0;

	/* The service still has what a removal or an answer would have changed. */
	if (change->op == CE_OP_DELETE || change->op == CE_OP_DELETE_ONE || change->op == CE_OP_ANSWER)
		return 1;
	if (change->op != CE_OP_CHANGE)
		return 0;

	/* The series that was to take the cut turns is gone: they stay here. */
	cut = mj_get(change->patch, "cut");
	part = mj_get(change->patch, "part");
	if (cut == NULL || part == NULL || part->text == NULL)
		return 0;
	order = strcmp(part->text, "1");
	if (order != 0)
		return 0;
	order = strcmp(change->error, "needs");

	/* Succeeded: only that reason leaves it out. */
	return order == 0;
}

/* Runs one change on a series; next stays NULL when nothing is done. */
static int
overlay_one(
	const struct ce_group *now,
	const struct ol_change *change,
	struct ce_group **next)
{
	int error;

	/* A patch must be an object. */
	if (change->patch == NULL || change->patch->type != MJ_OBJECT)
		return EINVAL;

	/* A creation that the table has already is done. */
	if (change->op == CE_OP_CREATE) {
		if (now != NULL)
			return 0;
		error = overlay_create(change->patch, next);
		if (error != 0)
			return error;
		return 0;
	}

	/* Everything else needs a series to work on. */
	if (now == NULL)
		return ENOENT;
	if (change->op == CE_OP_CHANGE)
		error = overlay_change(now, change->patch, next);
	else if (change->op == CE_OP_CHANGE_ONE)
		error = overlay_change_one(now, change->patch, next);
	else if (change->op == CE_OP_DELETE_ONE)
		error = overlay_delete_one(now, change->patch, next);
	else if (change->op == CE_OP_ANSWER)
		error = overlay_answer(now, change->patch, next);
	else
		error = EINVAL;
	if (error != 0)
		return error;

	/* Succeeded: next is the caller's. */
	return 0;
}

/* Sets the new values on the whole series, or cuts it at a turn. */
static int
overlay_change(
	const struct ce_group *now,
	struct mj_value *patch,
	struct ce_group **next)
{
	struct mj_value *cut;
	struct mj_value *set;
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_event *event;
	struct ce_edit edit;
	char *rule;
	unsigned fields;
	int error;

	/* A cut takes the turns from its name on; the rest of it is not read. */
	cut = mj_get(patch, "cut");
	if (cut != NULL) {
		if (cut->type != MJ_STRING || cut->text == NULL)
			return EINVAL;
		kept = NULL;
		error = ce_group_remove(now, CE_REACH_LATER, cut->text, &kept);
		if (error != 0)
			return error;
		if (kept == NULL)
			return ENOENT;
		*next = kept;
		return 0;
	}

	/* The new values go onto a copy of the master. */
	set = mj_get(patch, "set");
	if (set == NULL || set->type != MJ_OBJECT)
		return EINVAL;
	event = NULL;
	error = ce_event_copy(now->master, &event);
	if (error != 0)
		return error;
	rule = NULL;
	fields = 0;
	error = overlay_values(set, 0, event, &fields, &rule);

	/* The whole series takes them, as the user's own edit did. */
	kept = NULL;
	made = NULL;
	if (error == 0) {
		edit.event = event;
		edit.fields = fields;
		edit.rule = rule;
		error = ce_group_change(now, CE_REACH_ALL, NULL, &edit, NULL, &kept, &made);
	}
	ce_event_free(event);
	free(rule);
	if (error != 0)
		return error;
	ce_group_free(made);
	*next = kept;

	/* Succeeded: the changed series. */
	return 0;
}

/* Sets the new values on one turn. */
static int
overlay_change_one(
	const struct ce_group *now,
	struct mj_value *patch,
	struct ce_group **next)
{
	struct mj_value *original;
	struct mj_value *set;
	struct ce_group *turned;
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_event *turn;
	struct ce_event *event;
	struct ce_edit edit;
	char *rule;
	unsigned fields;
	int error;

	/* The turn and its new values. */
	original = mj_get(patch, "original");
	set = mj_get(patch, "set");
	if (original == NULL || original->type != MJ_STRING || set == NULL || set->type != MJ_OBJECT)
		return EINVAL;

	/* A copy of the turn as it is takes the values. */
	turned = NULL;
	error = overlay_turn(now, original->text, &turned, &turn);
	if (error != 0)
		return error;
	event = NULL;
	error = ce_event_copy(turn, &event);
	ce_group_free(turned);
	if (error != 0)
		return error;
	rule = NULL;
	fields = 0;
	error = overlay_values(set, 0, event, &fields, &rule);

	/* The turn takes them, and only the turn. */
	kept = NULL;
	made = NULL;
	if (error == 0) {
		edit.event = event;
		edit.fields = fields;
		edit.rule = rule;
		error = ce_group_change(now, CE_REACH_ONE, original->text, &edit, NULL, &kept, &made);
	}
	ce_event_free(event);
	free(rule);
	if (error != 0)
		return error;
	ce_group_free(made);
	*next = kept;

	/* Succeeded: the series with the changed turn. */
	return 0;
}

/* Takes one turn out. */
static int
overlay_delete_one(
	const struct ce_group *now,
	struct mj_value *patch,
	struct ce_group **next)
{
	struct mj_value *original;
	struct ce_group *kept;
	int error;

	/* The turn must be named. */
	original = mj_get(patch, "original");
	if (original == NULL || original->type != MJ_STRING)
		return EINVAL;

	/* An event that happens once has no turn to take out. */
	kept = NULL;
	error = ce_group_remove(now, CE_REACH_ONE, original->text, &kept);
	if (error != 0)
		return error;
	if (kept == NULL)
		return ENOENT;
	*next = kept;

	/* Succeeded: the series without the turn. */
	return 0;
}

/* Puts one's own answer on the series, or on one turn. */
static int
overlay_answer(
	const struct ce_group *now,
	struct mj_value *patch,
	struct ce_group **next)
{
	static const char *const words[] = { "yes", "maybe", "no" };
	struct mj_value *original;
	const char *answer;
	struct ce_group *kept;
	struct ce_event *event;
	unsigned at;
	int order;
	int error;

	/* Reads the answer's word. */
	answer = ol_json_text(patch, "answer");
	if (answer == NULL)
		return EINVAL;
	for (at = 0; at < sizeof(words) / sizeof(words[0]); at++) {
		order = strcmp(answer, words[at]);
		if (order == 0)
			break;
	}
	if (at == sizeof(words) / sizeof(words[0]))
		return EINVAL;

	/* One turn's answer needs a turn of its own; else the master answers. */
	original = mj_get(patch, "original");
	kept = NULL;
	if (original != NULL) {
		if (original->type != MJ_STRING)
			return EINVAL;
		error = overlay_turn(now, original->text, &kept, &event);
		if (error != 0)
			return error;
	} else {
		error = ce_group_copy(now, &kept);
		if (error != 0)
			return error;
		event = kept->master;
	}
	overlay_answered(event, CE_ANSWER_YES + at);
	*next = kept;

	/* Succeeded: the series with the answer. */
	return 0;
}

/* Makes the event a creation carries, the way an item of its own is read. */
static int
overlay_create(
	struct mj_value *patch,
	struct ce_group **next)
{
	struct mj_value *values;
	struct mj_value *dates;
	struct mj_value *gone;
	struct ce_item *item;
	const struct ce_item *given;
	struct ce_group *group;
	char *rule;
	char *line;
	size_t length;
	unsigned fields;
	int error;

	/* The event's values. */
	values = mj_get(patch, "event");
	if (values == NULL || values->type != MJ_OBJECT)
		return EINVAL;
	dates = mj_get(values, "dates");
	gone = mj_get(values, "gone");
	item = ce_item_new();
	if (item == NULL)
		return ENOMEM;
	rule = NULL;
	fields = 0;
	error = overlay_values(values, 1, item->event, &fields, &rule);
	if (error == 0 && (fields & CE_F_WHEN) == 0U)
		error = EINVAL;
	item->kind = CE_ITEM_ONE;

	/* An event that happens once has no days added or removed. */
	if (error == 0 && (rule == NULL || rule[0] == '\0') && (dates != NULL || gone != NULL))
		error = EINVAL;

	/* A rule makes it a series of one rule line. */
	if (error == 0 && rule != NULL && rule[0] != '\0') {
		item->kind = CE_ITEM_SERIES;
		length = strlen(rule);
		line = malloc(length + sizeof("RRULE:"));
		if (line != NULL) {
			memcpy(line, "RRULE:", 6);
			memcpy(line + 6, rule, length + 1);
		}
		item->rules = calloc(1, sizeof(*item->rules));
		if (line == NULL || item->rules == NULL) {
			free(line);
			error = ENOMEM;
		} else {
			item->rules[0] = line;
			item->rule_count = 1;
		}
	}
	free(rule);

	/* The series is put together as one the table holds. */
	group = NULL;
	if (error == 0) {
		given = item;
		error = ce_items_group(&given, 1, &group);
	}
	ce_item_free(item);
	if (error != 0)
		return error;

	/* The days a parted series carried go onto it. */
	error = overlay_days(dates, gone, group);
	if (error != 0) {
		ce_group_free(group);
		return error;
	}

	/* What has not reached the service can still be changed. */
	group->master->can = OVERLAY_NEW_CAN;
	*next = group;

	/* Succeeded: the new event. */
	return 0;
}

/*
 * Puts the added and removed days of a creation onto its series.  Each list
 * may be absent; a name is a day or a time of the clock of the start.
 */
static int
overlay_days(
	struct mj_value *dates,
	struct mj_value *gone,
	struct ce_group *group)
{
	struct mj_value *name;
	size_t date_count;
	size_t gone_count;
	size_t at;
	int all_day;
	int day;
	int error;

	/* Both lists are looked at before either is put on. */
	all_day = group->master->start.all_day != 0;
	error = overlay_day_count(dates, all_day, &date_count);
	if (error != 0)
		return error;
	error = overlay_day_count(gone, all_day, &gone_count);
	if (error != 0)
		return error;

	/* The added days are clocks of the series. */
	if (date_count != 0) {
		group->dates = calloc(date_count, sizeof(*group->dates));
		if (group->dates == NULL)
			return ENOMEM;
		at = 0;
		for (name = dates->child; name != NULL; name = name->next) {
			error = ce_name_read(name->text, &group->dates[at], &day);
			if (error != 0)
				return error;
			at++;
		}
		group->date_count = date_count;
	}

	/* The removed days stay names, cancelled by no component of a file. */
	if (gone_count != 0) {
		group->gone = calloc(gone_count, sizeof(*group->gone));
		group->gone_source = calloc(gone_count, sizeof(*group->gone_source));
		if (group->gone == NULL || group->gone_source == NULL)
			return ENOMEM;
		at = 0;
		for (name = gone->child; name != NULL; name = name->next) {
			snprintf(group->gone[at], sizeof(group->gone[at]), "%s", name->text);
			at++;
		}
		group->gone_count = gone_count;
	}

	/* Succeeded: the series has its days. */
	return 0;
}

/* Checks a list of days, NULL for none, and counts it. */
static int
overlay_day_count(
	const struct mj_value *list,
	int all_day,
	size_t *count)
{
	const struct mj_value *name;
	struct ce_time clock;
	size_t found;
	int day;
	int error;

	*count = 0;
	if (list == NULL)
		return 0;
	if (list->type != MJ_ARRAY)
		return EINVAL;

	/* Every name is of the same kind as the start. */
	found = 0;
	for (name = list->child; name != NULL; name = name->next) {
		if (name->type != MJ_STRING || name->text == NULL || found >= OVERLAY_DAY_MAX)
			return EINVAL;
		error = ce_name_read(name->text, &clock, &day);
		if (error != 0 || (day != 0) != all_day)
			return EINVAL;
		found++;
	}
	*count = found;

	/* Succeeded: the list can be read. */
	return 0;
}

/*
 * Makes a series in which the named turn is a changed turn, and points at that
 * turn in it.  ENOENT: the series has no such turn.
 */
static int
overlay_turn(
	const struct ce_group *now,
	const char *name,
	struct ce_group **group,
	struct ce_event **turn)
{
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_edit edit;
	size_t at;
	int order;
	int error;

	/* An edit of no field makes the turn without changing any value. */
	edit.event = now->master;
	edit.fields = 0;
	edit.rule = NULL;
	kept = NULL;
	made = NULL;
	error = ce_group_change(now, CE_REACH_ONE, name, &edit, NULL, &kept, &made);
	if (error != 0)
		return error;
	ce_group_free(made);

	/* Finds the changed turn of the name. */
	for (at = 0; at < kept->change_count; at++) {
		order = strcmp(kept->changes[at]->original, name);
		if (order == 0) {
			*group = kept;
			*turn = kept->changes[at];
			return 0;
		}
	}

	/* An event that happens once has no turns. */
	ce_group_free(kept);
	return ENOENT;
}

/* Gives an event one's own answer, among the people too. */
static void
overlay_answered(
	struct ce_event *event,
	unsigned answer)
{
	size_t at;

	event->answer = answer;
	for (at = 0; at < event->person_count; at++) {
		if (event->people[at].self != 0)
			event->people[at].answer = answer;
	}
}

/*
 * Reads new values onto an event.  fields gets the CE_F_ marks of what is in
 * them, and rule the rule without "RRULE:", "" for once, which the caller
 * releases.  The values of a creation may hold the added and removed days,
 * which are no fields of the event and are passed over.
 */
static int
overlay_values(
	struct mj_value *values,
	int creation,
	struct ce_event *event,
	unsigned *fields,
	char **rule)
{
	struct mj_value *value;
	int dates;
	int gone;
	int error;

	/* Each member is one field. */
	for (value = values->child; value != NULL; value = value->next) {
		dates = strcmp(value->key, "dates");
		gone = strcmp(value->key, "gone");
		if (creation != 0 && (dates == 0 || gone == 0))
			continue;
		error = overlay_field(value, event, fields, rule);
		if (error != 0)
			return error;
	}

	/* Succeeded: the values are on the event. */
	return 0;
}

/* Reads one field onto an event. */
static int
overlay_field(
	struct mj_value *value,
	struct ce_event *event,
	unsigned *fields,
	char **rule)
{
	int order;
	int error;

	/* Picks the field by its name; an unknown one is refused. */
	error = EINVAL;
	order = strcmp(value->key, "title");
	if (order == 0) {
		*fields |= CE_F_TITLE;
		error = overlay_text(value, &event->title);
	}
	order = strcmp(value->key, "place");
	if (order == 0) {
		*fields |= CE_F_PLACE;
		error = overlay_text(value, &event->place);
	}
	order = strcmp(value->key, "notes");
	if (order == 0) {
		*fields |= CE_F_NOTES;
		error = overlay_text(value, &event->notes);
	}
	order = strcmp(value->key, "when");
	if (order == 0) {
		*fields |= CE_F_WHEN;
		error = overlay_when(value, event);
	}
	order = strcmp(value->key, "rules");
	if (order == 0) {
		*fields |= CE_F_RULE;
		error = overlay_rules(value, rule);
	}
	order = strcmp(value->key, "alarms");
	if (order == 0) {
		*fields |= CE_F_ALARMS;
		error = overlay_alarms(value, event);
	}
	if (error != 0)
		return error;

	/* Succeeded: the field is on the event. */
	return 0;
}

/* Reads a title, place or notes. */
static int
overlay_text(
	struct mj_value *value,
	char **field)
{
	int error;

	if (value->type != MJ_STRING || value->text == NULL)
		return EINVAL;
	error = ce_event_text(field, value->text);
	if (error != 0)
		return error;

	/* Succeeded: the text is on the event. */
	return 0;
}

/* Reads the start and the end. */
static int
overlay_when(
	struct mj_value *value,
	struct ce_event *event)
{
	struct mj_value *time;
	int error;

	/* Both times must be there. */
	time = mj_get(value, "start");
	error = ce_when_from_json(time, &event->start);
	if (error != 0)
		return error;
	time = mj_get(value, "end");
	error = ce_when_from_json(time, &event->end);
	if (error != 0)
		return error;

	/* Succeeded: the times are on the event. */
	return 0;
}

/* Reads the rules of a change: none, or one line. */
static int
overlay_rules(
	struct mj_value *value,
	char **rule)
{
	struct mj_value *line;
	const char *text;
	int order;

	/* More than one rule cannot be put on a series. */
	if (value->type != MJ_ARRAY || *rule != NULL)
		return EINVAL;
	line = value->child;
	if (line != NULL && line->next != NULL)
		return EINVAL;

	/* No line is once only; a line is an RRULE without its name. */
	text = "";
	if (line != NULL) {
		if (line->type != MJ_STRING || line->text == NULL)
			return EINVAL;
		order = strncasecmp(line->text, "RRULE:", 6);
		if (order != 0)
			return EINVAL;
		text = line->text + 6;
	}
	*rule = strdup(text);
	if (*rule == NULL)
		return ENOMEM;

	/* Succeeded: the rule is the caller's. */
	return 0;
}

/* Reads the alarms: the calendar's own, or minutes before the start. */
static int
overlay_alarms(
	struct mj_value *value,
	struct ce_event *event)
{
	struct mj_value *minute;
	char *end;
	long number;
	unsigned count;
	int order;

	/* The word "default" takes the calendar's alarms. */
	if (value->type == MJ_STRING) {
		if (value->text == NULL)
			return EINVAL;
		order = strcmp(value->text, "default");
		if (order != 0)
			return EINVAL;
		event->marks &= ~(CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_ALARM_UNWRITTEN);
		event->marks |= CE_ALARM_DEFAULT;
		event->alarm_count = 0;
		return 0;
	}

	/* A list of minutes replaces what rang before. */
	if (value->type != MJ_ARRAY)
		return EINVAL;
	event->marks &= ~(CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_ALARM_UNWRITTEN);
	count = 0;
	for (minute = value->child; minute != NULL; minute = minute->next) {
		if (minute->type != MJ_NUMBER || minute->text == NULL || count >= CE_ALARM_MAX)
			return EINVAL;
		errno = 0;
		number = strtol(minute->text, &end, 10);
		if (errno != 0 || end == minute->text || *end != '\0')
			return EINVAL;
		if (number < -OVERLAY_ALARM_LIMIT || number > OVERLAY_ALARM_LIMIT)
			return EINVAL;
		event->alarms[count] = (int)number;
		count++;
	}
	event->alarm_count = count;
	if (count == 0)
		event->marks |= CE_ALARM_NONE;

	/* Succeeded: the alarms are on the event. */
	return 0;
}
