/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The members of a request's body made from Calendar's neutral fields
 * (graph-json.h).
 *
 * A start or end keeps the clock of the event's own zone, named by its
 * Windows name when it has one.  A moment whose zone nobody knows is told on
 * UTC, a time on the reader's own clock on the system's zone.  What Microsoft
 * Graph cannot hold is refused before anything is sent: added or removed days,
 * a rule that no pattern of the service says, and reminders that are all after
 * the start.
 */

#include "userland/desktop/calendarsync/graph-json.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendarsync/graph-rule.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* A time of the service: "YYYY-MM-DDTHH:MM:SS" and its end. */
#define JSON_CLOCK_ROOM		32

/* The words a change is refused with. */
static const char json_refused[] = "refused";
static const char json_rule[] = "rule";

static int json_side(struct mj_value *when, const char *key, struct ce_time *clock, const struct ce_zone **zone, int *all_day, const char **name, const char **word);
static const char *json_zone_name(const struct ce_zone *zone);
static int json_put_when(struct mj_value *when, struct mj_value *body, const char **word);
static int json_put_side(struct mj_value *body, const char *key, const struct ce_time *clock, const char *name);
static int json_put_alarms(struct mj_value *alarms, struct mj_value *body, const char **word);
static int json_put_rules(struct mj_value *rules, const struct cg_form *form, struct mj_value *body, const char **word);
static int json_put_text(struct mj_value *body, const char *key, const char *member, const char *text, const char *type);
static int json_attach(struct mj_value *object, const char *key, struct mj_value *value);
static int json_has_entries(struct mj_value *event, const char *key);

/*
 * Puts the fields of set that are there into body, in the order the service
 * reads them: the texts, the times, the reminder and the repetition.
 */
int
cg_put_fields(
	struct mj_value *set,
	const struct cg_form *form,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *field;
	int error;

	/* Refuses missing arguments. */
	if (word == NULL)
		return EINVAL;
	*word = NULL;
	if (set == NULL || set->type != MJ_OBJECT || form == NULL || body == NULL || body->type != MJ_OBJECT)
		return EINVAL;

	/* The title. */
	field = mj_get(set, "title");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = ol_json_set_text(body, "subject", field->text);
		if (error != 0)
			return error;
	}

	/* The notes, as plain text. */
	field = mj_get(set, "notes");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = json_put_text(body, "body", "content", field->text, "text");
		if (error != 0)
			return error;
	}

	/* The place, by its name alone. */
	field = mj_get(set, "place");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = json_put_text(body, "location", "displayName", field->text, NULL);
		if (error != 0)
			return error;
	}

	/* The start, the end and whether it lasts whole days. */
	field = mj_get(set, "when");
	if (field != NULL) {
		error = json_put_when(field, body, word);
		if (error != 0)
			return error;
	}

	/* The reminder. */
	field = mj_get(set, "alarms");
	if (field != NULL) {
		error = json_put_alarms(field, body, word);
		if (error != 0)
			return error;
	}

	/* The repetition. */
	field = mj_get(set, "rules");
	if (field != NULL) {
		error = json_put_rules(field, form, body, word);
		if (error != 0)
			return error;
	}

	/* Succeeded: the fields are in the body. */
	return 0;
}

/*
 * The body that creates the event of a waiting change.
 *
 * The change's uuid is the transactionId: the service keeps one event of the
 * two requests that carry the same one.
 */
int
cg_create_body(
	struct mj_value *event,
	const char *uuid,
	struct mj_value **body,
	const char **word)
{
	struct mj_value *when;
	struct mj_value *made;
	struct cg_form form;
	struct ce_time clock;
	int days;
	int error;

	/* Empties the outputs and refuses missing arguments. */
	if (body == NULL || word == NULL)
		return EINVAL;
	*body = NULL;
	*word = NULL;
	if (event == NULL || event->type != MJ_OBJECT || uuid == NULL || uuid[0] == '\0')
		return EINVAL;

	/* The service holds no added days, and removed turns are not sent yet. */
	days = json_has_entries(event, "dates");
	if (days == 0)
		days = json_has_entries(event, "gone");
	if (days != 0) {
		*word = json_rule;
		return ENOTSUP;
	}

	/* The rule counts from the start as it is sent. */
	when = mj_get(event, "when");
	error = cg_form_of(when, &clock, &form, word);
	if (error != 0)
		return error;

	/* The fields, then the mark of this change. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = cg_put_fields(event, &form, made, word);
	if (error == 0)
		error = ol_json_set_text(made, "transactionId", uuid);
	if (error != 0) {
		mj_free(made);
		return error;
	}

	/* Succeeded: the caller owns the body. */
	*body = made;
	return 0;
}

/*
 * Fills form with the start of a "when".
 *
 * The clock is written into *clock, which form->start points at; no rule is
 * taken away (remove_rule 0) unless the caller says so.
 */
int
cg_form_of(
	struct mj_value *when,
	struct ce_time *clock,
	struct cg_form *form,
	const char **word)
{
	const struct ce_zone *zone;
	const char *name;
	int all_day;
	int error;

	if (clock == NULL || form == NULL || word == NULL)
		return EINVAL;
	*word = NULL;
	error = json_side(when, "start", clock, &zone, &all_day, &name, word);
	if (error != 0)
		return error;
	memset(form, 0, sizeof(*form));
	form->start = clock;
	form->zone = zone;
	form->all_day = all_day;

	/* Succeeded: the form counts from the start. */
	return 0;
}

/* The zone name a rule of the form is sent with. */
const char *
cg_form_zone_name(
	const struct cg_form *form)
{
	const char *name;

	if (form->all_day != 0)
		return NULL;
	name = json_zone_name(form->zone);

	/* Succeeded: the name of the start's zone. */
	return name;
}

/*
 * Reads one side of a "when": the clock to send, the zone the clock is of
 * (NULL: a day-long event, or a moment told on UTC) and the zone's name.
 */
static int
json_side(
	struct mj_value *when,
	const char *key,
	struct ce_time *clock,
	const struct ce_zone **zone,
	int *all_day,
	const char **name,
	const char **word)
{
	struct mj_value *node;
	struct ce_when side;
	const struct ce_zone *system;
	int64_t instant;
	int east;
	int order;
	int error;

	/* The side as Calendar reads it. */
	if (when == NULL || when->type != MJ_OBJECT)
		return EINVAL;
	node = mj_get(when, key);
	error = ce_when_from_json(node, &side);
	if (error != 0)
		return error;
	*clock = side.clock;
	*all_day = side.all_day;
	*zone = NULL;
	system = ce_zone_system();

	/* A day has no zone of its own; the service wants one named all the same. */
	if (side.all_day != 0) {
		*name = json_zone_name(system);
		return 0;
	}

	/* A known zone keeps its clock. */
	if (side.zone != NULL) {
		*zone = side.zone;
		*name = json_zone_name(side.zone);
		return 0;
	}

	/* A zone nobody knows: its moment is told on UTC, and without one nothing can be said. */
	if (side.zone_name[0] != '\0') {
		if (side.instant == CE_NO_INSTANT) {
			*word = json_refused;
			return ENOTSUP;
		}
		ce_zone_clock(ce_zone_utc(), side.instant, clock, &east);
		*name = "UTC";
		return 0;
	}

	/* The reader's own clock is the system's zone, or else its moment on UTC. */
	*name = json_zone_name(system);
	if (system != NULL) {
		order = strcmp(*name, "UTC");
		if (order != 0) {
			*zone = system;
			return 0;
		}
		instant = ce_zone_instant(system, &side.clock, NULL);
		ce_zone_clock(ce_zone_utc(), instant, clock, &east);
	}

	/* Succeeded: the side is told on UTC. */
	return 0;
}

/* The name a zone is sent by: its Windows name, else its own, else "UTC". */
static const char *
json_zone_name(
	const struct ce_zone *zone)
{
	const char *name;
	const char *windows;

	name = ce_zone_name(zone);
	if (name == NULL || name[0] == '\0')
		return "UTC";
	windows = ce_zone_windows(name);
	if (windows != NULL)
		return windows;

	/* Succeeded: the zone's own name. */
	return name;
}

/* Puts "start", "end" and "isAllDay". */
static int
json_put_when(
	struct mj_value *when,
	struct mj_value *body,
	const char **word)
{
	struct ce_time start;
	struct ce_time end;
	const struct ce_zone *start_zone;
	const struct ce_zone *end_zone;
	const char *start_name;
	const char *end_name;
	int start_day;
	int end_day;
	int error;

	error = json_side(when, "start", &start, &start_zone, &start_day, &start_name, word);
	if (error != 0)
		return error;
	error = json_side(when, "end", &end, &end_zone, &end_day, &end_name, word);
	if (error != 0)
		return error;
	if (start_day != end_day)
		return EINVAL;

	/* All three go together: the service reads each against the others. */
	error = json_put_side(body, "start", &start, start_name);
	if (error != 0)
		return error;
	error = json_put_side(body, "end", &end, end_name);
	if (error != 0)
		return error;
	error = ol_json_set_boolean(body, "isAllDay", start_day);
	if (error != 0)
		return error;

	/* Succeeded: the times are in the body. */
	return 0;
}

/* Puts one time as {"dateTime","timeZone"}. */
static int
json_put_side(
	struct mj_value *body,
	const char *key,
	const struct ce_time *clock,
	const char *name)
{
	struct mj_value *side;
	char text[JSON_CLOCK_ROOM];
	int error;

	/* The clock of the zone, to the second. */
	(void)snprintf(text, sizeof(text), "%04u-%02u-%02uT%02u:%02u:%02u",
		       (unsigned)clock->year % 10000U, (unsigned)clock->month % 100U, (unsigned)clock->day % 100U,
		       (unsigned)clock->hour % 100U, (unsigned)clock->minute % 100U, (unsigned)clock->second % 100U);

	side = mj_new(MJ_OBJECT);
	if (side == NULL)
		return ENOMEM;
	error = ol_json_set_text(side, "dateTime", text);
	if (error == 0)
		error = ol_json_set_text(side, "timeZone", name);
	if (error != 0) {
		mj_free(side);
		return error;
	}
	error = json_attach(body, key, side);
	if (error != 0)
		return error;

	/* Succeeded: the time is in the body. */
	return 0;
}

/*
 * Puts the one reminder the service holds: none, or the one closest before
 * the start.  The calendar's own reminders ("default") are left to it.
 */
static int
json_put_alarms(
	struct mj_value *alarms,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *entry;
	char *end;
	long long minutes;
	long long nearest;
	size_t count;
	int order;
	int error;

	/* The calendar's own alarms are not written. */
	if (alarms->type == MJ_STRING && alarms->text != NULL) {
		order = strcmp(alarms->text, "default");
		if (order != 0)
			return EINVAL;
		return 0;
	}
	if (alarms->type != MJ_ARRAY)
		return EINVAL;

	/* The smallest number of minutes that is not after the start. */
	count = 0U;
	nearest = -1;
	for (entry = alarms->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_NUMBER || entry->text == NULL)
			return EINVAL;
		errno = 0;
		minutes = strtoll(entry->text, &end, 10);
		if (*end != '\0' || errno != 0)
			return EINVAL;
		count++;
		if (minutes >= 0 && (nearest < 0 || minutes < nearest))
			nearest = minutes;
	}
	if (count == 0U) {
		error = ol_json_set_boolean(body, "isReminderOn", 0);
		if (error != 0)
			return error;
		return 0;
	}

	/* Only reminders after the start would ring at a time nobody chose. */
	if (nearest < 0) {
		*word = json_refused;
		return ENOTSUP;
	}
	error = ol_json_set_boolean(body, "isReminderOn", 1);
	if (error != 0)
		return error;
	error = ol_json_set_integer(body, "reminderMinutesBeforeStart", nearest);
	if (error != 0)
		return error;

	/* Succeeded: the reminder is in the body. */
	return 0;
}

/* Puts "recurrence" of the one RRULE line, or null when a rule is taken away. */
static int
json_put_rules(
	struct mj_value *rules,
	const struct cg_form *form,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *entry;
	struct mj_value *none;
	struct mj_value *recurrence;
	struct ce_rule rule;
	const char *line;
	const char *value;
	const char *zone_name;
	int order;
	int error;

	if (rules->type != MJ_ARRAY)
		return EINVAL;

	/* One rule at most; days added or taken away cannot be sent. */
	line = NULL;
	for (entry = rules->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_STRING || entry->text == NULL)
			return EINVAL;
		order = strncasecmp(entry->text, "RRULE", 5U);
		if (line != NULL || order != 0 || (entry->text[5] != ':' && entry->text[5] != ';')) {
			*word = json_rule;
			return ENOTSUP;
		}
		line = entry->text;
	}

	/* No rule: nothing when creating, null when the rule is taken away. */
	if (line == NULL) {
		if (form->remove_rule == 0)
			return 0;
		none = mj_new(MJ_LITERAL);
		if (none == NULL)
			return ENOMEM;
		none->text = strdup("null");
		if (none->text == NULL) {
			mj_free(none);
			return ENOMEM;
		}
		error = json_attach(body, "recurrence", none);
		if (error != 0)
			return error;
		return 0;
	}

	/* The rule as Calendar reads it. */
	if (form->start == NULL)
		return EINVAL;
	value = strchr(line, ':');
	if (value == NULL) {
		*word = json_rule;
		return ENOTSUP;
	}
	error = ce_rule_read(value + 1, form->start, form->all_day, &rule);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		*word = json_rule;
		return ENOTSUP;
	}

	/* The service's pattern and range, in the zone of the start. */
	zone_name = cg_form_zone_name(form);
	recurrence = NULL;
	error = cg_rule_write(&rule, form->start, form->all_day, form->zone, zone_name, &recurrence);
	if (error == ENOTSUP || error == EINVAL) {
		*word = json_rule;
		return ENOTSUP;
	}
	if (error != 0)
		return error;
	error = json_attach(body, "recurrence", recurrence);
	if (error != 0)
		return error;

	/* Succeeded: the repetition is in the body. */
	return 0;
}

/* Puts {"contentType"?,member:text} under key. */
static int
json_put_text(
	struct mj_value *body,
	const char *key,
	const char *member,
	const char *text,
	const char *type)
{
	struct mj_value *object;
	int error;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = 0;
	if (type != NULL)
		error = ol_json_set_text(object, "contentType", type);
	if (error == 0)
		error = ol_json_set_text(object, member, text);
	if (error != 0) {
		mj_free(object);
		return error;
	}
	error = json_attach(body, key, object);
	if (error != 0)
		return error;

	/* Succeeded: the text is in the body. */
	return 0;
}

/* Attaches value under key, or frees it. */
static int
json_attach(
	struct mj_value *object,
	const char *key,
	struct mj_value *value)
{
	int error;

	error = mj_attach(object, key, value);
	if (error != 0) {
		mj_free(value);
		return error;
	}

	/* Succeeded: the object owns the value. */
	return 0;
}

/* Tells whether a member is a list with something in it. */
static int
json_has_entries(
	struct mj_value *event,
	const char *key)
{
	struct mj_value *list;

	list = mj_get(event, key);
	if (list == NULL || list->type != MJ_ARRAY)
		return 0;

	/* Succeeded: whether there is a first one. */
	return list->child != NULL;
}
