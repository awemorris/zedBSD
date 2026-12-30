/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph's events and calendars as records of Calendar's table
 * (graph-event.h).
 *
 * The service tells each element as one of four things: an event that happens
 * once, the master of a series, a turn it spread from a series, or a changed
 * turn.  Times come as clocks of UTC; the zone the event was made in gives the
 * clock the record holds.  A turn is named by its original start on the clock
 * of its series, so that the name stays the same when the turn is moved.
 *
 * A field of the wrong type is taken as missing, except an id and a time,
 * without which there is no event to keep.
 *
 * The master of a series also lists the days of the turns removed from it,
 * which follow its rule as one EXDATE line.
 */

#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/calendarsync/graph-rule.h"
#include "userland/desktop/calendarsync/notes.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The longest id an element or a calendar is taken with. */
#define GRAPH_ID_MAX		2048U

/* The bytes of a date and a time, "YYYY-MM-DDTHH:MM:SS". */
#define GRAPH_CLOCK_LENGTH	19U

/* The most one repetition line takes. */
#define GRAPH_RULE_ROOM		512U

/* The head of a key of an item. */
#define GRAPH_KEY_ROOM		(CE_ITEM_SERIES_MAX + 1U)

/* One person of an event while the list is put together.  The texts are the JSON's. */
struct graph_person {
	const char *name;
	const char *mail;
	unsigned answer;
	unsigned part;
	int self;
	int host;
};

/* One word of the service and the value it stands for. */
struct graph_word {
	const char *word;
	unsigned value;
};

/* The service's words of an answer. */
static const struct graph_word graph_answers[] = {
	{ "accepted", CE_ANSWER_YES },
	{ "tentativelyAccepted", CE_ANSWER_MAYBE },
	{ "declined", CE_ANSWER_NO }
};

/* The service's words of a part in a meeting. */
static const struct graph_word graph_parts[] = {
	{ "optional", CE_PART_MAY },
	{ "resource", CE_PART_ROOM }
};

/* The service's words of how a time shows, but the busy one. */
static const struct graph_word graph_shows[] = {
	{ "free", CE_SHOW_FREE },
	{ "tentative", CE_SHOW_TENTATIVE },
	{ "oof", CE_SHOW_AWAY },
	{ "workingElsewhere", CE_SHOW_ELSEWHERE }
};

/* The service's names of a calendar's colours. */
static const struct graph_word graph_colors[] = {
	{ "lightBlue", 0x4F9BE8U },
	{ "lightGreen", 0x4CAF6AU },
	{ "lightOrange", 0xE8913AU },
	{ "lightGray", 0x8A8F98U },
	{ "lightYellow", 0xC9A227U },
	{ "lightTeal", 0x2BA7A0U },
	{ "lightPink", 0xD9659DU },
	{ "lightBrown", 0x9A6B4FU },
	{ "lightRed", 0xD9534FU }
};

static const char *graph_string(struct mj_value *object, const char *key);
static int graph_flag(struct mj_value *object, const char *key);
static int graph_word_find(const struct graph_word *words, size_t count, const char *word, unsigned *value);
static unsigned graph_kind(struct mj_value *json, const struct cg_head *head);
static int graph_names(struct mj_value *json, const struct cg_head *head, const struct cg_where *where, struct ce_item *item);
static int graph_series_key(const struct cg_head *head, const char *stream, struct ce_item *item);
static int graph_clock_read(const char *text, int64_t *wall);
static const struct ce_zone *graph_zone_find(const char *name);
static int graph_moment(struct mj_value *json, const char *key, int all_day, int64_t *wall, int64_t *instant);
static const char *graph_zone_label(struct mj_value *json, const char *key);
static void graph_when_set(struct ce_when *when, int all_day, int64_t wall, int64_t instant, const char *label);
static int graph_times(struct mj_value *json, struct ce_event *event);
static int graph_original(struct mj_value *json, const struct cg_where *where, struct ce_event *event);
static int graph_person_read(struct mj_value *entry, struct graph_person *person);
static void graph_people_collect(struct mj_value *json, const char *address, struct graph_person *people, size_t *count);
static int graph_people_keep(const struct graph_person *people, size_t count, struct ce_event *event);
static int graph_people(struct mj_value *json, const struct cg_where *where, struct ce_event *event, int *others);
static void graph_abilities(struct mj_value *json, const struct cg_where *where, int others, struct ce_item *item);
static int graph_lines(const char *content, char **text);
static int graph_notes(struct mj_value *json, struct ce_event *event);
static int graph_texts(struct mj_value *json, struct ce_event *event);
static void graph_extras(struct mj_value *json, struct ce_event *event);
static int graph_rules(struct mj_value *json, struct ce_item *item);
static int graph_cancelled(struct mj_value *json, struct ce_item *item);
static int graph_name_order(const void *left, const void *right);
static int graph_hex(const char *text, uint32_t *color);
static void graph_color(struct mj_value *json, struct ce_calendar *calendar);

/*
 * Tells what an element of a page is.
 *
 * The texts of the head are the JSON's.  EINVAL says that the element has no
 * id that can be used.
 */
int
cg_event_head(
	struct mj_value *json,
	struct cg_head *head)
{
	struct mj_value *removed;
	const char *id;
	const char *type;
	const char *master;
	size_t length;
	int same;

	/* Refuses missing arguments and empties the head. */
	if (head == NULL)
		return EINVAL;
	memset(head, 0, sizeof(*head));

	/* Refuses an id that is missing, empty or too long. */
	id = graph_string(json, "id");
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length > GRAPH_ID_MAX)
		return EINVAL;
	head->id = id;

	/* An element with the removed member is gone at the service. */
	removed = NULL;
	if (json->type == MJ_OBJECT)
		removed = mj_get(json, "@removed");
	if (removed != NULL && removed->type != MJ_LITERAL)
		head->removed = 1;

	/* A master of a series is no turn; a single event is none either. */
	type = graph_string(json, "type");
	if (type != NULL) {
		same = strcmp(type, "seriesMaster");
		if (same == 0) {
			head->series = 1;
			return 0;
		}
		same = strcmp(type, "singleInstance");
		if (same == 0)
			return 0;
	}

	/* Anything else that names a series is a turn of it. */
	master = graph_string(json, "seriesMasterId");
	if (master != NULL)
		head->master = master;

	/* Succeeded: the head is told. */
	return 0;
}

/*
 * Reads one event as an item of the table.
 *
 * *item is NULL when the element is refused; else the caller frees it with
 * ce_item_free.  A removed element is refused: the caller handles it by its
 * head.
 */
int
cg_event_read(
	struct mj_value *json,
	const struct cg_where *where,
	struct ce_item **item)
{
	struct cg_head head;
	struct ce_item *made;
	int others;
	int error;

	/* Refuses missing arguments and empties the output. */
	others = 0;
	if (item == NULL)
		return EINVAL;
	*item = NULL;
	if (where == NULL || where->stream == NULL || where->address == NULL)
		return EINVAL;

	/* Reads the head; a removed element has nothing to read. */
	error = cg_event_head(json, &head);
	if (error != 0)
		return error;
	if (head.removed != 0)
		return EINVAL;

	/* Makes the item the fields go into. */
	made = ce_item_new();
	if (made == NULL)
		return ENOMEM;
	made->kind = graph_kind(json, &head);

	/* The kind decides which of the rest is read. */
	error = graph_names(json, &head, where, made);
	if (error == 0 && made->kind != CE_ITEM_GONE)
		error = graph_times(json, made->event);
	if (error == 0 && head.master != NULL)
		error = graph_original(json, where, made->event);

	/* A removed turn says no more. */
	if (error == 0 && made->kind != CE_ITEM_GONE)
		error = graph_people(json, where, made->event, &others);

	/* A master's rule is read before what may be done, which depends on it. */
	if (error == 0 && made->kind == CE_ITEM_SERIES)
		error = graph_rules(json, made);
	if (error == 0 && made->kind != CE_ITEM_GONE)
		graph_abilities(json, where, others, made);

	/* A spread turn shows the texts of its series, so it keeps none. */
	if (error == 0 && made->kind != CE_ITEM_GONE && made->kind != CE_ITEM_TURN) {
		error = graph_texts(json, made->event);
		if (error == 0)
			graph_extras(json, made->event);
	}

	/* Drops the half read item. */
	if (error != 0) {
		ce_item_free(made);
		return error;
	}

	/* Hands the item to the caller. */
	*item = made;

	/* Succeeded: the caller owns the item. */
	return 0;
}

/*
 * The name of the turn an entry of a master's removed ones,
 * "OID.<id>.<YYYY-MM-DD>", takes away, on the clock of the series that starts
 * at start.
 *
 * The service does not say which zone's date it is.  EINVAL for an entry of
 * another shape.
 */
int
cg_cancelled_name(
	const struct mj_value *entry,
	const struct ce_when *start,
	char name[CE_NAME_ROOM])
{
	struct ce_time clock;
	const char *dot;
	char date[CE_NAME_ROOM];
	size_t length;
	int all_day;
	int error;

	/* The date after the last dot: ten characters, two of them dashes. */
	if (entry->type != MJ_STRING || entry->text == NULL)
		return EINVAL;
	dot = strrchr(entry->text, '.');
	if (dot == NULL)
		return EINVAL;
	length = strlen(dot + 1);
	if (length != 10U || dot[5] != '-' || dot[8] != '-')
		return EINVAL;
	memcpy(date, dot + 1, 4U);
	memcpy(date + 4, dot + 6, 2U);
	memcpy(date + 6, dot + 9, 2U);
	date[8] = '\0';
	error = ce_name_read(date, &clock, &all_day);
	if (error != 0 || all_day == 0)
		return EINVAL;

	/* Its turn starts at the time the series does. */
	if (start->all_day == 0) {
		clock.hour = start->clock.hour;
		clock.minute = start->clock.minute;
		clock.second = start->clock.second;
	}
	error = ce_name_of(&clock, start->all_day, name);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Reads one calendar of the list.
 *
 * order is the caller's number of the calendar.  The calendar is empty unless
 * 0 is returned; else the caller releases it with ce_calendar_clear.
 */
int
cg_calendar_read(
	struct mj_value *json,
	int order,
	struct ce_calendar *calendar)
{
	const char *id;
	const char *name;
	const char *change;
	size_t length;
	int error;

	/* Refuses a missing output and empties it before anything else. */
	if (calendar == NULL)
		return EINVAL;
	memset(calendar, 0, sizeof(*calendar));

	/* Refuses an id that is missing, empty or too long. */
	id = graph_string(json, "id");
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length > GRAPH_ID_MAX)
		return EINVAL;

	/* The stream of the calendar's items is named from its id. */
	error = ce_stream_of(id, calendar->stream);
	if (error != 0)
		return error;
	calendar->id = strdup(id);
	if (calendar->id == NULL) {
		ce_calendar_clear(calendar);
		return ENOMEM;
	}

	/* The name may be missing. */
	name = graph_string(json, "name");
	if (name != NULL) {
		calendar->name = strdup(name);
		if (calendar->name == NULL) {
			ce_calendar_clear(calendar);
			return ENOMEM;
		}
	}

	/* The change key tells a later change of the calendar. */
	change = graph_string(json, "changeKey");
	length = 0U;
	if (change != NULL)
		length = strlen(change);
	if (change != NULL && length <= CE_CALENDAR_ETAG_MAX) {
		calendar->etag = strdup(change);
		if (calendar->etag == NULL) {
			ce_calendar_clear(calendar);
			return ENOMEM;
		}
	}

	/* The flags: an event of the service has one alarm, and tells its changes. */
	calendar->first = graph_flag(json, "isDefaultCalendar");
	calendar->can_write = graph_flag(json, "canEdit");
	calendar->one_alarm = 1;
	calendar->selected = 1;
	calendar->mode = CE_MODE_DELTA;
	calendar->order = order;
	graph_color(json, calendar);

	/* Succeeded: the caller owns the calendar's texts. */
	return 0;
}

/* Gives a member that is a string with something in it, or NULL. */
static const char *
graph_string(
	struct mj_value *object,
	const char *key)
{
	const char *text;

	/* Nothing has no members. */
	if (object == NULL || object->type != MJ_OBJECT)
		return NULL;

	/* An empty string says nothing. */
	text = ol_json_text(object, key);
	if (text == NULL || text[0] == '\0')
		return NULL;

	/* Succeeded: the string is there. */
	return text;
}

/* Tells whether a member is the boolean true. */
static int
graph_flag(
	struct mj_value *object,
	const char *key)
{
	int value;
	int error;

	/* Anything but a boolean is not set. */
	if (object == NULL || object->type != MJ_OBJECT)
		return 0;
	value = 0;
	error = ol_json_boolean(object, key, &value);
	if (error != 0)
		return 0;

	/* Succeeded: says what the boolean is. */
	return value != 0;
}

/* Finds the value of a word; 0 when the word is in the table. */
static int
graph_word_find(
	const struct graph_word *words,
	size_t count,
	const char *word,
	unsigned *value)
{
	size_t at;
	int same;

	/* No word is in no table. */
	if (word == NULL)
		return ENOENT;

	/* Compares the word with each of the table. */
	for (at = 0; at < count; at++) {
		same = strcmp(words[at].word, word);
		if (same == 0) {
			*value = words[at].value;
			return 0;
		}
	}

	/* Not a word of the table. */
	return ENOENT;
}

/* Tells what kind of item an element makes. */
static unsigned
graph_kind(
	struct mj_value *json,
	const struct cg_head *head)
{
	const char *type;
	int cancelled;
	int same;

	/* A cancelled turn is a removed one; other cancelled events stay. */
	cancelled = graph_flag(json, "isCancelled");
	if (cancelled != 0 && head->master != NULL)
		return CE_ITEM_GONE;
	if (head->series != 0)
		return CE_ITEM_SERIES;
	if (head->master == NULL)
		return CE_ITEM_ONE;

	/* A turn the service spread unchanged, or one that was changed. */
	type = graph_string(json, "type");
	same = 1;
	if (type != NULL)
		same = strcmp(type, "occurrence");
	if (same == 0)
		return CE_ITEM_TURN;

	/* Succeeded: a changed turn. */
	return CE_ITEM_CHANGE;
}

/* Reads the id, the entity tag, the uid and a turn's series. */
static int
graph_names(
	struct mj_value *json,
	const struct cg_head *head,
	const struct cg_where *where,
	struct ce_item *item)
{
	struct ce_event *event;
	const char *etag;
	const char *uid;
	size_t length;
	int error;

	/* The id. */
	event = item->event;
	error = ce_event_text(&event->id, head->id);
	if (error != 0)
		return error;

	/* The entity tag, when it can be kept. */
	etag = graph_string(json, "@odata.etag");
	length = 0U;
	if (etag != NULL)
		length = strlen(etag);
	if (etag != NULL && length <= CE_ITEM_ETAG_MAX) {
		error = ce_event_text(&event->etag, etag);
		if (error != 0)
			return error;
	}

	/* The uid of an event that is not a mere turn. */
	uid = graph_string(json, "iCalUId");
	length = 0U;
	if (uid != NULL)
		length = strlen(uid);
	if (uid != NULL && length <= CE_ITEM_UID_MAX && item->kind != CE_ITEM_TURN && item->kind != CE_ITEM_GONE) {
		error = ce_event_text(&event->uid, uid);
		if (error != 0)
			return error;
	}

	/* A turn names its series by the key of the master. */
	if (head->master != NULL) {
		error = graph_series_key(head, where->stream, item);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names are read. */
	return 0;
}

/* Writes the key of the master of a turn's series. */
static int
graph_series_key(
	const struct cg_head *head,
	const char *stream,
	struct ce_item *item)
{
	char id[CE_ITEM_ID_ROOM];
	char key[GRAPH_KEY_ROOM];
	int error;

	/* The master's id as it stands in the table's keys. */
	error = ce_item_id(head->master, id);
	if (error != 0)
		return error;
	error = ol_key(key, sizeof(key), stream, id);
	if (error != 0)
		return EINVAL;

	/* The item keeps a copy of the key. */
	item->series = strdup(key);
	if (item->series == NULL)
		return ENOMEM;

	/* Succeeded: the turn names its series. */
	return 0;
}

/*
 * Reads a date and a time with no offset, "YYYY-MM-DDTHH:MM:SS" with an
 * optional fraction and "Z", as if it were a moment of UTC.
 */
static int
graph_clock_read(
	const char *text,
	int64_t *wall)
{
	char stamp[GRAPH_CLOCK_LENGTH + 2U];
	const char *rest;
	size_t length;
	int nanoseconds;
	int error;

	/* A shorter text is not a date and a time. */
	length = strlen(text);
	if (length < GRAPH_CLOCK_LENGTH)
		return EINVAL;

	/* Passes over a fraction of a second. */
	rest = text + GRAPH_CLOCK_LENGTH;
	if (*rest == '.') {
		rest++;
		if (*rest < '0' || *rest > '9')
			return EINVAL;
		while (*rest >= '0' && *rest <= '9')
			rest++;
	}

	/* Nothing but the mark of UTC may follow. */
	if (*rest == 'Z')
		rest++;
	if (*rest != '\0')
		return EINVAL;

	/* The date and the time are checked as a moment of UTC. */
	memcpy(stamp, text, GRAPH_CLOCK_LENGTH);
	stamp[GRAPH_CLOCK_LENGTH] = 'Z';
	stamp[GRAPH_CLOCK_LENGTH + 1U] = '\0';
	error = ol_json_time(stamp, wall, &nanoseconds);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the clock is read. */
	return 0;
}

/* Finds a zone by its own or its Windows name; NULL: not known. */
static const struct ce_zone *
graph_zone_find(
	const char *name)
{
	const struct ce_zone *zone;

	/* The names the service gives are of either kind. */
	zone = ce_zone_named(name);
	if (zone == NULL)
		zone = ce_zone_of_windows(name);

	/* Succeeded: the zone, when one is known by the name. */
	return zone;
}

/*
 * Reads a time of the service, {"dateTime","timeZone"}.
 *
 * wall is the clock as written, taken as UTC; instant the moment it says, or
 * CE_NO_INSTANT for a day.  ENOENT says that the member is not there.
 */
static int
graph_moment(
	struct mj_value *json,
	const char *key,
	int all_day,
	int64_t *wall,
	int64_t *instant)
{
	struct mj_value *node;
	struct mj_value *named;
	const struct ce_zone *zone;
	struct ce_time clock;
	const char *text;
	int east;
	int same;
	int error;

	/* A member that is not there, or null, is absent. */
	node = mj_get(json, key);
	if (node == NULL || node->type == MJ_LITERAL)
		return ENOENT;
	if (node->type != MJ_OBJECT)
		return EINVAL;

	/* The clock of the time. */
	text = ol_json_text(node, "dateTime");
	if (text == NULL)
		return EINVAL;
	error = graph_clock_read(text, wall);
	if (error != 0)
		return error;

	/* A day is the same in every zone. */
	if (all_day != 0) {
		*instant = CE_NO_INSTANT;
		return 0;
	}

	/* A clock with no zone told is of UTC. */
	*instant = *wall;
	named = mj_get(node, "timeZone");
	if (named == NULL || named->type == MJ_LITERAL)
		return 0;
	if (named->type != MJ_STRING || named->text == NULL)
		return EINVAL;
	same = strcmp(named->text, "UTC");
	if (same == 0)
		return 0;

	/* A clock of a named zone is counted on that zone. */
	zone = graph_zone_find(named->text);
	if (zone == NULL)
		return EINVAL;
	ce_zone_clock(ce_zone_utc(), *wall, &clock, &east);
	*instant = ce_zone_instant(zone, &clock, NULL);

	/* Succeeded: the moment is known. */
	return 0;
}

/* Gives the name of the zone the event was made in, or NULL when it is none. */
static const char *
graph_zone_label(
	struct mj_value *json,
	const char *key)
{
	const char *label;
	size_t length;

	/* The member is a string with a name in it. */
	label = graph_string(json, key);
	if (label == NULL)
		return NULL;

	/* A name too long for a record is no name. */
	length = strlen(label);
	if (length >= CE_ZONE_NAME_ROOM)
		return NULL;

	/* Succeeded: the name of the zone. */
	return label;
}

/*
 * Sets one time of the event from a moment and the zone's name.
 *
 * A day keeps its date only.  A known zone gives its clock and its IANA name;
 * a zone nobody knows keeps the clock of UTC and the name as it came; with no
 * name the time is of UTC.
 */
static void
graph_when_set(
	struct ce_when *when,
	int all_day,
	int64_t wall,
	int64_t instant,
	const char *label)
{
	const struct ce_zone *zone;
	const char *name;
	size_t length;
	int east;

	/* Starts from an empty time. */
	memset(when, 0, sizeof(*when));

	/* A day is its date. */
	if (all_day != 0) {
		when->all_day = 1;
		ce_zone_clock(ce_zone_utc(), wall, &when->clock, &east);
		when->clock.hour = 0;
		when->clock.minute = 0;
		when->clock.second = 0;
		when->instant = CE_NO_INSTANT;
		return;
	}

	/* Finds the zone of the name, and the name the record keeps. */
	zone = NULL;
	name = "UTC";
	if (label == NULL) {
		zone = ce_zone_utc();
	} else {
		zone = graph_zone_find(label);
		name = label;
		if (zone != NULL)
			name = ce_zone_name(zone);
	}

	/* The clock is the zone's, or UTC's where nobody knows the zone. */
	length = strlen(name);
	if (length >= sizeof(when->zone_name))
		length = sizeof(when->zone_name) - 1U;
	memcpy(when->zone_name, name, length);
	when->zone_name[length] = '\0';
	when->zone = zone;
	when->instant = instant;
	if (zone != NULL) {
		ce_zone_clock(zone, instant, &when->clock, &east);
	} else {
		ce_zone_clock(ce_zone_utc(), instant, &when->clock, &east);
	}
}

/*
 * Reads the start and the end.  An end that is not told ends the event at
 * once, or after its day; an end before the start is the start.
 */
static int
graph_times(
	struct mj_value *json,
	struct ce_event *event)
{
	const char *start_label;
	const char *end_label;
	int64_t wall;
	int64_t instant;
	int64_t start_at;
	int64_t end_at;
	int all_day;
	int error;

	/* The zones the times were made in; the end's is the start's when not told. */
	all_day = graph_flag(json, "isAllDay");
	start_label = graph_zone_label(json, "originalStartTimeZone");
	end_label = graph_zone_label(json, "originalEndTimeZone");
	if (end_label == NULL)
		end_label = start_label;

	/* There is no event without a start. */
	error = graph_moment(json, "start", all_day, &wall, &instant);
	if (error != 0)
		return EINVAL;
	graph_when_set(&event->start, all_day, wall, instant, start_label);

	/* The end, or one made from the start. */
	error = graph_moment(json, "end", all_day, &wall, &instant);
	if (error == ENOENT) {
		event->end = event->start;
		if (all_day != 0)
			ce_clock_add(&event->end.clock, 1, 0);
		return 0;
	}
	if (error != 0)
		return error;
	graph_when_set(&event->end, all_day, wall, instant, end_label);

	/* The moments compare across the zones of the two. */
	start_at = ce_when_instant(&event->start, ce_zone_utc());
	end_at = ce_when_instant(&event->end, ce_zone_utc());
	if (end_at < start_at)
		event->end = event->start;

	/* Succeeded: the times are read. */
	return 0;
}

/*
 * Names a turn by its original start on the clock of its series.
 *
 * A turn the service spread may tell no original start: then it starts where
 * the series put it.  A changed turn must tell it.
 */
static int
graph_original(
	struct mj_value *json,
	const struct cg_where *where,
	struct ce_event *event)
{
	const struct ce_zone *zone;
	const char *label;
	const char *type;
	struct ce_time clock;
	struct mj_value *node;
	int64_t wall;
	int64_t instant;
	int series_day;
	int nanoseconds;
	int same;
	int told;
	int east;
	int error;

	/* Whether the series is of days; the turn's own mark stands in for it. */
	series_day = graph_flag(json, "isAllDay");
	if (where->series_start != NULL)
		series_day = where->series_start->all_day;

	/* Finds the original start, or the turn's own start of an unchanged turn. */
	node = mj_get(json, "originalStart");
	told = 0;
	if (node != NULL && node->type != MJ_LITERAL)
		told = 1;
	if (told != 0) {
		if (node->type != MJ_STRING || node->text == NULL)
			return EINVAL;
		error = ol_json_time(node->text, &instant, &nanoseconds);
		if (error != 0)
			return EINVAL;
		wall = instant;
	} else {
		type = graph_string(json, "type");
		same = 1;
		if (type != NULL)
			same = strcmp(type, "occurrence");
		if (same != 0)
			return EINVAL;
		error = graph_moment(json, "start", series_day, &wall, &instant);
		if (error != 0)
			return EINVAL;
	}

	/* The zone the series runs in, or else the turn's own. */
	label = graph_zone_label(json, "originalStartTimeZone");
	zone = NULL;
	if (where->series_start != NULL)
		zone = where->series_start->zone;
	if (zone == NULL && label != NULL && (where->series_start == NULL || series_day != 0))
		zone = graph_zone_find(label);
	if (zone == NULL)
		zone = ce_zone_utc();

	/* A day told at midnight of UTC is that date; told elsewhen, the zone's date. */
	ce_zone_clock(ce_zone_utc(), wall, &clock, &east);
	if (series_day == 0 || (told != 0 && (clock.hour != 0 || clock.minute != 0 || clock.second != 0)))
		ce_zone_clock(zone, instant, &clock, &east);
	error = ce_name_of(&clock, series_day, event->original);
	if (error != 0)
		return error;

	/* Succeeded: the turn is named. */
	return 0;
}

/* Reads one attendee or organizer; 0 when it names nobody. */
static int
graph_person_read(
	struct mj_value *entry,
	struct graph_person *person)
{
	struct mj_value *address;
	struct mj_value *status;
	const char *word;

	memset(person, 0, sizeof(*person));
	person->answer = CE_ANSWER_NONE;
	person->part = CE_PART_MUST;
	if (entry == NULL || entry->type != MJ_OBJECT)
		return 0;

	/* A person is named by a name or an address. */
	address = ol_json_object(entry, "emailAddress");
	person->name = graph_string(address, "name");
	person->mail = graph_string(address, "address");
	if (person->name == NULL && person->mail == NULL)
		return 0;

	/* The answer and the part, when the service says a known word. */
	status = ol_json_object(entry, "status");
	word = graph_string(status, "response");
	(void)graph_word_find(graph_answers, sizeof(graph_answers) / sizeof(graph_answers[0]), word, &person->answer);
	word = graph_string(entry, "type");
	(void)graph_word_find(graph_parts, sizeof(graph_parts) / sizeof(graph_parts[0]), word, &person->part);

	/* Succeeded: the person is read. */
	return 1;
}

/*
 * Puts the attendees and the organizer in one list, marking oneself and the
 * host.  people holds room for every attendee and the organizer; *count is
 * the number of attendees before the call and of people after it.
 */
static void
graph_people_collect(
	struct mj_value *json,
	const char *address,
	struct graph_person *people,
	size_t *count)
{
	struct mj_value *list;
	struct mj_value *entry;
	struct graph_person organizer;
	size_t used;
	size_t at;
	size_t host;
	int organizer_known;
	int organizer_mine;
	int organizer_me;
	int is_organizer;
	int others;
	int selves;
	int same;
	int usable;

	/* The attendees that name somebody. */
	used = 0U;
	list = ol_json_array(json, "attendees");
	entry = NULL;
	if (list != NULL)
		entry = list->child;
	for (; entry != NULL && used < *count; entry = entry->next) {
		usable = graph_person_read(entry, &people[used]);
		if (usable != 0)
			used++;
	}

	/* Marks oneself by the account's address. */
	others = 0;
	for (at = 0U; at < used; at++) {
		same = 1;
		if (people[at].mail != NULL)
			same = strcasecmp(people[at].mail, address);
		if (same == 0) {
			people[at].self = 1;
		} else {
			others = 1;
		}
	}

	/* Finds the organizer among them, or puts one in front. */
	is_organizer = graph_flag(json, "isOrganizer");
	organizer_known = graph_person_read(ol_json_object(json, "organizer"), &organizer);
	host = used;
	if (organizer_known != 0 && organizer.mail != NULL) {
		for (at = 0U; at < used && host == used; at++) {
			same = 1;
			if (people[at].mail != NULL)
				same = strcasecmp(people[at].mail, organizer.mail);
			if (same == 0) {
				people[at].host = 1;
				host = at;
			}
		}
	}

	/* Whether the organizer is oneself, by the address or the service's word. */
	organizer_mine = 0;
	if (organizer_known != 0 && organizer.mail != NULL) {
		same = strcasecmp(organizer.mail, address);
		if (same == 0)
			organizer_mine = 1;
	}
	organizer_me = is_organizer != 0 || organizer_mine != 0;

	/* One's own event with nobody else invited keeps no organizer of oneself. */
	if (organizer_known != 0 && host == used && used != 0U && (organizer_me == 0 || others != 0)) {
		memmove(people + 1, people, used * sizeof(*people));
		people[0] = organizer;
		people[0].host = 1;
		people[0].self = organizer_mine;
		host = 0U;
		used++;
	}

	/* The organizer's own event: an unrecognized self is the host. */
	selves = 0;
	for (at = 0U; at < used; at++)
		selves |= people[at].self;
	if (selves == 0 && is_organizer != 0 && host < used)
		people[host].self = 1;
	*count = used;
}

/*
 * Keeps at most CE_PEOPLE_MAX people in the event, oneself and the host among
 * them, and counts them all.
 */
static int
graph_people_keep(
	const struct graph_person *people,
	size_t count,
	struct ce_event *event)
{
	struct ce_person *kept;
	size_t self_at;
	size_t host_at;
	size_t room;
	size_t held;
	size_t at;
	int take;

	/* Counts them all; a list of nobody needs no room. */
	event->people_all = (unsigned)count;
	if (count == 0U)
		return 0;

	/* Where oneself and the host stand. */
	self_at = count;
	host_at = count;
	for (at = 0U; at < count; at++) {
		if (people[at].self != 0 && self_at == count)
			self_at = at;
		if (people[at].host != 0 && host_at == count)
			host_at = at;
	}

	/* Their places are held before the others take the rest. */
	room = CE_PEOPLE_MAX;
	if (self_at < count)
		room--;
	if (host_at < count && host_at != self_at)
		room--;

	/* Copies the people kept, in the order they came. */
	held = count;
	if (held > CE_PEOPLE_MAX)
		held = CE_PEOPLE_MAX;
	event->people = calloc(held, sizeof(*event->people));
	if (event->people == NULL)
		return ENOMEM;
	for (at = 0U; at < count; at++) {
		take = at == self_at || at == host_at;
		if (take == 0 && room != 0U) {
			take = 1;
			room--;
		}
		if (take == 0)
			continue;

		/* The event owns the person from here, its texts too. */
		kept = &event->people[event->person_count];
		event->person_count++;
		kept->answer = people[at].answer;
		kept->part = people[at].part;
		kept->self = people[at].self;
		kept->host = people[at].host;
		if (people[at].name != NULL) {
			kept->name = strdup(people[at].name);
			if (kept->name == NULL)
				return ENOMEM;
		}
		if (people[at].mail != NULL) {
			kept->mail = strdup(people[at].mail);
			if (kept->mail == NULL)
				return ENOMEM;
		}
	}

	/* Succeeded: the people are kept. */
	return 0;
}

/*
 * Reads who is in the event and one's own answer.  others tells whether
 * anyone but oneself is there, to whom a change may be told.
 */
static int
graph_people(
	struct mj_value *json,
	const struct cg_where *where,
	struct ce_event *event,
	int *others)
{
	struct graph_person *people;
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *response;
	const char *word;
	size_t count;
	size_t at;
	int is_organizer;
	int error;

	/* Room for every attendee and the organizer. */
	*others = 0;
	count = 0U;
	list = ol_json_array(json, "attendees");
	entry = NULL;
	if (list != NULL)
		entry = list->child;
	for (; entry != NULL; entry = entry->next)
		count++;
	people = calloc(count + 1U, sizeof(*people));
	if (people == NULL)
		return ENOMEM;

	/* Puts the list together and keeps what the record holds. */
	graph_people_collect(json, where->address, people, &count);
	error = graph_people_keep(people, count, event);
	for (at = 0U; error == 0 && at < count; at++) {
		if (people[at].self == 0)
			*others = 1;
	}
	free(people);
	if (error != 0)
		return error;

	/* Nobody else means nothing was answered. */
	event->answer = CE_ANSWER_NONE;
	if (*others == 0)
		return 0;

	/* The organizer hosts; an invited one's answer is as the service says. */
	is_organizer = graph_flag(json, "isOrganizer");
	if (is_organizer != 0) {
		event->answer = CE_ANSWER_HOST;
	} else {
		response = ol_json_object(json, "responseStatus");
		word = graph_string(response, "response");
		(void)graph_word_find(graph_answers, sizeof(graph_answers) / sizeof(graph_answers[0]), word, &event->answer);
	}

	/* Succeeded: the people are read. */
	return 0;
}

/* Sets what may be done with the event, and whom a change tells. */
static void
graph_abilities(
	struct mj_value *json,
	const struct cg_where *where,
	int others,
	struct ce_item *item)
{
	struct ce_event *event;
	const struct ce_when *series;
	const char *content;
	unsigned can;
	int is_organizer;
	int online;
	int cancelled;
	int unknown;

	/* One's own event, or one alone, or an invitation. */
	event = item->event;
	is_organizer = graph_flag(json, "isOrganizer");
	can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	if (is_organizer == 0 && others != 0)
		can = CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE;

	/* The body of an online meeting, or one that did not come, is not written. */
	online = graph_flag(json, "isOnlineMeeting");
	content = ol_json_text(ol_json_object(json, "body"), "content");
	if (online != 0 || content == NULL)
		can &= ~CE_CAN_NOTES;

	/* A time in a zone nobody knows, or a rule no line says, is not moved. */
	unknown = 0;
	if (event->start.zone == NULL && event->start.zone_name[0] != '\0')
		unknown = 1;
	if (event->end.zone == NULL && event->end.zone_name[0] != '\0')
		unknown = 1;
	series = where->series_start;
	if (series != NULL && series->zone == NULL && series->zone_name[0] != '\0')
		unknown = 1;
	if (unknown != 0 || item->partly != 0)
		can &= ~CE_CAN_WHEN;

	/* A cancelled event can only be removed. */
	cancelled = graph_flag(json, "isCancelled");
	if (cancelled != 0)
		can &= CE_CAN_DELETE;
	event->can = can;

	/* Anyone else may be told of a change, a removal or an alarm. */
	if (others != 0)
		event->marks |= CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM;
}

/* Copies a text body with its CR LF ends as LF. */
static int
graph_lines(
	const char *content,
	char **text)
{
	size_t length;
	size_t at;
	size_t used;
	char *copy;

	/* The copy is never longer than the body. */
	length = strlen(content);
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;

	/* Leaves out the CR of each CR LF. */
	used = 0U;
	for (at = 0U; at < length; at++) {
		if (content[at] == '\r' && content[at + 1U] == '\n')
			continue;
		copy[used] = content[at];
		used++;
	}
	copy[used] = '\0';
	*text = copy;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Reads the body as the notes, and marks a body whose decoration is lost. */
static int
graph_notes(
	struct mj_value *json,
	struct ce_event *event)
{
	struct mj_value *body;
	const char *content;
	const char *kind;
	char *text;
	size_t length;
	int html;
	int rich;
	int same;
	int error;

	/* No body, no notes. */
	body = ol_json_object(json, "body");
	content = graph_string(body, "content");
	if (content == NULL)
		return 0;
	kind = graph_string(body, "contentType");
	html = 0;
	if (kind != NULL) {
		same = strcasecmp(kind, "html");
		if (same == 0)
			html = 1;
	}

	/* The words of an HTML body, or a text body as it is. */
	text = NULL;
	rich = 0;
	if (html != 0) {
		length = strlen(content);
		error = cs_notes_from_html(content, length, &text, &rich);
	} else {
		error = graph_lines(content, &text);
	}
	if (error != 0)
		return error;

	/* Empty notes are none; the event owns the others. */
	if (text[0] == '\0') {
		free(text);
	} else {
		free(event->notes);
		event->notes = text;
	}
	if (rich != 0) {
		event->marks |= CE_NOTES_RICH;
		event->more |= CE_MORE_RICH;
	}

	/* Succeeded: the notes are read. */
	return 0;
}

/* Reads the title, the place, the notes and the link. */
static int
graph_texts(
	struct mj_value *json,
	struct ce_event *event)
{
	struct mj_value *location;
	struct mj_value *meeting;
	const char *title;
	const char *place;
	const char *join;
	const char *web;
	const char *link;
	int same;
	int error;

	/* The title. */
	title = graph_string(json, "subject");
	if (title != NULL) {
		error = ce_event_text(&event->title, title);
		if (error != 0)
			return error;
	}

	/* The place. */
	location = ol_json_object(json, "location");
	place = graph_string(location, "displayName");
	if (place != NULL) {
		error = ce_event_text(&event->place, place);
		if (error != 0)
			return error;
	}

	/* The notes. */
	error = graph_notes(json, event);
	if (error != 0)
		return error;

	/* The meeting's address to join, or else the event's page, when secure. */
	link = NULL;
	meeting = ol_json_object(json, "onlineMeeting");
	join = graph_string(meeting, "joinUrl");
	web = graph_string(json, "webLink");
	if (web != NULL) {
		same = strncmp(web, "https://", 8U);
		if (same == 0)
			link = web;
	}
	if (join != NULL) {
		same = strncmp(join, "https://", 8U);
		if (same == 0)
			link = join;
	}
	if (link != NULL) {
		error = ce_event_text(&event->link, link);
		if (error != 0)
			return error;
	}

	/* Succeeded: the texts are read. */
	return 0;
}

/* Reads the alarm, how the time shows, and what the record holds no more of. */
static void
graph_extras(
	struct mj_value *json,
	struct ce_event *event)
{
	struct mj_value *categories;
	const char *word;
	int64_t minutes;
	int reminder;
	int flag;
	int same;
	int error;

	/* The one reminder of the service. */
	reminder = graph_flag(json, "isReminderOn");
	if (reminder != 0) {
		minutes = 0;
		error = ol_json_integer(json, "reminderMinutesBeforeStart", &minutes);
		if (error != 0 || minutes < -CE_ALARM_FAR || minutes > CE_ALARM_FAR)
			reminder = 0;
	}
	if (reminder != 0) {
		event->alarms[0] = (int)minutes;
		event->alarm_count = 1U;
	} else {
		event->marks |= CE_ALARM_NONE;
	}

	/* How the time shows; a word other than busy is told as more. */
	event->show = CE_SHOW_BUSY;
	word = graph_string(json, "showAs");
	(void)graph_word_find(graph_shows, sizeof(graph_shows) / sizeof(graph_shows[0]), word, &event->show);
	if (word != NULL) {
		same = strcmp(word, "unknown");
		flag = strcmp(word, "busy");
		if (same != 0 && flag != 0)
			event->more |= CE_MORE_SHOW;
	}

	/* What the event holds that the record does not. */
	flag = graph_flag(json, "hasAttachments");
	if (flag != 0)
		event->more |= CE_MORE_ATTACHMENTS;
	flag = graph_flag(json, "isOnlineMeeting");
	if (flag != 0)
		event->more |= CE_MORE_ONLINE;
	categories = ol_json_array(json, "categories");
	if (categories != NULL && categories->child != NULL)
		event->more |= CE_MORE_CATEGORIES;
	word = graph_string(json, "sensitivity");
	if (word != NULL) {
		same = strcmp(word, "normal");
		if (same != 0) {
			event->more |= CE_MORE_PRIVATE;
			event->marks |= CE_PRIVATE;
		}
	}
}

/*
 * Reads a master's repetition.  The service spreads the turns itself, so a
 * rule no line says only makes the series shown in part.
 */
static int
graph_rules(
	struct mj_value *json,
	struct ce_item *item)
{
	struct mj_value *recurrence;
	char line[GRAPH_RULE_ROOM];
	int error;

	item->spread = 1;

	/* The service's recurrence as one line. */
	recurrence = ol_json_object(json, "recurrence");
	error = cg_rule_read(recurrence, item->event->start.zone, item->event->start.all_day, line, sizeof(line));
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		item->partly = 1;
		return 0;
	}

	/* The item owns the line. */
	item->rules = calloc(1U, sizeof(*item->rules));
	if (item->rules == NULL)
		return ENOMEM;
	item->rules[0] = strdup(line);
	if (item->rules[0] == NULL)
		return ENOMEM;
	item->rule_count = 1U;

	/* The turns the master says were removed follow the rule. */
	error = graph_cancelled(json, item);
	if (error != 0)
		return error;

	/* Succeeded: the series has its rule. */
	return 0;
}

/*
 * Adds the line of the turns the master says were removed, after its rule; a
 * master that names none adds none.
 */
static int
graph_cancelled(
	struct mj_value *json,
	struct ce_item *item)
{
	struct mj_value *list;
	struct mj_value *entry;
	char (*names)[CE_NAME_ROOM];
	char **rules;
	const char *head;
	char *line;
	size_t count;
	size_t kept;
	size_t first;
	size_t used;
	size_t length;
	size_t at;
	int order;
	int error;

	/* A master that tells none has no line. */
	list = ol_json_array(json, "cancelledOccurrences");
	if (list == NULL || list->child == NULL)
		return 0;
	count = 0U;
	for (entry = list->child; entry != NULL; entry = entry->next)
		count++;
	names = calloc(count, sizeof(*names));
	if (names == NULL)
		return ENOMEM;

	/* Each entry as the name of its turn; one of another shape says nothing. */
	count = 0U;
	for (entry = list->child; entry != NULL; entry = entry->next) {
		error = cg_cancelled_name(entry, &item->event->start, names[count]);
		if (error == 0)
			count++;
	}

	/* In the order of time, each once. */
	qsort(names, count, sizeof(*names), graph_name_order);
	kept = 0U;
	for (at = 0U; at < count; at++) {
		if (kept != 0U) {
			order = strcmp(names[kept - 1U], names[at]);
			if (order == 0)
				continue;
		}
		memmove(names[kept], names[at], sizeof(*names));
		kept++;
	}
	if (kept == 0U) {
		free(names);
		return 0;
	}

	/* The newest ones, when there are more than a series keeps. */
	first = 0U;
	if (kept > CE_DATE_MAX)
		first = kept - CE_DATE_MAX;

	/* The line: its head, and the names with commas between. */
	head = "EXDATE:";
	if (item->event->start.all_day != 0)
		head = "EXDATE;VALUE=DATE:";
	used = strlen(head);
	line = malloc(used + (kept - first) * CE_NAME_ROOM + 1U);
	if (line == NULL) {
		free(names);
		return ENOMEM;
	}
	memcpy(line, head, used);
	for (at = first; at < kept; at++) {
		if (at != first)
			line[used++] = ',';
		length = strlen(names[at]);
		memcpy(line + used, names[at], length);
		used += length;
	}
	line[used] = '\0';
	free(names);

	/* The item owns the line. */
	rules = realloc(item->rules, (item->rule_count + 1U) * sizeof(*rules));
	if (rules == NULL) {
		free(line);
		return ENOMEM;
	}
	item->rules = rules;
	rules[item->rule_count] = line;
	item->rule_count++;

	/* Succeeded: the series has its removed turns. */
	return 0;
}

/* Orders two names of turns, which is the order of their times. */
static int
graph_name_order(
	const void *left,
	const void *right)
{
	int order;

	order = strcmp(left, right);

	/* Succeeded: the earlier first. */
	return order;
}

/* Reads six hexadecimal digits, with "#" or without. */
static int
graph_hex(
	const char *text,
	uint32_t *color)
{
	uint32_t value;
	size_t length;
	size_t at;
	unsigned digit;

	/* Passes over the mark of a number sign. */
	if (*text == '#')
		text++;
	length = strlen(text);
	if (length != 6U)
		return EINVAL;

	/* Takes the digits one by one. */
	value = 0U;
	for (at = 0U; at < 6U; at++) {
		if (text[at] >= '0' && text[at] <= '9') {
			digit = (unsigned)(text[at] - '0');
		} else if (text[at] >= 'a' && text[at] <= 'f') {
			digit = (unsigned)(text[at] - 'a') + 10U;
		} else if (text[at] >= 'A' && text[at] <= 'F') {
			digit = (unsigned)(text[at] - 'A') + 10U;
		} else {
			return EINVAL;
		}
		value = value * 16U + digit;
	}
	*color = value;

	/* Succeeded: the colour is read. */
	return 0;
}

/* Sets the calendar's colour from its hexadecimal value, or else its name. */
static void
graph_color(
	struct mj_value *json,
	struct ce_calendar *calendar)
{
	const char *word;
	unsigned value;
	uint32_t color;
	int error;

	/* The hexadecimal value first. */
	word = graph_string(json, "hexColor");
	if (word != NULL) {
		error = graph_hex(word, &color);
		if (error == 0) {
			calendar->color = color;
			calendar->has_color = 1;
			return;
		}
	}

	/* The named colour; "auto" and the unknown are none. */
	word = graph_string(json, "color");
	error = graph_word_find(graph_colors, sizeof(graph_colors) / sizeof(graph_colors[0]), word, &value);
	if (error != 0)
		return;
	calendar->color = value;
	calendar->has_color = 1;
}
