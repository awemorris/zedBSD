/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The body of a request made from Calendar's neutral fields
 * (google-json.h).
 *
 * A start or end is told with the offset its zone has at that moment and the
 * IANA name of the zone; a time on the reader's own clock is read on the
 * system's zone and told on UTC.  The removed and added turns of a series are
 * lines of its repetition, so a series whose times or rule change has all of
 * its lines made again, on the clock of its new zone.  What Google Calendar
 * cannot hold is refused before anything is sent.
 */

#include "userland/desktop/calendarsync/google-json.h"

#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The bytes of a uuid's text. */
#define JSON_UUID_LENGTH	36U

/* The room of a date and a time with an offset, or with the mark of UTC. */
#define JSON_TIME_ROOM		40

/* The most reminders of one event, and how far before its start one may ring. */
#define JSON_REMINDER_MAX	5U
#define JSON_MINUTES_MAX	40320L

/* The head of a repetition line that is a rule. */
#define JSON_RULE_HEAD		"RRULE:"
#define JSON_RULE_HEAD_LENGTH	6U
/* The end of a rule, inside its line. */
#define JSON_UNTIL_HEAD		"UNTIL="
#define JSON_UNTIL_HEAD_LENGTH	6U

/* The room of a line of days before its names, and of each of its names. */
#define JSON_DAYS_HEAD_ROOM	(CE_ZONE_NAME_ROOM + 32U)
#define JSON_DAYS_NAME_ROOM	(CE_NAME_ROOM + 2U)

/* The words a change is refused with. */
static const char json_refused[] = "refused";
static const char json_rule[] = "rule";

static int json_only_alarms(const struct gc_edit *edit);
static int json_texts(struct mj_value *values, struct mj_value *body);
static int json_description(struct mj_value *body, const char *notes);
static int json_has_markup(const char *text);
static int json_html(const char *text, char **html);
static int json_when_read(struct mj_value *when, struct ce_when *start, struct ce_when *end);
static int json_put_when(const struct ce_when *start, const struct ce_when *end, int changing, struct mj_value *body, const char **word);
static int json_put_time(const struct ce_when *when, int changing, const char *key, struct mj_value *body, const char **word);
static int json_time_members(const struct ce_when *when, int changing, struct mj_value *side, const char **word);
static int64_t json_wall(const struct ce_time *clock);
static int json_put_alarms(struct mj_value *alarms, struct mj_value *raw, struct mj_value *body, const char **word);
static int json_popups(struct mj_value *alarms, long *popups, size_t *count, const char **word);
static int json_minutes_order(const void *a, const void *b);
static size_t json_email_count(struct mj_value *raw);
static int json_popup_rows(struct mj_value *rows, const long *popups, size_t count);
static int json_email_rows(struct mj_value *rows, struct mj_value *raw);
static int json_reminder_row(struct mj_value *rows, const char *method, const char *minutes);
static int json_rule_count(struct mj_value *rules, size_t *count);
static int json_rule_lines(struct mj_value *rules, const struct ce_when *start, struct mj_value *lines);
static int json_rule_add(const char *line, const struct ce_when *start, struct mj_value *lines);
static int json_names_read(struct mj_value *list, int all_day, char (**names)[CE_NAME_ROOM], size_t *count);
static int json_day_lines(const char *property, const struct ce_when *start, char (*names)[CE_NAME_ROOM], size_t count, struct mj_value *lines, const char **word);
static int json_day_name(const char *name, const struct ce_when *start, char text[JSON_TIME_ROOM]);
static int json_name_order(const void *a, const void *b);
static int json_text_add(struct mj_value *array, const char *text);
static int json_null(struct mj_value *object, const char *key);
static int json_attach(struct mj_value *object, const char *key, struct mj_value *value);
static int json_series(const struct gc_edit *edit, const struct ce_when *start, const struct ce_when *end, struct mj_value *body, const char **word);
static int json_lay(const struct ce_group *group, struct mj_value *rules, const struct ce_when *start, const struct ce_when *end, struct ce_group **kept);
static int json_core_error(int error, const char **word);
static int json_recurrence(const struct gc_edit *edit, const struct ce_group *kept, struct mj_value *body, const char **word);
static int json_current_rules(const struct ce_item *item, const struct ce_when *start, struct mj_value *lines);
static int json_group_days(const struct ce_group *kept, struct mj_value *lines, const char **word);
static int json_same_start(const struct ce_when *one, const struct ce_when *other);

/*
 * Gives the id a new event is created with: "kl" and the hex digits of the
 * change's uuid, so that a creation sent twice makes one event.
 */
int
gc_event_id(
	const char *uuid,
	char id[35])
{
	const char *digits = "0123456789abcdef";
	size_t length;
	size_t used;
	size_t at;
	char byte;
	int hyphen;
	int value;

	/* Refuses missing arguments and a text of the wrong length. */
	if (uuid == NULL || id == NULL)
		return EINVAL;
	length = strlen(uuid);
	if (length != JSON_UUID_LENGTH)
		return EINVAL;

	/* The hyphens stand at their places; the rest are hex digits. */
	id[0] = 'k';
	id[1] = 'l';
	used = 2U;
	for (at = 0U; at < JSON_UUID_LENGTH; at++) {
		byte = uuid[at];
		hyphen = at == 8U || at == 13U || at == 18U || at == 23U;
		if (hyphen != 0) {
			if (byte != '-')
				return EINVAL;
			continue;
		}

		/* A digit of either case is written small. */
		if (byte >= '0' && byte <= '9') {
			value = byte - '0';
		} else if (byte >= 'a' && byte <= 'f') {
			value = byte - 'a' + 10;
		} else if (byte >= 'A' && byte <= 'F') {
			value = byte - 'A' + 10;
		} else {
			return EINVAL;
		}
		id[used] = digits[value];
		used++;
	}
	id[used] = '\0';

	/* Succeeded: the id is written. */
	return 0;
}

/*
 * Makes the body that creates the event of a waiting change.
 *
 * event holds the change's values, with "dates" and "gone" when a series was
 * parted.  *body is the caller's, NULL unless 0; *word is the reason to
 * refuse with when ENOTSUP is returned, else NULL.
 */
int
gc_create_body(
	struct mj_value *event,
	const char *uuid,
	struct mj_value **body,
	const char **word)
{
	struct mj_value *alarms;
	struct mj_value *rules;
	struct mj_value *made;
	struct mj_value *lines;
	struct ce_when start;
	struct ce_when end;
	char (*gone)[CE_NAME_ROOM];
	char (*dates)[CE_NAME_ROOM];
	char id[35];
	size_t rule_count;
	size_t gone_count;
	size_t date_count;
	int error;

	/* Empties the outputs and refuses missing arguments. */
	if (body == NULL || word == NULL)
		return EINVAL;
	*body = NULL;
	*word = NULL;
	if (event == NULL || event->type != MJ_OBJECT)
		return EINVAL;
	error = gc_event_id(uuid, id);
	if (error != 0)
		return error;

	/* The times, which every creation has. */
	error = json_when_read(mj_get(event, "when"), &start, &end);
	if (error != 0)
		return error;

	/* The rules, and the days a parted series carries. */
	rules = mj_get(event, "rules");
	error = json_rule_count(rules, &rule_count);
	if (error != 0)
		return error;
	gone = NULL;
	dates = NULL;
	gone_count = 0U;
	date_count = 0U;
	error = json_names_read(mj_get(event, "gone"), start.all_day, &gone, &gone_count);
	if (error == 0)
		error = json_names_read(mj_get(event, "dates"), start.all_day, &dates, &date_count);

	/* An event that happens once has no days added or removed. */
	if (error == 0 && rule_count == 0U && (gone_count != 0U || date_count != 0U))
		error = EINVAL;

	/* The id, the texts and the times, in the order of the service's event. */
	made = NULL;
	if (error == 0) {
		made = mj_new(MJ_OBJECT);
		if (made == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = ol_json_set_text(made, "id", id);
	if (error == 0)
		error = json_texts(event, made);
	if (error == 0)
		error = json_put_when(&start, &end, 0, made, word);

	/* The reminders; a new event has none of the service's own yet. */
	alarms = mj_get(event, "alarms");
	if (error == 0 && alarms != NULL)
		error = json_put_alarms(alarms, NULL, made, word);

	/* The repetition of a series: the rules, the removed days, the added ones. */
	lines = NULL;
	if (error == 0 && rule_count != 0U) {
		lines = mj_new(MJ_ARRAY);
		if (lines == NULL)
			error = ENOMEM;
		if (error == 0)
			error = json_rule_lines(rules, &start, lines);
		if (error == 0)
			error = json_day_lines("EXDATE", &start, gone, gone_count, lines, word);
		if (error == 0)
			error = json_day_lines("RDATE", &start, dates, date_count, lines, word);
		if (error == 0) {
			error = json_attach(made, "recurrence", lines);
			lines = NULL;
		}
	}

	/* The parts no longer needed, and a half made body. */
	free(gone);
	free(dates);
	mj_free(lines);
	if (error != 0) {
		mj_free(made);
		return error;
	}

	/* Succeeded: the caller owns the body. */
	*body = made;
	return 0;
}

/*
 * Makes the body that changes an event or one of its turns.
 *
 * A series whose times or rule change, or that is cut at a turn, has all of
 * its repetition made again from the series as the change leaves it.  *quiet
 * is 1 when only the reminders change, which nobody else needs to hear of.
 */
int
gc_edit_body(
	const struct gc_edit *edit,
	struct mj_value **body,
	int *quiet,
	const char **word)
{
	const struct ce_item *item;
	struct mj_value *alarms;
	struct mj_value *rules;
	struct mj_value *when;
	struct mj_value *made;
	struct ce_when start;
	struct ce_when end;
	int turn;
	int error;

	/* Empties the outputs and refuses missing arguments. */
	if (body == NULL || quiet == NULL || word == NULL)
		return EINVAL;
	*body = NULL;
	*quiet = 0;
	*word = NULL;
	if (edit == NULL || edit->items == NULL || edit->count == 0U)
		return EINVAL;
	if (edit->set == NULL || edit->set->type != MJ_OBJECT)
		return EINVAL;
	item = edit->items[0];
	if (item == NULL || item->event == NULL)
		return EINVAL;

	/* A turn has no rule of its own, and a cut takes no new times. */
	when = mj_get(edit->set, "when");
	rules = mj_get(edit->set, "rules");
	turn = item->kind == CE_ITEM_CHANGE;
	if (turn != 0 && (rules != NULL || edit->cut != NULL))
		return EINVAL;
	if (edit->cut != NULL && when != NULL)
		return EINVAL;

	/* The texts and the reminders, only those the change carries. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = json_texts(edit->set, made);
	alarms = mj_get(edit->set, "alarms");
	if (error == 0 && alarms != NULL)
		error = json_put_alarms(alarms, edit->raw, made, word);

	/* The new times as they were asked. */
	if (error == 0 && when != NULL) {
		error = json_when_read(when, &start, &end);
		if (error == 0)
			error = json_put_when(&start, &end, 1, made, word);
	}

	/* The repetition of a series whose times or rules move. */
	if (error == 0 && turn == 0 && (when != NULL || rules != NULL || edit->cut != NULL)) {
		if (when != NULL)
			error = json_series(edit, &start, &end, made, word);
		else
			error = json_series(edit, NULL, NULL, made, word);
	}

	/* Drops a half made body. */
	if (error != 0) {
		mj_free(made);
		return error;
	}

	/* Hands the body to the caller. */
	*quiet = json_only_alarms(edit);
	*body = made;

	/* Succeeded: the caller owns the body. */
	return 0;
}

/*
 * Makes the body of one's own answer to an invitation: only one's own row of
 * the people, which the service keeps with the others.
 */
int
gc_answer_body(
	const char *mail,
	unsigned answer,
	struct mj_value **body)
{
	static const char *const words[] = { "accepted", "tentative", "declined" };
	struct mj_value *made;
	struct mj_value *list;
	struct mj_value *row;
	int error;

	/* Empties the output and refuses a missing address or an unknown answer. */
	if (body == NULL)
		return EINVAL;
	*body = NULL;
	if (mail == NULL || mail[0] == '\0')
		return EINVAL;
	if (answer != CE_ANSWER_YES && answer != CE_ANSWER_MAYBE && answer != CE_ANSWER_NO)
		return EINVAL;

	/* The body, its list and the one row, each attached as soon as made. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	list = NULL;
	row = NULL;
	error = ol_json_set_boolean(made, "attendeesOmitted", 1);
	if (error == 0) {
		list = mj_new(MJ_ARRAY);
		if (list == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		error = json_attach(made, "attendees", list);
		if (error != 0)
			list = NULL;
	}
	if (error == 0) {
		row = mj_new(MJ_OBJECT);
		if (row == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		mj_append(list, row);
		error = ol_json_set_text(row, "email", mail);
	}
	if (error == 0)
		error = ol_json_set_text(row, "responseStatus", words[answer - CE_ANSWER_YES]);
	if (error != 0) {
		mj_free(made);
		return error;
	}

	/* Succeeded: the caller owns the body. */
	*body = made;
	return 0;
}

/*
 * Writes the original start of a turn the way the service is asked about it.
 *
 * name is the turn's name on the clock of its series, and series the start of
 * the series: a day gives "YYYY-MM-DD", a time the moment of UTC.  A series in
 * a zone nobody knows runs on the clock of UTC, as its names were read.
 */
int
gc_original_text(
	const char *name,
	const struct ce_when *series,
	char *text,
	size_t room)
{
	const struct ce_zone *zone;
	struct ce_time clock;
	struct ce_time moment;
	int64_t instant;
	int all_day;
	int length;
	int east;
	int error;

	/* Refuses missing arguments and a name of the wrong kind. */
	if (name == NULL || series == NULL || text == NULL || room == 0U)
		return EINVAL;
	text[0] = '\0';
	error = ce_name_read(name, &clock, &all_day);
	if (error != 0 || (all_day != 0) != (series->all_day != 0))
		return EINVAL;

	/* A day is its date. */
	if (all_day != 0) {
		length = snprintf(text, room, "%04d-%02d-%02d", clock.year, clock.month, clock.day);
		if (length < 0 || (size_t)length >= room)
			return EINVAL;
		return 0;
	}

	/* The zone of the series; a time of no zone is on the reader's clock. */
	zone = series->zone;
	if (zone == NULL && series->zone_name[0] != '\0')
		zone = ce_zone_utc();
	if (zone == NULL)
		zone = ce_zone_system();

	/* The moment of that clock, told on UTC. */
	instant = ce_zone_instant(zone, &clock, NULL);
	ce_zone_clock(ce_zone_utc(), instant, &moment, &east);
	length = snprintf(text, room, "%04d-%02d-%02dT%02d:%02d:%02dZ", moment.year, moment.month, moment.day, moment.hour, moment.minute, moment.second);
	if (length < 0 || (size_t)length >= room)
		return EINVAL;

	/* Succeeded: the text is written. */
	return 0;
}

/* Tells whether a change moves the reminders and nothing else. */
static int
json_only_alarms(
	const struct gc_edit *edit)
{
	struct mj_value *field;
	int reminders;
	int same;

	/* A cut takes turns away, which the others hear of. */
	if (edit->cut != NULL)
		return 0;

	/* Every member is looked at; an empty change tells nothing either way. */
	reminders = 0;
	for (field = edit->set->child; field != NULL; field = field->next) {
		same = strcmp(field->key, "alarms");
		if (same != 0)
			return 0;
		reminders = 1;
	}

	/* Succeeded: says whether there were reminders. */
	return reminders;
}

/* Puts the title, the place and the notes that are there into body. */
static int
json_texts(
	struct mj_value *values,
	struct mj_value *body)
{
	struct mj_value *field;
	int error;

	/* The title. */
	field = mj_get(values, "title");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = ol_json_set_text(body, "summary", field->text);
		if (error != 0)
			return error;
	}

	/* The place. */
	field = mj_get(values, "place");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = ol_json_set_text(body, "location", field->text);
		if (error != 0)
			return error;
	}

	/* The notes. */
	field = mj_get(values, "notes");
	if (field != NULL) {
		if (field->type != MJ_STRING || field->text == NULL)
			return EINVAL;
		error = json_description(body, field->text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the texts are in the body. */
	return 0;
}

/*
 * Puts the notes as the description.  The service shows a description as HTML,
 * so a text that looks like it is written as HTML, or its signs would be read
 * as decoration and lost.
 */
static int
json_description(
	struct mj_value *body,
	const char *notes)
{
	char *html;
	int markup;
	int error;

	/* Plain text goes as it is. */
	markup = json_has_markup(notes);
	if (markup == 0) {
		error = ol_json_set_text(body, "description", notes);
		if (error != 0)
			return error;
		return 0;
	}

	/* The other is wrapped and its signs named. */
	error = json_html(notes, &html);
	if (error != 0)
		return error;
	error = ol_json_set_text(body, "description", html);
	free(html);
	if (error != 0)
		return error;

	/* Succeeded: the description is HTML. */
	return 0;
}

/* Tells whether a text looks like HTML: a '<' with a '>' after it. */
static int
json_has_markup(
	const char *text)
{
	const char *open;
	const char *close;

	/* Looks for the first '<', then for a '>' past it. */
	open = strchr(text, '<');
	if (open == NULL)
		return 0;
	close = strchr(open + 1, '>');
	if (close == NULL)
		return 0;

	/* Succeeded: the text has a tag. */
	return 1;
}

/* Writes a text as the HTML that reads back as the same words. */
static int
json_html(
	const char *text,
	char **html)
{
	static const char open[] = "<span>";
	static const char close[] = "</span>";
	const char *piece;
	char *made;
	size_t length;
	size_t used;
	size_t size;
	size_t at;

	/* The longest piece a byte becomes is "&amp;". */
	*html = NULL;
	length = strlen(text);
	made = malloc(length * 5U + sizeof(open) + sizeof(close));
	if (made == NULL)
		return ENOMEM;
	memcpy(made, open, sizeof(open) - 1U);
	used = sizeof(open) - 1U;

	/* Names the signs of HTML and ends each line with a tag. */
	for (at = 0U; at < length; at++) {
		piece = NULL;
		if (text[at] == '&') {
			piece = "&amp;";
		} else if (text[at] == '<') {
			piece = "&lt;";
		} else if (text[at] == '>') {
			piece = "&gt;";
		} else if (text[at] == '\n') {
			piece = "<br>";
		}
		if (piece == NULL) {
			made[used] = text[at];
			used++;
			continue;
		}
		size = strlen(piece);
		memcpy(made + used, piece, size);
		used += size;
	}
	memcpy(made + used, close, sizeof(close));
	*html = made;

	/* Succeeded: the caller owns the HTML. */
	return 0;
}

/* Reads the start and the end of a "when". */
static int
json_when_read(
	struct mj_value *when,
	struct ce_when *start,
	struct ce_when *end)
{
	int error;

	/* Both times must be there. */
	if (when == NULL || when->type != MJ_OBJECT)
		return EINVAL;
	error = ce_when_from_json(mj_get(when, "start"), start);
	if (error != 0)
		return error;
	error = ce_when_from_json(mj_get(when, "end"), end);
	if (error != 0)
		return error;

	/* A day's end is a day, a time's a time. */
	if ((start->all_day != 0) != (end->all_day != 0))
		return EINVAL;

	/* Succeeded: the times are read. */
	return 0;
}

/* Puts the start and the end into body. */
static int
json_put_when(
	const struct ce_when *start,
	const struct ce_when *end,
	int changing,
	struct mj_value *body,
	const char **word)
{
	int error;

	/* The start, then the end. */
	error = json_put_time(start, changing, "start", body, word);
	if (error != 0)
		return error;
	error = json_put_time(end, changing, "end", body, word);
	if (error != 0)
		return error;

	/* Succeeded: both times are in the body. */
	return 0;
}

/* Puts one time under key. */
static int
json_put_time(
	const struct ce_when *when,
	int changing,
	const char *key,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *side;
	int error;

	/* Makes the object of the time and fills it. */
	side = mj_new(MJ_OBJECT);
	if (side == NULL)
		return ENOMEM;
	error = json_time_members(when, changing, side, word);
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
 * Fills the object of one time.  A change names the other form as null, so
 * that the service does not keep both.
 */
static int
json_time_members(
	const struct ce_when *when,
	int changing,
	struct mj_value *side,
	const char **word)
{
	const struct ce_zone *zone;
	struct ce_time clock;
	const char *name;
	char text[JSON_TIME_ROOM];
	int64_t instant;
	long minutes;
	long size;
	int east;
	int error;
	char sign;

	/* A day is its date; the end is the day after the last. */
	if (when->all_day != 0) {
		snprintf(text, sizeof(text), "%04d-%02d-%02d", when->clock.year, when->clock.month, when->clock.day);
		error = ol_json_set_text(side, "date", text);
		if (error == 0 && changing != 0)
			error = json_null(side, "dateTime");
		if (error == 0 && changing != 0)
			error = json_null(side, "timeZone");
		if (error != 0)
			return error;
		return 0;
	}

	/* A zone nobody knows cannot be named to the service. */
	zone = when->zone;
	if (zone == NULL && when->zone_name[0] != '\0') {
		*word = json_refused;
		return ENOTSUP;
	}

	/* A known zone keeps its clock; the reader's clock becomes UTC's. */
	clock = when->clock;
	if (zone != NULL) {
		instant = ce_zone_instant(zone, &clock, NULL);
		name = ce_zone_name(zone);
	} else {
		instant = ce_zone_instant(ce_zone_system(), &clock, NULL);
		ce_zone_clock(ce_zone_utc(), instant, &clock, &east);
		name = "UTC";
	}

	/* The offset is how far the clock is from the moment. */
	minutes = (long)((json_wall(&clock) - instant) / 60);
	sign = '+';
	size = minutes;
	if (minutes < 0) {
		sign = '-';
		size = -minutes;
	}
	snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d%c%02ld:%02ld", clock.year, clock.month, clock.day, clock.hour, clock.minute, clock.second, sign, size / 60, size % 60);

	/* The moment, the zone's name, and no date of a day. */
	error = ol_json_set_text(side, "dateTime", text);
	if (error == 0)
		error = ol_json_set_text(side, "timeZone", name);
	if (error == 0 && changing != 0)
		error = json_null(side, "date");
	if (error != 0)
		return error;

	/* Succeeded: the time is told. */
	return 0;
}

/* Gives a clock as seconds, taken as a clock of UTC. */
static int64_t
json_wall(
	const struct ce_time *clock)
{
	int64_t days;

	/* The days, then the time of the last one. */
	days = ce_days(clock->year, clock->month, clock->day);

	/* Succeeded: the seconds since the first day of 1970. */
	return days * 86400 + clock->hour * 3600 + clock->minute * 60 + clock->second;
}

/*
 * Puts the reminders.  The service's e-mail reminders, which Calendar does not
 * show, are kept as raw tells them.
 */
static int
json_put_alarms(
	struct mj_value *alarms,
	struct mj_value *raw,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *reminders;
	struct mj_value *rows;
	long popups[JSON_REMINDER_MAX];
	size_t count;
	size_t emails;
	int chosen;
	int same;
	int error;

	/* The calendar's own reminders, or a list of the event's. */
	count = 0U;
	chosen = 0;
	if (alarms->type == MJ_STRING) {
		if (alarms->text == NULL)
			return EINVAL;
		same = strcmp(alarms->text, "default");
		if (same != 0)
			return EINVAL;
		chosen = 1;
	} else {
		error = json_popups(alarms, popups, &count, word);
		if (error != 0)
			return error;
		emails = json_email_count(raw);
		if (count + emails > JSON_REMINDER_MAX) {
			*word = json_refused;
			return ENOTSUP;
		}
	}

	/* The object and its rows, each attached as soon as made. */
	reminders = mj_new(MJ_OBJECT);
	if (reminders == NULL)
		return ENOMEM;
	error = json_attach(body, "reminders", reminders);
	if (error != 0)
		return error;
	error = ol_json_set_boolean(reminders, "useDefault", chosen);
	if (error != 0)
		return error;
	rows = mj_new(MJ_ARRAY);
	if (rows == NULL)
		return ENOMEM;
	error = json_attach(reminders, "overrides", rows);
	if (error != 0)
		return error;

	/* The calendar's own have no row of the event. */
	if (chosen != 0)
		return 0;

	/* The minutes before the start, then the e-mail rows. */
	error = json_popup_rows(rows, popups, count);
	if (error != 0)
		return error;
	error = json_email_rows(rows, raw);
	if (error != 0)
		return error;

	/* Succeeded: the reminders are in the body. */
	return 0;
}

/*
 * Reads the minutes of a list of reminders, each once, the closest first.  One
 * after the start, one over four weeks before, and more than the service holds
 * are refused.
 */
static int
json_popups(
	struct mj_value *alarms,
	long *popups,
	size_t *count,
	const char **word)
{
	struct mj_value *minute;
	char *end;
	long number;
	size_t used;
	size_t at;

	/* Only a list is read. */
	if (alarms->type != MJ_ARRAY)
		return EINVAL;

	/* Takes the numbers one by one. */
	used = 0U;
	for (minute = alarms->child; minute != NULL; minute = minute->next) {
		if (minute->type != MJ_NUMBER || minute->text == NULL)
			return EINVAL;
		errno = 0;
		number = strtol(minute->text, &end, 10);
		if (errno != 0 || end == minute->text || *end != '\0')
			return EINVAL;
		if (number < 0 || number > JSON_MINUTES_MAX) {
			*word = json_refused;
			return ENOTSUP;
		}

		/* A minute already told rings once. */
		for (at = 0U; at < used; at++) {
			if (popups[at] == number)
				break;
		}
		if (at < used)
			continue;
		if (used == JSON_REMINDER_MAX) {
			*word = json_refused;
			return ENOTSUP;
		}
		popups[used] = number;
		used++;
	}
	qsort(popups, used, sizeof(popups[0]), json_minutes_order);
	*count = used;

	/* Succeeded: the minutes are read. */
	return 0;
}

/* Orders two numbers of minutes. */
static int
json_minutes_order(
	const void *a,
	const void *b)
{
	long one;
	long other;

	one = *(const long *)a;
	other = *(const long *)b;
	if (one < other)
		return -1;
	if (one > other)
		return 1;

	/* Succeeded: the two are the same. */
	return 0;
}

/* Counts the e-mail reminders the service has for the event. */
static size_t
json_email_count(
	struct mj_value *raw)
{
	struct mj_value *rows;
	struct mj_value *row;
	const char *method;
	size_t count;
	int same;

	/* An event with no reminders of its own has none. */
	rows = ol_json_array(ol_json_object(raw, "reminders"), "overrides");
	if (rows == NULL)
		return 0U;

	/* Counts the rows of the e-mail method. */
	count = 0U;
	for (row = rows->child; row != NULL; row = row->next) {
		method = ol_json_text(row, "method");
		if (method == NULL)
			continue;
		same = strcmp(method, "email");
		if (same == 0)
			count++;
	}

	/* Succeeded: the number of them. */
	return count;
}

/* Adds one popup row for each number of minutes. */
static int
json_popup_rows(
	struct mj_value *rows,
	const long *popups,
	size_t count)
{
	char text[32];
	size_t at;
	int error;

	/* Each in the order given. */
	for (at = 0U; at < count; at++) {
		snprintf(text, sizeof(text), "%ld", popups[at]);
		error = json_reminder_row(rows, "popup", text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the rows are added. */
	return 0;
}

/* Adds the service's e-mail reminders as it told them. */
static int
json_email_rows(
	struct mj_value *rows,
	struct mj_value *raw)
{
	struct mj_value *told;
	struct mj_value *row;
	struct mj_value *minutes;
	const char *method;
	int same;
	int error;

	/* Nothing told, nothing kept. */
	told = ol_json_array(ol_json_object(raw, "reminders"), "overrides");
	if (told == NULL)
		return 0;

	/* Copies the rows of the e-mail method. */
	for (row = told->child; row != NULL; row = row->next) {
		method = ol_json_text(row, "method");
		if (method == NULL)
			continue;
		same = strcmp(method, "email");
		if (same != 0)
			continue;
		minutes = mj_get(row, "minutes");
		if (minutes == NULL || minutes->type != MJ_NUMBER)
			continue;
		error = json_reminder_row(rows, "email", minutes->text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the e-mail rows are kept. */
	return 0;
}

/* Adds one reminder, {"method","minutes"}, to the rows. */
static int
json_reminder_row(
	struct mj_value *rows,
	const char *method,
	const char *minutes)
{
	struct mj_value *row;
	int error;

	/* The row belongs to the list as soon as it is made. */
	row = mj_new(MJ_OBJECT);
	if (row == NULL)
		return ENOMEM;
	mj_append(rows, row);

	/* Its method, then its minutes as the number's text. */
	error = ol_json_set_text(row, "method", method);
	if (error != 0)
		return error;
	error = mj_set(row, "minutes", MJ_NUMBER, minutes);
	if (error != 0)
		return error;

	/* Succeeded: the reminder is a row. */
	return 0;
}

/* Checks the rules of a change and counts them; NULL and null are none. */
static int
json_rule_count(
	struct mj_value *rules,
	size_t *count)
{
	struct mj_value *line;
	size_t found;
	int order;

	/* No rules at all, or null. */
	*count = 0U;
	if (rules == NULL || rules->type == MJ_LITERAL)
		return 0;
	if (rules->type != MJ_ARRAY)
		return EINVAL;

	/* Each line is an RRULE. */
	found = 0U;
	for (line = rules->child; line != NULL; line = line->next) {
		if (line->type != MJ_STRING || line->text == NULL)
			return EINVAL;
		order = strncasecmp(line->text, JSON_RULE_HEAD, JSON_RULE_HEAD_LENGTH);
		if (order != 0)
			return EINVAL;
		found++;
	}
	*count = found;

	/* Succeeded: the rules can be told. */
	return 0;
}

/* Adds the lines of checked rules of a series with the start. */
static int
json_rule_lines(
	struct mj_value *rules,
	const struct ce_when *start,
	struct mj_value *lines)
{
	struct mj_value *line;
	int error;

	/* Nothing to add for no rules. */
	if (rules == NULL || rules->type != MJ_ARRAY)
		return 0;
	for (line = rules->child; line != NULL; line = line->next) {
		error = json_rule_add(line->text, start, lines);
		if (error != 0)
			return error;
	}

	/* Succeeded: the rules are lines. */
	return 0;
}

/*
 * Adds one rule line.  An UNTIL with a time and no mark of UTC is on the
 * start's clock, the system's zone for a floating one; RFC 5545 has it told
 * on UTC.  A date on a series of times is the whole of that day, as RFC 5545
 * has UNTIL of the start's kind.
 */
static int
json_rule_add(
	const char *line,
	const struct ce_when *start,
	struct mj_value *lines)
{
	const struct ce_zone *zone;
	struct ce_time clock;
	struct ce_time moment;
	const char *until;
	char name[CE_NAME_ROOM];
	char *made;
	int64_t instant;
	size_t length;
	size_t room;
	int all_day;
	int order;
	int east;
	int error;

	/* The value of UNTIL, which follows the head or a ';'. */
	until = line + JSON_RULE_HEAD_LENGTH;
	while (until != NULL) {
		order = strncasecmp(until, JSON_UNTIL_HEAD, JSON_UNTIL_HEAD_LENGTH);
		if (order == 0)
			break;
		until = strchr(until, ';');
		if (until != NULL)
			until++;
	}

	/* Only a value without the mark of UTC is changed. */
	length = 0U;
	error = ENOENT;
	all_day = 1;
	if (until != NULL) {
		until += JSON_UNTIL_HEAD_LENGTH;
		length = strcspn(until, ";");
		if (length > 0U && length < sizeof(name) && until[length - 1U] != 'Z') {
			memcpy(name, until, length);
			name[length] = '\0';
			error = ce_name_read(name, &clock, &all_day);
		}
	}
	if (error == 0 && all_day != 0 && start->all_day == 0) {
		clock.hour = 23;
		clock.minute = 59;
		clock.second = 59;
		all_day = 0;
	}
	if (error != 0 || all_day != 0) {
		error = json_text_add(lines, line);
		if (error != 0)
			return error;
		return 0;
	}

	/* The same moment on UTC's clock. */
	zone = start->zone;
	if (zone == NULL)
		zone = ce_zone_system();
	instant = ce_zone_instant(zone, &clock, NULL);
	ce_zone_clock(ce_zone_utc(), instant, &moment, &east);
	room = strlen(line) + sizeof(name);
	made = malloc(room);
	if (made == NULL)
		return ENOMEM;
	snprintf(made, room, "%.*s%04d%02d%02dT%02d%02d%02dZ%s", (int)(until - line), line, moment.year, moment.month, moment.day, moment.hour, moment.minute, moment.second, until + length);
	error = json_text_add(lines, made);
	free(made);
	if (error != 0)
		return error;

	/* Succeeded: the rule is told on UTC. */
	return 0;
}

/*
 * Reads the names of days of a creation, NULL for none.  Each is of the same
 * kind as the start.
 */
static int
json_names_read(
	struct mj_value *list,
	int all_day,
	char (**names)[CE_NAME_ROOM],
	size_t *count)
{
	struct mj_value *name;
	struct ce_time clock;
	char (*made)[CE_NAME_ROOM];
	size_t found;
	size_t used;
	int day;
	int error;

	/* No list is no names. */
	*names = NULL;
	*count = 0U;
	if (list == NULL)
		return 0;
	if (list->type != MJ_ARRAY)
		return EINVAL;

	/* Counts and checks them before making room. */
	found = 0U;
	for (name = list->child; name != NULL; name = name->next) {
		if (name->type != MJ_STRING || name->text == NULL || found >= CE_DATE_MAX)
			return EINVAL;
		error = ce_name_read(name->text, &clock, &day);
		if (error != 0 || (day != 0) != (all_day != 0))
			return EINVAL;
		found++;
	}
	if (found == 0U)
		return 0;

	/* Copies them. */
	made = calloc(found, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	used = 0U;
	for (name = list->child; name != NULL; name = name->next) {
		snprintf(made[used], sizeof(made[used]), "%s", name->text);
		used++;
	}
	*names = made;
	*count = found;

	/* Succeeded: the caller owns the names. */
	return 0;
}

/*
 * Adds one line of days, "EXDATE" or "RDATE", of the names on the clock of the
 * series that starts at start: each once and in time order.  names is sorted
 * in place.  No names give no line.
 */
static int
json_day_lines(
	const char *property,
	const struct ce_when *start,
	char (*names)[CE_NAME_ROOM],
	size_t count,
	struct mj_value *lines,
	const char **word)
{
	char text[JSON_TIME_ROOM];
	char *line;
	size_t room;
	size_t used;
	size_t at;
	int same;
	int length;
	int error;

	/* Nothing to say. */
	if (count == 0U)
		return 0;

	/* A zone nobody knows cannot be named to the service. */
	if (start->all_day == 0 && start->zone == NULL && start->zone_name[0] != '\0') {
		*word = json_rule;
		return ENOTSUP;
	}
	qsort(names, count, sizeof(names[0]), json_name_order);

	/* The head says how the names are read. */
	room = JSON_DAYS_HEAD_ROOM + count * JSON_DAYS_NAME_ROOM;
	line = malloc(room);
	if (line == NULL)
		return ENOMEM;
	if (start->all_day != 0) {
		length = snprintf(line, room, "%s;VALUE=DATE:", property);
	} else if (start->zone != NULL) {
		length = snprintf(line, room, "%s;TZID=%s:", property, ce_zone_name(start->zone));
	} else {
		length = snprintf(line, room, "%s:", property);
	}
	used = (size_t)length;

	/* Each name once, with a comma between. */
	for (at = 0U; at < count; at++) {
		if (at != 0U) {
			same = strcmp(names[at - 1U], names[at]);
			if (same == 0)
				continue;
		}
		error = json_day_name(names[at], start, text);
		if (error != 0) {
			free(line);
			return error;
		}
		if (at != 0U) {
			line[used] = ',';
			used++;
		}
		length = snprintf(line + used, room - used, "%s", text);
		used += (size_t)length;
	}

	/* The line goes into the list. */
	error = json_text_add(lines, line);
	free(line);
	if (error != 0)
		return error;

	/* Succeeded: the days are a line. */
	return 0;
}

/*
 * Writes one name as the line tells it: a time of no zone as the moment of
 * UTC, any other as it is.
 */
static int
json_day_name(
	const char *name,
	const struct ce_when *start,
	char text[JSON_TIME_ROOM])
{
	struct ce_time clock;
	struct ce_time moment;
	int64_t instant;
	int all_day;
	int east;
	int error;

	/* The name must be of the kind of the start. */
	error = ce_name_read(name, &clock, &all_day);
	if (error != 0 || (all_day != 0) != (start->all_day != 0))
		return EINVAL;

	/* A day, or a time of a named zone, stands on its clock. */
	if (all_day != 0 || start->zone != NULL) {
		snprintf(text, JSON_TIME_ROOM, "%s", name);
		return 0;
	}

	/* The reader's clock is told as UTC's. */
	instant = ce_zone_instant(ce_zone_system(), &clock, NULL);
	ce_zone_clock(ce_zone_utc(), instant, &moment, &east);
	snprintf(text, JSON_TIME_ROOM, "%04d%02d%02dT%02d%02d%02dZ", moment.year, moment.month, moment.day, moment.hour, moment.minute, moment.second);

	/* Succeeded: the moment is written. */
	return 0;
}

/* Orders two names, which sort by their letters as by their times. */
static int
json_name_order(
	const void *a,
	const void *b)
{
	int order;

	order = strcmp(a, b);

	/* Succeeded: the order of the two. */
	return order;
}

/* Adds a string to a list. */
static int
json_text_add(
	struct mj_value *array,
	const char *text)
{
	struct mj_value *value;

	/* The list owns the string as soon as it is made. */
	value = mj_new(MJ_STRING);
	if (value == NULL)
		return ENOMEM;
	mj_append(array, value);
	value->text = strdup(text);
	if (value->text == NULL)
		return ENOMEM;

	/* Succeeded: the string is in the list. */
	return 0;
}

/* Puts null under key. */
static int
json_null(
	struct mj_value *object,
	const char *key)
{
	int error;

	/* A literal of the writer. */
	error = mj_set(object, key, MJ_LITERAL, "null");
	if (error != 0)
		return error;

	/* Succeeded: the member is null. */
	return 0;
}

/* Adds a value to an object, releasing it when it cannot be added. */
static int
json_attach(
	struct mj_value *object,
	const char *key,
	struct mj_value *value)
{
	int error;

	/* The value is the object's only when the attaching worked. */
	error = mj_attach(object, key, value);
	if (error != 0) {
		mj_free(value);
		return error;
	}

	/* Succeeded: the object owns the value. */
	return 0;
}

/*
 * Puts the repetition the series has after the change into body.
 *
 * The change is run on the series with the same arithmetic that shows it, so
 * that the removed and added turns move as the user saw them move.  start and
 * end are the new times, or NULL when the change carries none.
 */
static int
json_series(
	const struct gc_edit *edit,
	const struct ce_when *start,
	const struct ce_when *end,
	struct mj_value *body,
	const char **word)
{
	const struct ce_item *item;
	struct ce_group *group;
	struct ce_group *kept;
	struct mj_value *rules;
	int was_series;
	int series;
	int same;
	int error;

	/* A rule the service told only in part cannot be made again. */
	item = edit->items[0];
	if (item->partly != 0) {
		*word = json_rule;
		return ENOTSUP;
	}

	/* The series as the service has it, with its removed turns. */
	group = NULL;
	error = ce_items_group(edit->items, edit->count, &group);
	if (error != 0)
		return json_core_error(error, word);
	was_series = item->kind == CE_ITEM_SERIES;

	/* A series whose turns could not be walked cannot be changed. */
	if (was_series != 0 && group->partly != 0U) {
		ce_group_free(group);
		*word = json_rule;
		return ENOTSUP;
	}

	/* The cut or the new values are laid on it. */
	kept = NULL;
	if (edit->cut != NULL) {
		error = ce_group_remove(group, CE_REACH_LATER, edit->cut, &kept);
	} else {
		rules = mj_get(edit->set, "rules");
		error = json_lay(group, rules, start, end, &kept);
	}
	ce_group_free(group);
	if (error != 0)
		return json_core_error(error, word);

	/* A cut that leaves nothing is a removal, which this is not. */
	if (kept == NULL) {
		*word = json_rule;
		return ENOTSUP;
	}

	/* The repetition is taken away, or made again whole. */
	series = kept->rule_count != 0U || kept->date_count != 0U || kept->spread != 0;
	error = 0;
	if (series == 0 && was_series != 0) {
		error = json_null(body, "recurrence");
	} else if (series != 0) {
		error = json_recurrence(edit, kept, body, word);
	}

	/* The series must start where the user put it. */
	if (error == 0 && start != NULL) {
		same = json_same_start(&kept->master->start, start);
		if (same == 0) {
			*word = json_rule;
			error = ENOTSUP;
		}
	}
	ce_group_free(kept);
	if (error != 0)
		return error;

	/* Succeeded: the repetition is in the body. */
	return 0;
}

/*
 * Lays the new times and rules on the whole series, the way the change was
 * made and is shown.  *kept is the caller's.
 */
static int
json_lay(
	const struct ce_group *group,
	struct mj_value *rules,
	const struct ce_when *start,
	const struct ce_when *end,
	struct ce_group **kept)
{
	struct ce_group *made;
	struct ce_event *event;
	struct ce_edit edit;
	const char *rule;
	size_t count;
	int error;

	/* The new values go onto a copy of the master. */
	event = NULL;
	error = ce_event_copy(group->master, &event);
	if (error != 0)
		return error;
	edit.event = event;
	edit.fields = 0U;
	edit.rule = NULL;
	if (start != NULL) {
		event->start = *start;
		event->end = *end;
		edit.fields |= CE_F_WHEN;
	}

	/* The arithmetic puts one rule on a series, or takes it away. */
	rule = "";
	if (rules != NULL) {
		error = json_rule_count(rules, &count);
		if (error == 0 && count > 1U)
			error = ENOTSUP;
		if (error == 0 && count == 1U)
			rule = rules->child->text + JSON_RULE_HEAD_LENGTH;
		edit.fields |= CE_F_RULE;
		edit.rule = rule;
	}

	/* The whole series takes them. */
	made = NULL;
	if (error == 0)
		error = ce_group_change(group, CE_REACH_ALL, NULL, &edit, NULL, kept, &made);
	ce_event_free(event);
	if (error != 0)
		return error;
	ce_group_free(made);

	/* Succeeded: the caller owns the changed series. */
	return 0;
}

/* Turns a series the arithmetic cannot change into the word to refuse with. */
static int
json_core_error(
	int error,
	const char **word)
{
	if (error == ENOTSUP || error == EDOM || error == ENOENT) {
		*word = json_rule;
		return ENOTSUP;
	}

	/* Succeeded: anything else is told as it is. */
	return error;
}

/*
 * Puts "recurrence" of the series as it is after the change: its rules, then
 * the removed turns, then the added ones.
 */
static int
json_recurrence(
	const struct gc_edit *edit,
	const struct ce_group *kept,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *rules;
	struct mj_value *lines;
	size_t count;
	int error;

	/* The list of the lines. */
	lines = mj_new(MJ_ARRAY);
	if (lines == NULL)
		return ENOMEM;

	/* The change's rules, or those the service has now. */
	rules = mj_get(edit->set, "rules");
	if (rules != NULL) {
		error = json_rule_count(rules, &count);
		if (error == 0)
			error = json_rule_lines(rules, &kept->master->start, lines);
	} else {
		error = json_current_rules(edit->items[0], &kept->master->start, lines);
	}

	/* The days of the series as it now is. */
	if (error == 0)
		error = json_group_days(kept, lines, word);
	if (error != 0) {
		mj_free(lines);
		return error;
	}
	error = json_attach(body, "recurrence", lines);
	if (error != 0)
		return error;

	/* Succeeded: the body has the repetition. */
	return 0;
}

/* Adds the rule lines the item holds, of a series with the start. */
static int
json_current_rules(
	const struct ce_item *item,
	const struct ce_when *start,
	struct mj_value *lines)
{
	size_t at;
	int order;
	int error;

	/* The removed and added days are made anew from the series. */
	for (at = 0U; at < item->rule_count; at++) {
		order = strncasecmp(item->rules[at], JSON_RULE_HEAD, JSON_RULE_HEAD_LENGTH);
		if (order != 0)
			continue;
		error = json_rule_add(item->rules[at], start, lines);
		if (error != 0)
			return error;
	}

	/* Succeeded: the rules are lines. */
	return 0;
}

/* Adds the lines of the removed and added days of a series, on its clock. */
static int
json_group_days(
	const struct ce_group *kept,
	struct mj_value *lines,
	const char **word)
{
	const struct ce_when *start;
	char (*gone)[CE_NAME_ROOM];
	char (*dates)[CE_NAME_ROOM];
	size_t at;
	int error;

	/* Copies of the names, which the lines sort. */
	start = &kept->master->start;
	gone = NULL;
	dates = NULL;
	error = 0;
	if (kept->gone_count != 0U) {
		gone = calloc(kept->gone_count, sizeof(*gone));
		if (gone == NULL)
			return ENOMEM;
		memcpy(gone, kept->gone, kept->gone_count * sizeof(*gone));
	}
	if (kept->date_count != 0U) {
		dates = calloc(kept->date_count, sizeof(*dates));
		if (dates == NULL) {
			free(gone);
			return ENOMEM;
		}
		for (at = 0U; at < kept->date_count && error == 0; at++)
			error = ce_name_of(&kept->dates[at], start->all_day, dates[at]);
	}

	/* The removed days come first, then the added ones. */
	if (error == 0)
		error = json_day_lines("EXDATE", start, gone, kept->gone_count, lines, word);
	if (error == 0)
		error = json_day_lines("RDATE", start, dates, kept->date_count, lines, word);
	free(gone);
	free(dates);
	if (error != 0)
		return error;

	/* Succeeded: the days are lines. */
	return 0;
}

/* Tells whether two starts are the same clock of the same zone. */
static int
json_same_start(
	const struct ce_when *one,
	const struct ce_when *other)
{
	int order;

	/* A day is its date. */
	if ((one->all_day != 0) != (other->all_day != 0))
		return 0;
	if (one->clock.year != other->clock.year || one->clock.month != other->clock.month || one->clock.day != other->clock.day)
		return 0;
	if (one->all_day != 0)
		return 1;

	/* A time also has its clock and its zone's name. */
	if (one->clock.hour != other->clock.hour || one->clock.minute != other->clock.minute || one->clock.second != other->clock.second)
		return 0;
	order = strcmp(one->zone_name, other->zone_name);

	/* Succeeded: says whether the zones are named alike. */
	return order == 0;
}
