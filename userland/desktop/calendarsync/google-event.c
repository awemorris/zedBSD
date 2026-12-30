/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Google Calendar's events and calendar list as records of Calendar's table
 * (google-event.h).
 *
 * The service tells an event that happens once, the master of a series with
 * its repetition lines, a changed turn, or a removed one.  It does not spread
 * the turns, so the table keeps the master and the lines, and a removed turn
 * stays as a record of its own.  A time comes as a moment with its offset and
 * the name of a zone; the zone gives the clock the record holds.  A turn is
 * named by its original start on the clock of its series, so that the name
 * stays the same when the turn is moved.
 *
 * A field of the wrong type is taken as missing, except an id and a time,
 * without which there is no event to keep.
 */

#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/calendarsync/notes.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The longest id an element is taken with. */
#define GOOGLE_ID_MAX		2048U

/* The bytes of a date, "YYYY-MM-DD". */
#define GOOGLE_DATE_LENGTH	10U

/* The room of a date and a time with the mark of UTC put after it. */
#define GOOGLE_STAMP_ROOM	64U

/* The head of a key of an item. */
#define GOOGLE_KEY_ROOM		(CE_ITEM_SERIES_MAX + 1U)

/* One time of an element as it was read. */
struct google_moment {
	int all_day;
	int64_t wall;		/* the date of a day, taken as midnight of UTC */
	int64_t instant;	/* the moment of a time; CE_NO_INSTANT for a day */
	const char *label;	/* the zone's name as it was told; NULL: none */
};

/* One person of an event while the list is put together.  The texts are the JSON's. */
struct google_person {
	const char *name;
	const char *mail;
	unsigned answer;
	unsigned part;
	int self;
	int host;
};

/* What the people of an event say about it. */
struct google_meeting {
	int others;		/* anyone but the account is in it */
	int own_row;		/* the account is among the attendees */
	int organizer_me;	/* the account runs it */
};

/* One word of the service and the value it stands for. */
struct google_word {
	const char *word;
	unsigned value;
};

/* The service's words of an answer. */
static const struct google_word google_answers[] = {
	{ "accepted", CE_ANSWER_YES },
	{ "tentative", CE_ANSWER_MAYBE },
	{ "declined", CE_ANSWER_NO }
};

/* The names of the repetition lines an item keeps. */
static const char *const google_rule_names[] = {
	"RRULE",
	"RDATE",
	"EXDATE"
};

static const char *google_string(struct mj_value *object, const char *key);
static int google_flag(struct mj_value *object, const char *key);
static int google_word_is(struct mj_value *object, const char *key, const char *word);
static int google_secure(const char *text);
static const struct ce_zone *google_zone_find(const char *name);
static const char *google_zone_label(const char *name);
static int google_date_read(const char *text, int64_t *wall);
static int google_clock_read(const char *text, const char *label, int64_t *instant);
static int google_moment_read(struct mj_value *node, const char *calendar_zone, struct google_moment *moment);
static void google_when_set(struct ce_when *when, const struct google_moment *moment);
static unsigned google_kind(struct mj_value *json, const struct gc_head *head);
static int google_names(struct mj_value *json, const struct gc_head *head, const struct gc_where *where, struct ce_item *item);
static int google_series_key(const struct gc_head *head, const char *stream, struct ce_item *item);
static int google_times(struct mj_value *json, const struct gc_where *where, struct ce_event *event);
static int google_original(struct mj_value *json, const struct gc_where *where, struct ce_event *event);
static int google_person_read(struct mj_value *entry, struct google_person *person);
static void google_people_collect(struct mj_value *json, struct google_person *people, size_t *count);
static int google_people_keep(const struct google_person *people, size_t count, struct ce_event *event);
static int google_people(struct mj_value *json, struct ce_event *event, struct google_meeting *meeting);
static int google_rule_name(const char *line, size_t length, const char **name);
static int google_rules(struct mj_value *json, struct ce_item *item);
static void google_abilities(struct mj_value *json, const struct gc_where *where, const struct google_meeting *meeting, struct ce_item *item);
static int google_has_markup(const char *text);
static int google_lines(const char *content, char **text);
static int google_notes(struct mj_value *json, struct ce_event *event);
static const char *google_link(struct mj_value *json);
static int google_texts(struct mj_value *json, struct ce_event *event);
static int google_popup(struct mj_value *entry, int *minutes);
static void google_alarm_add(int *alarms, unsigned *count, unsigned room, int minutes);
static void google_alarms(struct mj_value *json, struct ce_event *event);
static void google_extras(struct mj_value *json, struct ce_event *event);
static int google_hex(const char *text, uint32_t *color);
static int google_calendar_texts(struct mj_value *json, const char *id, struct ce_calendar *calendar);
static void google_calendar_alarms(struct mj_value *json, struct ce_calendar *calendar);

/*
 * Tells what an element of a page is.
 *
 * The texts of the head are the JSON's.  A cancelled element that is no turn
 * of a series is one the service has no more.  EINVAL says that the element
 * has no id that can be used.
 */
int
gc_event_head(
	struct mj_value *json,
	struct gc_head *head)
{
	struct mj_value *recurrence;
	const char *id;
	const char *master;
	size_t length;
	int cancelled;

	/* Refuses missing arguments and empties the head. */
	if (head == NULL)
		return EINVAL;
	memset(head, 0, sizeof(*head));

	/* Refuses an id that is missing, empty or too long. */
	id = google_string(json, "id");
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length > GOOGLE_ID_MAX)
		return EINVAL;
	head->id = id;

	/* A cancelled event of its own, or a cancelled series, is gone. */
	cancelled = google_word_is(json, "status", "cancelled");
	master = google_string(json, "recurringEventId");
	if (cancelled != 0 && master == NULL) {
		head->removed = 1;
		return 0;
	}

	/* A turn names its series; a master has the lines of its repetition. */
	head->master = master;
	recurrence = ol_json_array(json, "recurrence");
	if (master == NULL && recurrence != NULL && recurrence->child != NULL)
		head->series = 1;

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
gc_event_read(
	struct mj_value *json,
	const struct gc_where *where,
	struct ce_item **item)
{
	struct google_meeting meeting;
	struct gc_head head;
	struct ce_item *made;
	int error;

	/* Refuses missing arguments and empties the output. */
	memset(&meeting, 0, sizeof(meeting));
	if (item == NULL)
		return EINVAL;
	*item = NULL;
	if (where == NULL || where->stream == NULL)
		return EINVAL;

	/* Reads the head; a removed element has nothing to read. */
	error = gc_event_head(json, &head);
	if (error != 0)
		return error;
	if (head.removed != 0)
		return EINVAL;

	/* Makes the item the fields go into. */
	made = ce_item_new();
	if (made == NULL)
		return ENOMEM;
	made->kind = google_kind(json, &head);

	/* The names, the times and a turn's original start. */
	error = google_names(json, &head, where, made);
	if (error == 0 && made->kind != CE_ITEM_GONE)
		error = google_times(json, where, made->event);
	if (error == 0 && head.master != NULL)
		error = google_original(json, where, made->event);

	/* A removed turn says no more. */
	if (error == 0 && made->kind != CE_ITEM_GONE)
		error = google_people(json, made->event, &meeting);

	/* A master's rules are read before what may be done, which depends on them. */
	if (error == 0 && made->kind == CE_ITEM_SERIES)
		error = google_rules(json, made);
	if (error == 0 && made->kind != CE_ITEM_GONE)
		google_abilities(json, where, &meeting, made);

	/* The texts, the alarms and what else the event holds. */
	if (error == 0 && made->kind != CE_ITEM_GONE) {
		error = google_texts(json, made->event);
		if (error == 0) {
			google_alarms(json, made->event);
			google_extras(json, made->event);
		}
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
 * Reads one calendar of the list.
 *
 * order is the caller's number of the calendar.  A calendar the account may
 * not read the events of, or one that was removed from the list, gives
 * ENOTSUP.  The calendar is empty unless 0 is returned; else the caller
 * releases it with ce_calendar_clear.
 */
int
gc_calendar_read(
	struct mj_value *json,
	int order,
	struct ce_calendar *calendar)
{
	const char *id;
	size_t length;
	int deleted;
	int busy_only;
	int hidden;
	int selected;
	int writer;
	int error;

	/* Refuses a missing output and empties it before anything else. */
	if (calendar == NULL)
		return EINVAL;
	memset(calendar, 0, sizeof(*calendar));

	/* Refuses an id that is missing, empty or too long. */
	id = google_string(json, "id");
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length > CE_CALENDAR_ID_MAX)
		return EINVAL;

	/* A removed calendar, and one that only tells busy times, is not shown. */
	deleted = google_flag(json, "deleted");
	busy_only = google_word_is(json, "accessRole", "freeBusyReader");
	if (busy_only == 0)
		busy_only = google_word_is(json, "accessRole", "none");
	if (deleted != 0 || busy_only != 0)
		return ENOTSUP;

	/* The stream, the id and the other texts. */
	error = google_calendar_texts(json, id, calendar);
	if (error != 0) {
		ce_calendar_clear(calendar);
		return error;
	}

	/* The account may write where it is an owner or a writer. */
	writer = google_word_is(json, "accessRole", "owner");
	if (writer == 0)
		writer = google_word_is(json, "accessRole", "writer");
	if (writer == 0)
		writer = google_word_is(json, "accessRole", "writerWithoutPrivateAccess");

	/* A calendar is shown when it is chosen and not hidden. */
	selected = google_flag(json, "selected");
	hidden = google_flag(json, "hidden");
	if (hidden != 0)
		selected = 0;

	/* The flags: a calendar is followed by its changes. */
	calendar->first = google_flag(json, "primary");
	calendar->can_write = writer;
	calendar->selected = selected;
	calendar->one_alarm = 0;
	calendar->mode = CE_MODE_DELTA;
	calendar->order = order;
	google_calendar_alarms(json, calendar);

	/* Succeeded: the caller owns the calendar's texts. */
	return 0;
}

/* Gives a member that is a string with something in it, or NULL. */
static const char *
google_string(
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
google_flag(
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

/* Tells whether a member is the given word. */
static int
google_word_is(
	struct mj_value *object,
	const char *key,
	const char *word)
{
	const char *text;
	int same;

	/* A missing member is no word. */
	text = google_string(object, key);
	if (text == NULL)
		return 0;
	same = strcmp(text, word);

	/* Succeeded: says whether it is the word. */
	return same == 0;
}

/* Tells whether a text is an address of a secure page. */
static int
google_secure(
	const char *text)
{
	int same;

	/* A missing address is none. */
	if (text == NULL)
		return 0;
	same = strncmp(text, "https://", 8U);

	/* Succeeded: says whether it is secure. */
	return same == 0;
}

/* Finds a zone by its own or its Windows name; NULL: not known. */
static const struct ce_zone *
google_zone_find(
	const char *name)
{
	const struct ce_zone *zone;

	/* The record is read back by either name, so it is looked for by either. */
	zone = ce_zone_named(name);
	if (zone == NULL)
		zone = ce_zone_of_windows(name);

	/* Succeeded: the zone, when one is known by the name. */
	return zone;
}

/* Gives a zone's name that a record can hold, or NULL. */
static const char *
google_zone_label(
	const char *name)
{
	size_t length;

	/* No name, or an empty one, names no zone. */
	if (name == NULL || name[0] == '\0')
		return NULL;

	/* A name too long for a record is no name. */
	length = strlen(name);
	if (length >= CE_ZONE_NAME_ROOM)
		return NULL;

	/* Succeeded: the name of the zone. */
	return name;
}

/* Reads a date, "YYYY-MM-DD", as midnight of UTC. */
static int
google_date_read(
	const char *text,
	int64_t *wall)
{
	static const char midnight[] = "T00:00:00Z";
	char stamp[GOOGLE_STAMP_ROOM];
	size_t length;
	int nanoseconds;
	int error;

	/* A date is exactly its ten bytes. */
	length = strlen(text);
	if (length != GOOGLE_DATE_LENGTH)
		return EINVAL;

	/* The date is checked as a moment of UTC. */
	memcpy(stamp, text, GOOGLE_DATE_LENGTH);
	memcpy(stamp + GOOGLE_DATE_LENGTH, midnight, sizeof(midnight));
	error = ol_json_time(stamp, wall, &nanoseconds);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the date is read. */
	return 0;
}

/*
 * Reads a date and a time with no offset as a clock of the zone.
 *
 * The service may leave the offset out when it tells the zone.  A clock in a
 * zone nobody knows says no moment, and is refused.
 */
static int
google_clock_read(
	const char *text,
	const char *label,
	int64_t *instant)
{
	char stamp[GOOGLE_STAMP_ROOM];
	const struct ce_zone *zone;
	struct ce_time clock;
	int64_t wall;
	size_t length;
	int nanoseconds;
	int east;
	int error;

	/* A longer text is no date and time. */
	length = strlen(text);
	if (length + 2U > sizeof(stamp))
		return EINVAL;

	/* The clock is checked as a moment of UTC. */
	memcpy(stamp, text, length);
	stamp[length] = 'Z';
	stamp[length + 1U] = '\0';
	error = ol_json_time(stamp, &wall, &nanoseconds);
	if (error != 0)
		return EINVAL;

	/* The zone told, or UTC where none is. */
	zone = ce_zone_utc();
	if (label != NULL)
		zone = google_zone_find(label);
	if (zone == NULL)
		return EINVAL;

	/* The moment at which the zone's clock reads so. */
	ce_zone_clock(ce_zone_utc(), wall, &clock, &east);
	*instant = ce_zone_instant(zone, &clock, NULL);

	/* Succeeded: the moment is known. */
	return 0;
}

/*
 * Reads a time of the service, {"date"} or {"dateTime","timeZone"}.
 *
 * A time told with no zone of its own is of the calendar's.  ENOENT says that
 * the time is not there.
 */
static int
google_moment_read(
	struct mj_value *node,
	const char *calendar_zone,
	struct google_moment *moment)
{
	struct mj_value *named;
	struct mj_value *day;
	struct mj_value *stamp;
	int nanoseconds;
	int error;

	/* A member that is not there, or null, is absent. */
	memset(moment, 0, sizeof(*moment));
	moment->instant = CE_NO_INSTANT;
	if (node == NULL || node->type == MJ_LITERAL)
		return ENOENT;
	if (node->type != MJ_OBJECT)
		return EINVAL;

	/* The zone's name, or else the calendar's. */
	named = mj_get(node, "timeZone");
	if (named != NULL && named->type != MJ_LITERAL && named->type != MJ_STRING)
		return EINVAL;
	if (named != NULL && named->type == MJ_STRING)
		moment->label = google_zone_label(named->text);
	if (moment->label == NULL)
		moment->label = google_zone_label(calendar_zone);

	/* A day is told by its date alone, and is the same in every zone. */
	day = mj_get(node, "date");
	if (day != NULL && day->type != MJ_LITERAL) {
		if (day->type != MJ_STRING || day->text == NULL)
			return EINVAL;
		moment->all_day = 1;
		error = google_date_read(day->text, &moment->wall);
		if (error != 0)
			return error;
		return 0;
	}

	/* A time is a date and a time, with an offset or of the zone. */
	stamp = mj_get(node, "dateTime");
	if (stamp == NULL || stamp->type != MJ_STRING || stamp->text == NULL)
		return EINVAL;
	error = ol_json_time(stamp->text, &moment->instant, &nanoseconds);
	if (error != 0) {
		error = google_clock_read(stamp->text, moment->label, &moment->instant);
		if (error != 0)
			return error;
	}

	/* Succeeded: the time is read. */
	return 0;
}

/*
 * Sets one time of the event.
 *
 * A day keeps its date only.  A known zone gives its clock and its IANA name;
 * a zone nobody knows keeps the clock of UTC and the name as it came; with no
 * name the time is of UTC.
 */
static void
google_when_set(
	struct ce_when *when,
	const struct google_moment *moment)
{
	const struct ce_zone *zone;
	const char *name;
	size_t length;
	int east;

	/* Starts from an empty time. */
	memset(when, 0, sizeof(*when));

	/* A day is its date. */
	if (moment->all_day != 0) {
		when->all_day = 1;
		ce_zone_clock(ce_zone_utc(), moment->wall, &when->clock, &east);
		when->instant = CE_NO_INSTANT;
		return;
	}

	/* Finds the zone of the name, and the name the record keeps. */
	zone = ce_zone_utc();
	name = "UTC";
	if (moment->label != NULL) {
		zone = google_zone_find(moment->label);
		name = moment->label;
		if (zone != NULL)
			name = ce_zone_name(zone);
	}

	/* A name too long for the record is cut; a told one never is. */
	length = strlen(name);
	if (length >= sizeof(when->zone_name))
		length = sizeof(when->zone_name) - 1U;
	memcpy(when->zone_name, name, length);
	when->zone_name[length] = '\0';

	/* The clock is the zone's, or UTC's where nobody knows the zone. */
	when->zone = zone;
	when->instant = moment->instant;
	if (zone != NULL) {
		ce_zone_clock(zone, moment->instant, &when->clock, &east);
	} else {
		ce_zone_clock(ce_zone_utc(), moment->instant, &when->clock, &east);
	}
}

/* Tells what kind of item an element makes. */
static unsigned
google_kind(
	struct mj_value *json,
	const struct gc_head *head)
{
	int cancelled;

	/* A cancelled turn is a removed one. */
	cancelled = google_word_is(json, "status", "cancelled");
	if (head->master != NULL && cancelled != 0)
		return CE_ITEM_GONE;
	if (head->master != NULL)
		return CE_ITEM_CHANGE;
	if (head->series != 0)
		return CE_ITEM_SERIES;

	/* Succeeded: an event that happens once. */
	return CE_ITEM_ONE;
}

/* Reads the id, the entity tag, the uid and a turn's series. */
static int
google_names(
	struct mj_value *json,
	const struct gc_head *head,
	const struct gc_where *where,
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
	etag = google_string(json, "etag");
	length = 0U;
	if (etag != NULL)
		length = strlen(etag);
	if (etag != NULL && length <= CE_ITEM_ETAG_MAX) {
		error = ce_event_text(&event->etag, etag);
		if (error != 0)
			return error;
	}

	/* The uid of an event that is not a removed turn. */
	uid = google_string(json, "iCalUID");
	length = 0U;
	if (uid != NULL)
		length = strlen(uid);
	if (uid != NULL && length <= CE_ITEM_UID_MAX && item->kind != CE_ITEM_GONE) {
		error = ce_event_text(&event->uid, uid);
		if (error != 0)
			return error;
	}

	/* A turn names its series by the key of the master. */
	if (head->master != NULL) {
		error = google_series_key(head, where->stream, item);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names are read. */
	return 0;
}

/* Writes the key of the master of a turn's series. */
static int
google_series_key(
	const struct gc_head *head,
	const char *stream,
	struct ce_item *item)
{
	char id[CE_ITEM_ID_ROOM];
	char key[GOOGLE_KEY_ROOM];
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
 * Reads the start and the end.  An end that is not told, or one before the
 * start, is the start.
 */
static int
google_times(
	struct mj_value *json,
	const struct gc_where *where,
	struct ce_event *event)
{
	struct google_moment start;
	struct google_moment end;
	int64_t start_at;
	int64_t end_at;
	int error;

	/* There is no event without a start. */
	error = google_moment_read(mj_get(json, "start"), where->zone, &start);
	if (error != 0)
		return EINVAL;
	google_when_set(&event->start, &start);

	/* The end, or one made from the start. */
	error = google_moment_read(mj_get(json, "end"), where->zone, &end);
	if (error == ENOENT) {
		event->end = event->start;
		return 0;
	}
	if (error != 0)
		return error;

	/* An end is a day just when the start is. */
	if (end.all_day != start.all_day)
		return EINVAL;
	google_when_set(&event->end, &end);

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
 * The series runs in the master's zone; when the master is not known, in the
 * zone the original start is told in.
 */
static int
google_original(
	struct mj_value *json,
	const struct gc_where *where,
	struct ce_event *event)
{
	struct google_moment moment;
	const struct ce_zone *zone;
	struct ce_time clock;
	int east;
	int error;

	/* A turn is not known without its original start. */
	error = google_moment_read(mj_get(json, "originalStartTime"), where->zone, &moment);
	if (error != 0)
		return EINVAL;

	/* A day is its date; a time is read on the series' clock. */
	if (moment.all_day != 0) {
		ce_zone_clock(ce_zone_utc(), moment.wall, &clock, &east);
	} else {
		zone = NULL;
		if (where->series_start != NULL) {
			zone = where->series_start->zone;
		} else if (moment.label != NULL) {
			zone = google_zone_find(moment.label);
		}

		/* A series in a zone nobody knows runs on the clock of UTC. */
		if (zone == NULL)
			zone = ce_zone_utc();
		ce_zone_clock(zone, moment.instant, &clock, &east);
	}
	error = ce_name_of(&clock, moment.all_day, event->original);
	if (error != 0)
		return error;

	/* Succeeded: the turn is named. */
	return 0;
}

/* Reads one attendee; 0 when it names nobody. */
static int
google_person_read(
	struct mj_value *entry,
	struct google_person *person)
{
	const char *word;
	size_t at;
	int room;
	int optional;
	int same;

	/* Starts from a person who answered nothing and must come. */
	memset(person, 0, sizeof(*person));
	person->answer = CE_ANSWER_NONE;
	person->part = CE_PART_MUST;
	if (entry == NULL || entry->type != MJ_OBJECT)
		return 0;

	/* A person is named by a name or an address. */
	person->name = google_string(entry, "displayName");
	person->mail = google_string(entry, "email");
	if (person->name == NULL && person->mail == NULL)
		return 0;

	/* The answer, when the service says a known word. */
	word = google_string(entry, "responseStatus");
	for (at = 0U; word != NULL && at < sizeof(google_answers) / sizeof(google_answers[0]); at++) {
		same = strcmp(google_answers[at].word, word);
		if (same == 0)
			person->answer = google_answers[at].value;
	}

	/* A room is a room, whether or not it is optional. */
	room = google_flag(entry, "resource");
	optional = google_flag(entry, "optional");
	if (room != 0) {
		person->part = CE_PART_ROOM;
	} else if (optional != 0) {
		person->part = CE_PART_MAY;
	}

	/* Whether it is the account, and whether it runs the meeting. */
	person->self = google_flag(entry, "self");
	person->host = google_flag(entry, "organizer");

	/* Succeeded: the person is read. */
	return 1;
}

/*
 * Puts the attendees in one list, and the organizer in front of them when
 * none of them is marked as such.  people holds room for every attendee and
 * the organizer; *count is the number of attendees before the call and of
 * people after it.
 */
static void
google_people_collect(
	struct mj_value *json,
	struct google_person *people,
	size_t *count)
{
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *organizer;
	const char *name;
	const char *mail;
	size_t used;
	size_t at;
	int hosted;
	int others;
	int organizer_me;
	int usable;

	/* The attendees that name somebody. */
	used = 0U;
	list = ol_json_array(json, "attendees");
	entry = NULL;
	if (list != NULL)
		entry = list->child;
	for (; entry != NULL && used < *count; entry = entry->next) {
		usable = google_person_read(entry, &people[used]);
		if (usable != 0)
			used++;
	}
	*count = used;

	/* Whether one of them runs it, and whether anyone else is there. */
	hosted = 0;
	others = 0;
	for (at = 0U; at < used; at++) {
		if (people[at].host != 0)
			hosted = 1;
		if (people[at].self == 0)
			others = 1;
	}

	/*
	 * A list with no organizer takes the one the event names, but not an
	 * empty list, and not one of the account's own with nobody else.
	 */
	organizer = ol_json_object(json, "organizer");
	name = google_string(organizer, "displayName");
	mail = google_string(organizer, "email");
	organizer_me = google_flag(organizer, "self");
	if (name == NULL && mail == NULL) {
		/* The event names nobody. */
		return;
	} else if (hosted != 0 || used == 0U) {
		return;
	} else if (organizer_me != 0 && others == 0) {
		return;
	}

	/* The organizer takes the first place. */
	memmove(people + 1, people, used * sizeof(*people));
	memset(&people[0], 0, sizeof(people[0]));
	people[0].name = name;
	people[0].mail = mail;
	people[0].answer = CE_ANSWER_NONE;
	people[0].part = CE_PART_MUST;
	people[0].self = organizer_me;
	people[0].host = 1;
	*count = used + 1U;
}

/*
 * Keeps at most CE_PEOPLE_MAX people in the event, oneself and the host among
 * them, and counts them all.
 */
static int
google_people_keep(
	const struct google_person *people,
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

	/* Makes room for the people kept. */
	held = count;
	if (held > CE_PEOPLE_MAX)
		held = CE_PEOPLE_MAX;
	event->people = calloc(held, sizeof(*event->people));
	if (event->people == NULL)
		return ENOMEM;

	/* Copies the people kept, in the order they came. */
	for (at = 0U; at < count; at++) {
		take = 0;
		if (at == self_at || at == host_at) {
			take = 1;
		} else if (room != 0U) {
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
 * Reads who is in the event and one's own answer.  meeting tells whether
 * anyone but oneself is there, to whom a change may be told.
 */
static int
google_people(
	struct mj_value *json,
	struct ce_event *event,
	struct google_meeting *meeting)
{
	struct google_person *people;
	struct mj_value *list;
	struct mj_value *entry;
	unsigned answer;
	size_t count;
	size_t at;
	int omitted;
	int error;

	/* Room for every attendee and the organizer. */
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
	google_people_collect(json, people, &count);
	error = google_people_keep(people, count, event);

	/* Finds the account's row and anyone else. */
	answer = CE_ANSWER_NONE;
	for (at = 0U; error == 0 && at < count; at++) {
		if (people[at].self == 0) {
			meeting->others = 1;
		} else if (meeting->own_row == 0) {
			meeting->own_row = 1;
			answer = people[at].answer;
		}
	}
	free(people);
	if (error != 0)
		return error;

	/* People the service left out of the list are others all the same. */
	omitted = google_flag(json, "attendeesOmitted");
	if (omitted != 0)
		meeting->others = 1;
	meeting->organizer_me = google_flag(ol_json_object(json, "organizer"), "self");

	/* Nobody else means nothing was answered. */
	event->answer = CE_ANSWER_NONE;
	if (meeting->others == 0)
		return 0;

	/* The organizer hosts; an invited one's answer is its row's. */
	if (meeting->organizer_me != 0) {
		event->answer = CE_ANSWER_HOST;
	} else {
		event->answer = answer;
	}

	/* Succeeded: the people are read. */
	return 0;
}

/* Gives the canonical name of a repetition line's first word; 0 when it is one. */
static int
google_rule_name(
	const char *line,
	size_t length,
	const char **name)
{
	size_t wanted;
	size_t at;
	int order;

	/* Compares the word with each of the names kept, of either case. */
	for (at = 0U; at < sizeof(google_rule_names) / sizeof(google_rule_names[0]); at++) {
		wanted = strlen(google_rule_names[at]);
		if (wanted != length)
			continue;
		order = strncasecmp(line, google_rule_names[at], length);
		if (order == 0) {
			*name = google_rule_names[at];
			return 0;
		}
	}

	/* Not a line an item keeps. */
	return ENOENT;
}

/*
 * Reads a master's repetition lines.  A line that cannot be kept makes the
 * series shown in part.
 */
static int
google_rules(
	struct mj_value *json,
	struct ce_item *item)
{
	struct mj_value *recurrence;
	struct mj_value *child;
	const char *name;
	char *line;
	size_t length;
	size_t head;
	size_t total;
	size_t at;
	unsigned char byte;
	int broken;
	int error;

	/* Room for the lines that may be kept; the head told there is one. */
	recurrence = ol_json_array(json, "recurrence");
	item->rules = calloc(CE_ITEM_RULES_MAX, sizeof(*item->rules));
	if (item->rules == NULL)
		return ENOMEM;

	/* Takes the lines one by one. */
	total = 0U;
	for (child = recurrence->child; child != NULL; child = child->next) {
		if (child->type != MJ_STRING || child->text == NULL) {
			item->partly = 1;
			continue;
		}

		/* The line starts with a name followed by ':' or ';'. */
		head = strcspn(child->text, ":;");
		name = NULL;
		error = ENOENT;
		if (child->text[head] != '\0')
			error = google_rule_name(child->text, head, &name);
		if (error != 0) {
			item->partly = 1;
			continue;
		}

		/* The lines stay few and short, and hold no control character. */
		length = strlen(child->text);
		broken = 0;
		for (at = 0U; at < length; at++) {
			byte = (unsigned char)child->text[at];
			if (byte < 0x20 || byte == 0x7f)
				broken = 1;
		}
		if (item->rule_count == CE_ITEM_RULES_MAX || length > CE_ITEM_RULE_MAX - total || broken != 0) {
			item->partly = 1;
			continue;
		}

		/* The item owns a copy with the name written one way. */
		line = strdup(child->text);
		if (line == NULL)
			return ENOMEM;
		memcpy(line, name, head);
		item->rules[item->rule_count] = line;
		item->rule_count++;
		total += length;
	}

	/* Succeeded: the series has its lines. */
	return 0;
}

/* Sets what may be done with the event, and whom a change tells. */
static void
google_abilities(
	struct mj_value *json,
	const struct gc_where *where,
	const struct google_meeting *meeting,
	struct ce_item *item)
{
	struct ce_event *event;
	const struct ce_when *series;
	const char *type;
	unsigned can;
	int plain;
	int modify;
	int locked;
	int unknown;
	int same;

	/* An event of a special type is only looked at. */
	event = item->event;
	type = google_string(json, "eventType");
	plain = 1;
	if (type != NULL) {
		same = strcmp(type, "default");
		if (same != 0)
			plain = 0;
	}

	/* One's own event, or one alone, or an invitation. */
	can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
	if (meeting->organizer_me == 0 && meeting->others != 0) {
		can = CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET | CE_CAN_QUIET_ONE;
		if (meeting->own_row != 0)
			can |= CE_CAN_ANSWER;
		modify = google_flag(json, "guestsCanModify");
		if (modify != 0)
			can |= CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES;
	}

	/* A locked copy does not let its main fields be written or removed. */
	locked = google_flag(json, "locked");
	if (locked != 0)
		can &= ~(CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE);

	/* A time in a zone nobody knows, or lines not all kept, is not moved. */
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

	/* Nothing at all may be done with a special event. */
	if (plain == 0)
		can = 0U;
	event->can = can;

	/* Anyone else may be told of a change or a removal; an alarm is kept quiet. */
	if (meeting->others != 0)
		event->marks |= CE_TELLS_CHANGE | CE_TELLS_DELETE;
}

/* Tells whether a text looks like HTML: a '<' with a '>' after it. */
static int
google_has_markup(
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

/* Copies a text with its CR LF ends as LF. */
static int
google_lines(
	const char *content,
	char **text)
{
	size_t length;
	size_t at;
	size_t used;
	char *copy;

	/* The copy is never longer than the text. */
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

/* Reads the description as the notes, and marks a body whose decoration is lost. */
static int
google_notes(
	struct mj_value *json,
	struct ce_event *event)
{
	const char *content;
	char *text;
	size_t length;
	int markup;
	int rich;
	int error;

	/* No description, no notes. */
	content = google_string(json, "description");
	if (content == NULL)
		return 0;

	/* The words of an HTML description, or a plain one as it is. */
	text = NULL;
	rich = 0;
	markup = google_has_markup(content);
	if (markup != 0) {
		length = strlen(content);
		error = cs_notes_from_html(content, length, &text, &rich);
	} else {
		error = google_lines(content, &text);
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

/*
 * Gives the address to join the meeting, or else the event's page, when
 * secure; NULL: none.
 */
static const char *
google_link(
	struct mj_value *json)
{
	struct mj_value *points;
	struct mj_value *point;
	const char *link;
	int video;
	int secure;

	/* The video entry of the conference first. */
	points = ol_json_array(ol_json_object(json, "conferenceData"), "entryPoints");
	point = NULL;
	if (points != NULL)
		point = points->child;
	for (; point != NULL; point = point->next) {
		video = google_word_is(point, "entryPointType", "video");
		link = google_string(point, "uri");
		secure = google_secure(link);
		if (video != 0 && secure != 0)
			return link;
	}

	/* Then the meeting's own address. */
	link = google_string(json, "hangoutLink");
	secure = google_secure(link);
	if (secure != 0)
		return link;

	/* Then the event's page. */
	link = google_string(json, "htmlLink");
	secure = google_secure(link);
	if (secure != 0)
		return link;

	/* No address can be offered. */
	return NULL;
}

/* Reads the title, the place, the notes and the link. */
static int
google_texts(
	struct mj_value *json,
	struct ce_event *event)
{
	const char *title;
	const char *place;
	const char *link;
	int error;

	/* The title. */
	title = google_string(json, "summary");
	if (title != NULL) {
		error = ce_event_text(&event->title, title);
		if (error != 0)
			return error;
	}

	/* The place. */
	place = google_string(json, "location");
	if (place != NULL) {
		error = ce_event_text(&event->place, place);
		if (error != 0)
			return error;
	}

	/* The notes. */
	error = google_notes(json, event);
	if (error != 0)
		return error;

	/* The link. */
	link = google_link(json);
	if (link != NULL) {
		error = ce_event_text(&event->link, link);
		if (error != 0)
			return error;
	}

	/* Succeeded: the texts are read. */
	return 0;
}

/* Reads the minutes of a reminder that pops up; 0 when it is none. */
static int
google_popup(
	struct mj_value *entry,
	int *minutes)
{
	int64_t number;
	int popup;
	int error;

	/* Only a reminder that pops up is an alarm. */
	popup = google_word_is(entry, "method", "popup");
	if (popup == 0)
		return 0;

	/* The minutes lie where a record can hold them. */
	number = 0;
	error = ol_json_integer(entry, "minutes", &number);
	if (error != 0 || number < -CE_ALARM_FAR || number > CE_ALARM_FAR)
		return 0;
	*minutes = (int)number;

	/* Succeeded: an alarm. */
	return 1;
}

/* Adds an alarm to a list, once, while it has room. */
static void
google_alarm_add(
	int *alarms,
	unsigned *count,
	unsigned room,
	int minutes)
{
	unsigned at;

	/* The same minutes stand once. */
	for (at = 0U; at < *count; at++) {
		if (alarms[at] == minutes)
			return;
	}

	/* A full list takes no more. */
	if (*count >= room)
		return;
	alarms[*count] = minutes;
	(*count)++;
}

/* Reads the event's reminders: the calendar's own, a list, or none. */
static void
google_alarms(
	struct mj_value *json,
	struct ce_event *event)
{
	struct mj_value *reminders;
	struct mj_value *list;
	struct mj_value *entry;
	int minutes;
	int standard;
	int popup;
	int mail;

	/* Whether the calendar's own reminders apply. */
	reminders = ol_json_object(json, "reminders");
	standard = google_flag(reminders, "useDefault");

	/* The reminders the event tells; one by mail is more than the record holds. */
	list = ol_json_array(reminders, "overrides");
	entry = NULL;
	if (list != NULL)
		entry = list->child;
	for (; entry != NULL; entry = entry->next) {
		mail = google_word_is(entry, "method", "email");
		if (mail != 0)
			event->more |= CE_MORE_OTHER;
		if (standard != 0)
			continue;
		minutes = 0;
		popup = google_popup(entry, &minutes);
		if (popup != 0)
			google_alarm_add(event->alarms, &event->alarm_count, CE_ALARM_MAX, minutes);
	}

	/* The calendar's own, or none when no reminder pops up. */
	if (standard != 0) {
		event->marks |= CE_ALARM_DEFAULT;
	} else if (event->alarm_count == 0U) {
		event->marks |= CE_ALARM_NONE;
	}
}

/* Reads how the time shows, and what the record holds no more of. */
static void
google_extras(
	struct mj_value *json,
	struct ce_event *event)
{
	struct mj_value *attachments;
	struct mj_value *conference;
	struct mj_value *properties;
	const char *link;
	const char *color;
	int transparent;
	int tentative;
	int private_one;
	int confidential;

	/* How the time shows. */
	transparent = google_word_is(json, "transparency", "transparent");
	tentative = google_word_is(json, "status", "tentative");
	event->show = CE_SHOW_BUSY;
	if (transparent != 0) {
		event->show = CE_SHOW_FREE;
	} else if (tentative != 0) {
		event->show = CE_SHOW_TENTATIVE;
	}
	if (transparent != 0 || tentative != 0)
		event->more |= CE_MORE_SHOW;

	/* Attached files. */
	attachments = ol_json_array(json, "attachments");
	if (attachments != NULL && attachments->child != NULL)
		event->more |= CE_MORE_ATTACHMENTS;

	/* A meeting online. */
	link = google_string(json, "hangoutLink");
	conference = ol_json_object(json, "conferenceData");
	if (link != NULL || conference != NULL)
		event->more |= CE_MORE_ONLINE;

	/* A colour of its own. */
	color = google_string(json, "colorId");
	if (color != NULL)
		event->more |= CE_MORE_COLOR;

	/* Hidden from others who see the calendar. */
	private_one = google_word_is(json, "visibility", "private");
	confidential = google_word_is(json, "visibility", "confidential");
	if (private_one != 0 || confidential != 0) {
		event->more |= CE_MORE_PRIVATE;
		event->marks |= CE_PRIVATE;
	}

	/* Properties that other programs keep. */
	properties = ol_json_object(json, "extendedProperties");
	if (properties != NULL)
		event->more |= CE_MORE_OTHER;
}

/* Reads a colour, "#" and six hexadecimal digits. */
static int
google_hex(
	const char *text,
	uint32_t *color)
{
	uint32_t value;
	size_t length;
	size_t at;
	unsigned digit;

	/* A colour is its number sign and six digits. */
	length = strlen(text);
	if (length != 7U || text[0] != '#')
		return EINVAL;

	/* Takes the digits one by one. */
	value = 0U;
	for (at = 1U; at < 7U; at++) {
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

/*
 * Reads the stream, the id, the name, the zone, the entity tag and the colour
 * of a calendar.  The caller clears the calendar after a failure.
 */
static int
google_calendar_texts(
	struct mj_value *json,
	const char *id,
	struct ce_calendar *calendar)
{
	const char *name;
	const char *zone;
	const char *etag;
	const char *background;
	uint32_t color;
	size_t length;
	int error;

	/* The stream of the calendar's items is named from its id. */
	error = ce_stream_of(id, calendar->stream);
	if (error != 0)
		return error;
	calendar->id = strdup(id);
	if (calendar->id == NULL)
		return ENOMEM;

	/* The account's own name for it, or else the calendar's. */
	name = google_string(json, "summaryOverride");
	if (name == NULL)
		name = google_string(json, "summary");
	if (name != NULL) {
		calendar->name = strdup(name);
		if (calendar->name == NULL)
			return ENOMEM;
	}

	/* The zone its times are in. */
	zone = google_string(json, "timeZone");
	length = 0U;
	if (zone != NULL)
		length = strlen(zone);
	if (zone != NULL && length <= CE_CALENDAR_ZONE_MAX) {
		calendar->zone = strdup(zone);
		if (calendar->zone == NULL)
			return ENOMEM;
	}

	/* The entity tag tells a later change of the calendar. */
	etag = google_string(json, "etag");
	length = 0U;
	if (etag != NULL)
		length = strlen(etag);
	if (etag != NULL && length <= CE_CALENDAR_ETAG_MAX) {
		calendar->etag = strdup(etag);
		if (calendar->etag == NULL)
			return ENOMEM;
	}

	/* The colour, when it is told as one. */
	background = google_string(json, "backgroundColor");
	if (background != NULL) {
		error = google_hex(background, &color);
		if (error == 0) {
			calendar->color = color;
			calendar->has_color = 1;
		}
	}

	/* Succeeded: the texts are read. */
	return 0;
}

/* Reads the reminders the calendar gives its events. */
static void
google_calendar_alarms(
	struct mj_value *json,
	struct ce_calendar *calendar)
{
	struct mj_value *list;
	struct mj_value *entry;
	int minutes;
	int popup;

	/* Only those that pop up are alarms. */
	list = ol_json_array(json, "defaultReminders");
	entry = NULL;
	if (list != NULL)
		entry = list->child;
	for (; entry != NULL; entry = entry->next) {
		minutes = 0;
		popup = google_popup(entry, &minutes);
		if (popup != 0)
			google_alarm_add(calendar->alarms, &calendar->alarm_count, CE_CALENDAR_ALARM_MAX, minutes);
	}
}
