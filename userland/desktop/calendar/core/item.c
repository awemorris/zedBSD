/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads and writes the items of accounts' events (item.h).
 *
 * A time is a clock in a zone.  In a zone known here the moment is counted
 * from the clock again; in a zone nobody knows the told moment holds.  Every
 * field is checked while it is read, and what could not be read back is not
 * written.
 */

#include "userland/desktop/calendar/core/item.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/libonline/json.h"

/*
 * What is left out when an item is too large, each level with all before it:
 * first the notes, then most of the people, and last the whole object with
 * what may be done.
 */
#define ITEM_LEVEL_ALL 0U
#define ITEM_LEVEL_NO_NOTES 1U
#define ITEM_LEVEL_FEW_PEOPLE 2U
#define ITEM_LEVEL_NO_RAW 3U

/* The most words a set may hold in a record. */
#define ITEM_WORDS_MAX 64U

/* The most people a record counts, and the marks of what a change tells. */
#define ITEM_PEOPLE_ALL_MAX 1000000
#define ITEM_TELLS_MARKS (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM)

/* One word of the record and the bit or number it stands for. */
struct item_word {
	const char *word;
	unsigned value;
};

/*
 * The words of the kinds in a record, the word of kind n at n - 1.  They are
 * the whole set: a record with another word is refused.
 */
static const char *const item_kinds[] = {
	"one",
	"series",
	"change",
	"turn",
	"gone"
};

/* The names a line of a repetition may start with. */
static const char *const item_rule_names[] = {
	"RRULE",
	"RDATE",
	"EXDATE",
	"EXRULE"
};

/*
 * The words of the record's sets and single values.  A set is written in the
 * order of its table.  A word that is not in its table is passed over.
 */
static const struct item_word item_can[] = {
	{ "change", CE_CAN_CHANGE },
	{ "when", CE_CAN_WHEN },
	{ "notes", CE_CAN_NOTES },
	{ "delete", CE_CAN_DELETE },
	{ "answer", CE_CAN_ANSWER },
	{ "alarm", CE_CAN_ALARM },
	{ "quiet", CE_CAN_QUIET },
	{ "quiet_one", CE_CAN_QUIET_ONE }
};

/* What an event holds that the record does not. */
static const struct item_word item_more[] = {
	{ "attachments", CE_MORE_ATTACHMENTS },
	{ "online", CE_MORE_ONLINE },
	{ "categories", CE_MORE_CATEGORIES },
	{ "color", CE_MORE_COLOR },
	{ "private", CE_MORE_PRIVATE },
	{ "show", CE_MORE_SHOW },
	{ "rich", CE_MORE_RICH },
	{ "other", CE_MORE_OTHER }
};

/* Which changes the service tells the other people about. */
static const struct item_word item_tells[] = {
	{ "change", CE_TELLS_CHANGE },
	{ "delete", CE_TELLS_DELETE },
	{ "alarm", CE_TELLS_ALARM }
};

/* How the time shows to others. */
static const struct item_word item_show[] = {
	{ "busy", CE_SHOW_BUSY },
	{ "free", CE_SHOW_FREE },
	{ "tentative", CE_SHOW_TENTATIVE },
	{ "away", CE_SHOW_AWAY },
	{ "elsewhere", CE_SHOW_ELSEWHERE }
};

/* An answer to an invitation. */
static const struct item_word item_answer[] = {
	{ "none", CE_ANSWER_NONE },
	{ "yes", CE_ANSWER_YES },
	{ "maybe", CE_ANSWER_MAYBE },
	{ "no", CE_ANSWER_NO },
	{ "host", CE_ANSWER_HOST }
};

/* What a person is in the meeting. */
static const struct item_word item_part[] = {
	{ "must", CE_PART_MUST },
	{ "may", CE_PART_MAY },
	{ "room", CE_PART_ROOM }
};

static int item_words_read(struct mj_value *root, const char *key, const struct item_word *table, size_t count, unsigned *bits);
static int item_words_write(struct mj_value *root, const char *key, const struct item_word *table, size_t count, unsigned bits);
static int item_word_read(struct mj_value *object, const char *key, const struct item_word *table, size_t count, unsigned absent, unsigned *value);
static int item_word_write(struct mj_value *object, const char *key, const struct item_word *table, size_t count, unsigned value);
static int item_string_append(struct mj_value *array, const char *text);
static int item_choices_read(struct mj_value *root, struct ce_event *event);
static int item_people_read(struct mj_value *root, struct ce_event *event);
static int item_person_read(struct mj_value *object, struct ce_person *person);
static int item_choices_write(struct mj_value *root, const struct ce_item *item, unsigned level);
static int item_people_write(struct mj_value *root, const struct ce_event *event, unsigned level);
static int item_person_write(struct mj_value *array, const struct ce_person *person);
static int item_parts_read(struct mj_value *root, struct ce_item *item);
static int item_parts_write(struct mj_value *root, const struct ce_item *item, unsigned level);
static int item_clone(const struct mj_value *from, struct mj_value **copy);
static int item_raw_left_out(const struct ce_item *item, unsigned level);
static int item_svc_check(const struct mj_value *svc);
static int item_text(const struct ce_item *item, unsigned level, char **text, size_t *length);
static int item_kind_read(struct mj_value *root, struct ce_item *item);
static int item_kind_of_turn(unsigned kind);
static int item_names_read(struct mj_value *root, struct ce_item *item);
static int item_master_read(struct mj_value *root, struct ce_item *item);
static int item_texts_read(struct mj_value *root, struct ce_event *event);
static int item_mark_read(struct mj_value *root, const char *key, unsigned mark, unsigned *marks);
static int item_times_read(struct mj_value *root, struct ce_event *event);
static int item_end_read(struct mj_value *root, struct ce_event *event);
static int item_rules_read(struct mj_value *root, struct ce_item *item);
static int item_alarms_read(struct mj_value *root, struct ce_event *event);
static int item_rule_check(const char *line);
static int item_check(const struct ce_item *item);
static int item_names_write(struct mj_value *root, const struct ce_item *item);
static int item_texts_write(struct mj_value *root, const struct ce_event *event, unsigned level);
static int item_times_write(struct mj_value *root, const struct ce_event *event);
static int item_when_write(struct mj_value *root, const char *key, const struct ce_when *when);
static int item_rules_write(struct mj_value *root, const struct ce_item *item);
static int item_alarms_write(struct mj_value *root, const struct ce_event *event);

/*
 * Makes an item with an empty event.  Returns NULL when there is no memory.
 */
struct ce_item *
ce_item_new(void)
{
	struct ce_item *item;

	/* Makes the item itself. */
	item = calloc(1, sizeof(*item));
	if (item == NULL)
		return NULL;

	/* Gives it the event it carries, whose times have no moment yet. */
	item->event = ce_event_new();
	if (item->event == NULL) {
		free(item);
		return NULL;
	}

	/* Succeeded: the empty item. */
	return item;
}

/*
 * Releases an item and everything it owns.
 */
void
ce_item_free(
	struct ce_item *item)
{
	size_t at;

	/* A missing item holds nothing. */
	if (item == NULL)
		return;

	/* Releases the repetition lines one by one. */
	for (at = 0; at < item->rule_count; at++)
		free(item->rules[at]);
	free(item->rules);

	/* Releases the rest of what the item owns. */
	free(item->key);
	free(item->series);
	free(item->zones);
	free(item->raw);
	mj_free(item->svc);
	ce_event_free(item->event);
	free(item);
}

/*
 * Reads an item from its record.
 *
 * *item is NULL when the record is refused.
 */
int
ce_item_read(
	const void *bytes,
	size_t length,
	struct ce_item **item)
{
	struct mj_value *root;
	struct ce_item *parsed;
	int error;

	/* Refuses a missing output and empties it before anything else. */
	if (item == NULL)
		return EINVAL;
	*item = NULL;

	/* Parses the record and checks its version. */
	error = ce_json_open(bytes, length, &root);
	if (error != 0)
		return error;

	/* Makes the item the fields are read into. */
	parsed = ce_item_new();
	if (parsed == NULL) {
		mj_free(root);
		return ENOMEM;
	}

	/* Reads the fields, stopping at the first one refused. */
	error = item_kind_read(root, parsed);
	if (error == 0)
		error = item_names_read(root, parsed);
	if (error == 0)
		error = item_master_read(root, parsed);
	if (error == 0)
		error = item_texts_read(root, parsed->event);

	/* A removed turn has no time. */
	if (error == 0 && parsed->kind != CE_ITEM_GONE)
		error = item_times_read(root, parsed->event);
	if (error == 0)
		error = item_rules_read(root, parsed);
	if (error == 0)
		error = item_alarms_read(root, parsed->event);
	if (error == 0)
		error = item_choices_read(root, parsed->event);
	if (error == 0)
		error = item_people_read(root, parsed->event);
	if (error == 0)
		error = item_parts_read(root, parsed);
	mj_free(root);

	/* Drops the half read item when any field was refused. */
	if (error != 0) {
		ce_item_free(parsed);
		return error;
	}

	/* Hands the finished item to the caller. */
	*item = parsed;

	/* Succeeded: the caller owns the item. */
	return 0;
}

/*
 * Writes the record of an item, at most CE_ITEM_BYTES_MAX bytes.
 *
 * The title, the place, the notes and the names of people that are too long
 * are cut at a letter's edge; a link or a mail that is too long is left out,
 * as are zones over CE_ITEM_ZONES_MAX and a whole object over CE_ITEM_RAW_MAX
 * (with what may be done).  When the record is still too large, the notes are
 * left out first; then all people but oneself, the host and the first
 * CE_ITEM_PEOPLE_KEPT others; then the whole object and what may be done.  A
 * record too large even so gives EMSGSIZE.  The item is not changed.  The
 * caller frees the text.
 */
int
ce_item_write(
	const struct ce_item *item,
	char **text,
	size_t *length)
{
	char *written;
	size_t written_length;
	unsigned level;
	int error;

	/* Clears the outputs and refuses missing arguments. */
	if (text != NULL)
		*text = NULL;
	if (length != NULL)
		*length = 0;
	if (item == NULL || text == NULL || length == NULL)
		return EINVAL;

	/* Refuses an item that could not be read back. */
	error = item_check(item);
	if (error != 0)
		return error;

	/* Leaves more out, level by level, until the record fits. */
	for (level = ITEM_LEVEL_ALL; level <= ITEM_LEVEL_NO_RAW; level++) {
		written = NULL;
		written_length = 0;
		error = item_text(item, level, &written, &written_length);
		if (error != 0)
			return error;

		/* Keeps the first record that fits. */
		if (written_length <= CE_ITEM_BYTES_MAX) {
			*text = written;
			*length = written_length;
			break;
		}
		free(written);
	}

	/* Not even the least of it fits. */
	if (*text == NULL)
		return EMSGSIZE;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/*
 * Reads one time from {"t","z","u"}.
 *
 * A day has no zone.  In a zone known here, by its own or its Windows name,
 * the moment comes from the clock; otherwise it is the told one, or none.
 */
int
ce_when_from_json(
	struct mj_value *json,
	struct ce_when *when)
{
	struct mj_value *node;
	const char *text;
	size_t length;
	int64_t moment;
	int error;

	/* Refuses a missing output and empties it, with no moment known. */
	if (when == NULL)
		return EINVAL;
	memset(when, 0, sizeof(*when));
	when->instant = CE_NO_INSTANT;

	/* A time is an object. */
	if (json == NULL || json->type != MJ_OBJECT)
		return EINVAL;

	/* Reads the clock, or the day. */
	text = ol_json_text(json, "t");
	if (text == NULL)
		return EINVAL;
	error = ce_name_read(text, &when->clock, &when->all_day);
	if (error != 0)
		return EINVAL;

	/* A day is the same in every zone. */
	if (when->all_day != 0)
		return 0;

	/* A time without a zone is read on the reader's clock. */
	node = mj_get(json, "z");
	if (node == NULL)
		return 0;
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;
	length = strlen(node->text);
	if (length >= CE_ZONE_NAME_ROOM)
		return EINVAL;
	if (length == 0)
		return 0;

	/* Keeps the name as it came, and looks for the zone by either name. */
	memcpy(when->zone_name, node->text, length + 1);
	when->zone = ce_zone_named(when->zone_name);
	if (when->zone == NULL)
		when->zone = ce_zone_of_windows(when->zone_name);

	/* A known zone's rules say when the clock reads so. */
	if (when->zone != NULL) {
		when->instant = ce_zone_instant(when->zone, &when->clock, NULL);
		return 0;
	}

	/* A zone nobody knows leaves only the told moment, a number. */
	error = ce_json_number(json, "u", INT64_MIN, INT64_MAX, CE_NO_INSTANT, &moment);
	if (error != 0)
		return error;
	when->instant = moment;

	/* Succeeded: the time is read. */
	return 0;
}

/*
 * Writes one time as {"t","z","u"}.
 *
 * A day, and a time without a zone, are only "t".  The caller owns the object.
 */
int
ce_when_to_json(
	const struct ce_when *when,
	struct mj_value **json)
{
	struct mj_value *object;
	char name[CE_NAME_ROOM];
	int64_t moment;
	int error;

	/* Refuses missing arguments and empties the output. */
	if (json == NULL)
		return EINVAL;
	*json = NULL;
	if (when == NULL)
		return EINVAL;

	/* Writes the clock, or the day; a date the calendar lacks is refused. */
	error = ce_name_of(&when->clock, when->all_day, name);
	if (error != 0)
		return error;

	/* Builds the object around the name. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = ol_json_set_text(object, "t", name);

	/* A time in a zone tells the zone and, when known, the moment. */
	if (error == 0 && when->all_day == 0 && when->zone_name[0] != '\0') {
		error = ol_json_set_text(object, "z", when->zone_name);
		moment = when->instant;
		if (when->zone != NULL)
			moment = ce_zone_instant(when->zone, &when->clock, NULL);
		if (error == 0 && moment != CE_NO_INSTANT)
			error = ol_json_set_integer(object, "u", moment);
	}

	/* Drops the half made object. */
	if (error != 0) {
		mj_free(object);
		return error;
	}

	/* Hands the object to the caller. */
	*json = object;

	/* Succeeded: the time is written. */
	return 0;
}

/* Builds the record of a checked item at one level and serializes it. */
static int
item_text(
	const struct ce_item *item,
	unsigned level,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Builds the object field by field. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", CE_RECORD_VERSION);
	if (error == 0)
		error = item_names_write(root, item);
	if (error == 0)
		error = item_texts_write(root, item->event, level);

	/* A removed turn has no time. */
	if (error == 0 && item->kind != CE_ITEM_GONE)
		error = item_times_write(root, item->event);
	if (error == 0)
		error = item_rules_write(root, item);
	if (error == 0)
		error = item_alarms_write(root, item->event);
	if (error == 0)
		error = item_choices_write(root, item, level);
	if (error == 0)
		error = item_people_write(root, item->event, level);
	if (error == 0)
		error = item_parts_write(root, item, level);

	/* Serializes the object. */
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Reports why no text was made. */
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Reads which kind of item the record is. */
static int
item_kind_read(
	struct mj_value *root,
	struct ce_item *item)
{
	const char *word;
	unsigned kind;
	int same;

	/* The kind must be told. */
	word = ol_json_text(root, "kind");
	if (word == NULL)
		return EINVAL;

	/* Looks for the word among the kinds. */
	for (kind = CE_ITEM_ONE; kind <= CE_ITEM_GONE; kind++) {
		same = strcmp(word, item_kinds[kind - 1]);
		if (same == 0) {
			item->kind = kind;
			return 0;
		}
	}

	/* A word nobody knows is refused. */
	return EINVAL;
}

/* Tells whether an item of a kind stands for one turn of a series. */
static int
item_kind_of_turn(
	unsigned kind)
{
	/* A changed, a spread and a removed turn belong to a master. */
	if (kind == CE_ITEM_CHANGE)
		return 1;
	if (kind == CE_ITEM_TURN)
		return 1;
	if (kind == CE_ITEM_GONE)
		return 1;

	/* An event of its own or a master. */
	return 0;
}

/* Reads the ids and the entity tag. */
static int
item_names_read(
	struct mj_value *root,
	struct ce_item *item)
{
	struct ce_event *event;
	int error;

	event = item->event;

	/* The id must be there and must not be empty. */
	error = ce_json_copy(root, "id", CE_ITEM_ID_MAX, &event->id);
	if (error != 0)
		return error;
	if (event->id == NULL || event->id[0] == '\0')
		return EINVAL;

	/* The entity tag and the uid may be missing. */
	error = ce_json_copy(root, "etag", CE_ITEM_ETAG_MAX, &event->etag);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "uid", CE_ITEM_UID_MAX, &event->uid);
	if (error != 0)
		return error;

	/* Succeeded: the names are read. */
	return 0;
}

/* Reads, for a turn, which series it belongs to and which turn it is. */
static int
item_master_read(
	struct mj_value *root,
	struct ce_item *item)
{
	struct ce_time clock;
	const char *original;
	size_t length;
	int turn;
	int all_day;
	int error;

	/* Only a turn of a series has a master. */
	turn = item_kind_of_turn(item->kind);
	if (turn == 0)
		return 0;

	/* The master's key must be there. */
	error = ce_json_copy(root, "series", CE_ITEM_SERIES_MAX, &item->series);
	if (error != 0)
		return error;
	if (item->series == NULL || item->series[0] == '\0')
		return EINVAL;

	/* The turn's name is a day or a time of the series. */
	original = ol_json_text(root, "original");
	if (original == NULL)
		return EINVAL;
	error = ce_name_read(original, &clock, &all_day);
	if (error != 0)
		return EINVAL;
	length = strlen(original);
	memcpy(item->event->original, original, length + 1);

	/* Succeeded: the turn knows its master. */
	return 0;
}

/* Reads the title, the place, the notes and the link. */
static int
item_texts_read(
	struct mj_value *root,
	struct ce_event *event)
{
	int error;

	/* The texts may be missing; one over its limit is a broken record. */
	error = ce_json_copy(root, "title", CE_TITLE_MAX, &event->title);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "place", CE_PLACE_MAX, &event->place);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "notes", CE_NOTES_MAX, &event->notes);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "link", CE_PLACE_MAX, &event->link);
	if (error != 0)
		return error;

	/* Marks how the notes are. */
	error = item_mark_read(root, "notes_rich", CE_NOTES_RICH, &event->marks);
	if (error != 0)
		return error;
	error = item_mark_read(root, "notes_cut", CE_NOTES_CUT, &event->marks);
	if (error != 0)
		return error;

	/* Succeeded: the texts are read. */
	return 0;
}

/* Sets a mark of the event when its field, 0 or 1, is 1. */
static int
item_mark_read(
	struct mj_value *root,
	const char *key,
	unsigned mark,
	unsigned *marks)
{
	int64_t number;
	int error;

	/* Takes only 0 and 1. */
	error = ce_json_number(root, key, 0, 1, 0, &number);
	if (error != 0)
		return error;
	if (number != 0)
		*marks |= mark;

	/* Succeeded: the mark is read. */
	return 0;
}

/* Reads the start, which must be there, and the end. */
static int
item_times_read(
	struct mj_value *root,
	struct ce_event *event)
{
	struct mj_value *node;
	int error;

	/* A missing start is refused by the reader of a time. */
	node = mj_get(root, "start");
	error = ce_when_from_json(node, &event->start);
	if (error != 0)
		return error;

	/* The end is made from the start when it is not told. */
	error = item_end_read(root, event);
	if (error != 0)
		return error;

	/* Succeeded: the times are read. */
	return 0;
}

/*
 * Reads the end, which is not included in the event: without one a day lasts
 * that day and a time ends at once.  An end before the start is moved to it.
 */
static int
item_end_read(
	struct mj_value *root,
	struct ce_event *event)
{
	struct mj_value *node;
	int64_t start;
	int64_t end;
	int error;

	/* Makes a missing end from the start. */
	node = mj_get(root, "end");
	if (node == NULL) {
		event->end = event->start;
		if (event->end.all_day != 0)
			ce_clock_add(&event->end.clock, 1, 0);
		return 0;
	}

	/* Reads the told end, which is a day just when the start is. */
	error = ce_when_from_json(node, &event->end);
	if (error != 0)
		return error;
	if (event->end.all_day != event->start.all_day)
		return EINVAL;

	/* Compares the moments, as the zones of the two may differ. */
	start = ce_when_instant(&event->start, ce_zone_utc());
	end = ce_when_instant(&event->end, ce_zone_utc());
	if (end < start)
		event->end = event->start;

	/* Succeeded: the end is read. */
	return 0;
}

/* Reads the repetition of a series and how the turns come. */
static int
item_rules_read(
	struct mj_value *root,
	struct ce_item *item)
{
	struct mj_value *node;
	struct mj_value *child;
	int64_t number;
	size_t count;
	int error;

	/* How well the lines tell the rule, and whether turns come apart. */
	error = ce_json_number(root, "partly", 0, 1, 0, &number);
	if (error != 0)
		return error;
	item->partly = (int)number;
	error = ce_json_number(root, "turns", 0, 1, 0, &number);
	if (error != 0)
		return error;
	item->spread = (int)number;

	/* Only a master carries lines. */
	if (item->kind != CE_ITEM_SERIES)
		return 0;
	node = mj_get(root, "rules");
	/* A series that tells no line has none. */
	if (node == NULL)
		return 0;
	if (node->type != MJ_ARRAY)
		return EINVAL;

	/* Counts the lines before anything is copied. */
	count = 0;
	for (child = node->child; child != NULL; child = child->next)
		count++;
	/* Refuses too many, and allocates nothing for none. */
	if (count > CE_ITEM_RULES_MAX)
		return EINVAL;
	if (count == 0)
		return 0;
	item->rules = calloc(count, sizeof(*item->rules));
	if (item->rules == NULL)
		return ENOMEM;

	/* Checks and copies line by line; the item counts what it owns. */
	for (child = node->child; child != NULL; child = child->next) {
		if (child->type != MJ_STRING || child->text == NULL)
			return EINVAL;
		error = item_rule_check(child->text);
		if (error != 0)
			return EINVAL;
		item->rules[item->rule_count] = strdup(child->text);
		if (item->rules[item->rule_count] == NULL)
			return ENOMEM;
		item->rule_count++;
	}

	/* Succeeded: the lines are read. */
	return 0;
}

/* Reads the alarms: the calendar's own, a list, or none. */
static int
item_alarms_read(
	struct mj_value *root,
	struct ce_event *event)
{
	int64_t standard;
	int error;

	/* The calendar's alarms stand instead of a list. */
	error = ce_json_number(root, "alarm_default", 0, 1, 0, &standard);
	if (error != 0)
		return error;
	if (standard != 0) {
		event->marks |= CE_ALARM_DEFAULT;
		return 0;
	}

	/* Reads the event's own list. */
	error = ce_json_numbers(root,
				"alarms",
				-CE_ALARM_FAR,
				CE_ALARM_FAR,
				event->alarms,
				CE_ALARM_MAX,
				&event->alarm_count);
	if (error != 0)
		return error;

	/* A service's event that tells no alarm has none. */
	if (event->alarm_count == 0)
		event->marks |= CE_ALARM_NONE;

	/* Succeeded: the alarms are read. */
	return 0;
}

/* Checks a line of a repetition: its name and its bytes. */
static int
item_rule_check(
	const char *line)
{
	size_t length;
	size_t name_length;
	size_t at;
	unsigned char byte;
	int named;
	int order;

	/* Refuses a line that is too long. */
	length = strlen(line);
	if (length > CE_ITEM_RULE_MAX)
		return EMSGSIZE;

	/* The line starts with a known name followed by ':' or ';'. */
	named = 0;
	for (at = 0; at < sizeof(item_rule_names) / sizeof(item_rule_names[0]); at++) {
		name_length = strlen(item_rule_names[at]);
		order = strncmp(line, item_rule_names[at], name_length);
		if (order != 0)
			continue;
		if (line[name_length] == ':' || line[name_length] == ';')
			named = 1;
	}

	/* Refuses another kind of line. */
	if (named == 0)
		return EINVAL;

	/* A control character would start another line of the file. */
	for (at = 0; at < length; at++) {
		byte = (unsigned char)line[at];
		if (byte < 0x20 || byte == 0x7f)
			return EINVAL;
	}

	/* Succeeded: the line may stand in an item. */
	return 0;
}

/* Refuses an item whose record could not be read back. */
static int
item_check(
	const struct ce_item *item)
{
	const struct ce_event *event;
	struct ce_time clock;
	unsigned at;
	size_t line;
	int turn;
	int all_day;
	int error;

	/* An item has an event with an id, and a known kind. */
	event = item->event;
	if (event == NULL || event->id == NULL || event->id[0] == '\0')
		return EINVAL;
	if (item->kind < CE_ITEM_ONE || item->kind > CE_ITEM_GONE)
		return EINVAL;

	/* A turn names its master and itself. */
	turn = item_kind_of_turn(item->kind);
	if (turn != 0) {
		if (item->series == NULL || item->series[0] == '\0')
			return EINVAL;
		error = ce_name_read(event->original, &clock, &all_day);
		if (error != 0)
			return EINVAL;
	}

	/* The end is a day just when the start is. */
	if (item->kind != CE_ITEM_GONE && event->start.all_day != event->end.all_day)
		return EINVAL;

	/* The lines of a master are few and well formed. */
	if (item->kind == CE_ITEM_SERIES) {
		if (item->rule_count > CE_ITEM_RULES_MAX)
			return EMSGSIZE;
		if (item->rule_count != 0 && item->rules == NULL)
			return EINVAL;
		for (line = 0; line < item->rule_count; line++) {
			/* A missing line cannot be checked or written. */
			if (item->rules[line] == NULL)
				return EINVAL;
			error = item_rule_check(item->rules[line]);
			if (error != 0)
				return error;
		}
	}

	/* The alarms lie where reading accepts them. */
	if (event->alarm_count > CE_ALARM_MAX)
		return EINVAL;
	for (at = 0; at < event->alarm_count; at++) {
		if (event->alarms[at] < -CE_ALARM_FAR || event->alarms[at] > CE_ALARM_FAR)
			return EINVAL;
	}

	/* The service's part is an object that is not too large. */
	error = item_svc_check(item->svc);
	if (error != 0)
		return error;

	/* The people are there, and no more than can be counted. */
	if (event->person_count != 0 && event->people == NULL)
		return EINVAL;
	if (event->person_count > ITEM_PEOPLE_ALL_MAX || event->people_all > ITEM_PEOPLE_ALL_MAX)
		return EINVAL;

	/* Succeeded: the record can be read back. */
	return 0;
}

/* Writes the kind, the ids and, for a turn, its master. */
static int
item_names_write(
	struct mj_value *root,
	const struct ce_item *item)
{
	const struct ce_event *event;
	int turn;
	int error;

	event = item->event;

	/* The kind and the ids, none of which is cut. */
	error = ol_json_set_text(root, "kind", item_kinds[item->kind - 1]);
	if (error != 0)
		return error;
	error = ce_json_put(root, "id", event->id, CE_ITEM_ID_MAX, NULL);
	if (error != 0)
		return error;
	error = ce_json_put(root, "etag", event->etag, CE_ITEM_ETAG_MAX, NULL);
	if (error != 0)
		return error;
	error = ce_json_put(root, "uid", event->uid, CE_ITEM_UID_MAX, NULL);
	if (error != 0)
		return error;

	/* A turn tells its master. */
	turn = item_kind_of_turn(item->kind);
	if (turn != 0) {
		error = ce_json_put(root, "series", item->series, CE_ITEM_SERIES_MAX, NULL);
		if (error != 0)
			return error;
		error = ol_json_set_text(root, "original", event->original);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names are written. */
	return 0;
}

/* Writes the title, the place, the notes with their marks, and the link. */
static int
item_texts_write(
	struct mj_value *root,
	const struct ce_event *event,
	unsigned level)
{
	size_t length;
	int cut;
	int notes_cut;
	int error;

	/* The title and the place may be cut without a word of it. */
	cut = 0;
	error = ce_json_put(root, "title", event->title, CE_TITLE_MAX, &cut);
	if (error != 0)
		return error;
	error = ce_json_put(root, "place", event->place, CE_PLACE_MAX, &cut);
	if (error != 0)
		return error;

	/* Cut notes are told, so that they are not written back whole. */
	notes_cut = 0;

	/* Left out notes are told as cut. */
	if (level == ITEM_LEVEL_ALL) {
		error = ce_json_put(root, "notes", event->notes, CE_NOTES_MAX, &notes_cut);
		if (error != 0)
			return error;
	} else {
		notes_cut = 1;
	}
	/* Notes cut before now stay marked. */
	if ((event->marks & CE_NOTES_CUT) != 0)
		notes_cut = 1;

	/* Writes the mark of cut notes. */
	if (notes_cut != 0) {
		error = ol_json_set_integer(root, "notes_cut", 1);
		if (error != 0)
			return error;
	}

	/* Tells that the notes hold formatting. */
	if ((event->marks & CE_NOTES_RICH) != 0) {
		error = ol_json_set_integer(root, "notes_rich", 1);
		if (error != 0)
			return error;
	}

	/* A cut link would lead elsewhere, so a long one is left out. */
	if (event->link == NULL)
		return 0;
	length = strlen(event->link);
	if (length > CE_PLACE_MAX)
		return 0;
	error = ce_json_put(root, "link", event->link, CE_PLACE_MAX, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the texts are written. */
	return 0;
}

/* Writes the start and the end. */
static int
item_times_write(
	struct mj_value *root,
	const struct ce_event *event)
{
	int error;

	/* The start and then the end. */
	error = item_when_write(root, "start", &event->start);
	if (error != 0)
		return error;
	error = item_when_write(root, "end", &event->end);
	if (error != 0)
		return error;

	/* Succeeded: the times are written. */
	return 0;
}

/* Adds one time under a key. */
static int
item_when_write(
	struct mj_value *root,
	const char *key,
	const struct ce_when *when)
{
	struct mj_value *object;
	int error;

	/* Builds the time and hands it to the record, which then owns it. */
	error = ce_when_to_json(when, &object);
	if (error != 0)
		return error;
	error = mj_attach(root, key, object);
	if (error != 0) {
		mj_free(object);
		return error;
	}

	/* Succeeded: the record holds the time. */
	return 0;
}

/* Writes a master's lines and how the turns come. */
static int
item_rules_write(
	struct mj_value *root,
	const struct ce_item *item)
{
	struct mj_value *array;
	size_t at;
	int error;

	/* Only a master carries lines. */
	if (item->kind == CE_ITEM_SERIES && item->rule_count != 0) {
		/* The record owns the list as soon as it is attached. */
		array = mj_new(MJ_ARRAY);
		if (array == NULL)
			return ENOMEM;
		error = mj_attach(root, "rules", array);
		if (error != 0) {
			mj_free(array);
			return error;
		}

		/* Adds one string for each line. */
		for (at = 0; at < item->rule_count; at++) {
			error = item_string_append(array, item->rules[at]);
			if (error != 0)
				return error;
		}
	}

	/* The two flags are told only when they are set. */
	if (item->partly != 0) {
		error = ol_json_set_integer(root, "partly", 1);
		if (error != 0)
			return error;
	}

	/* The record calls spread turns "turns". */
	if (item->spread != 0) {
		error = ol_json_set_integer(root, "turns", 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the repetition is written. */
	return 0;
}

/* Writes the alarms: that the calendar's stand, or the event's own list. */
static int
item_alarms_write(
	struct mj_value *root,
	const struct ce_event *event)
{
	int error;

	/* The calendar's alarms stand instead of a list. */
	if ((event->marks & CE_ALARM_DEFAULT) != 0) {
		error = ol_json_set_integer(root, "alarm_default", 1);
		if (error != 0)
			return error;
		return 0;
	}

	/* An event marked to ring nothing tells no list. */
	if ((event->marks & CE_ALARM_NONE) != 0)
		return 0;

	/* Writes the event's own list, if it has one. */
	error = ce_json_put_numbers(root, "alarms", event->alarms, event->alarm_count);
	if (error != 0)
		return error;

	/* Succeeded: the alarms are written. */
	return 0;
}

/* Reads a set of words into bits; a missing set holds none. */
static int
item_words_read(
	struct mj_value *root,
	const char *key,
	const struct item_word *table,
	size_t count,
	unsigned *bits)
{
	struct mj_value *node;
	struct mj_value *child;
	unsigned used;
	size_t at;
	int same;

	*bits = 0;

	/* A missing set is empty. */
	node = mj_get(root, key);
	if (node == NULL)
		return 0;
	if (node->type != MJ_ARRAY)
		return EINVAL;

	/* Adds the bit of every word that is known. */
	used = 0;
	for (child = node->child; child != NULL; child = child->next) {
		if (child->type != MJ_STRING || child->text == NULL)
			return EINVAL;
		if (used >= ITEM_WORDS_MAX)
			return EINVAL;
		used++;
		for (at = 0; at < count; at++) {
			same = strcmp(child->text, table[at].word);
			if (same == 0)
				*bits |= table[at].value;
		}
	}

	/* Succeeded: the set is read. */
	return 0;
}

/* Writes the words of the bits, in the order of the table; none for 0. */
static int
item_words_write(
	struct mj_value *root,
	const char *key,
	const struct item_word *table,
	size_t count,
	unsigned bits)
{
	struct mj_value *array;
	size_t at;
	int error;

	/* An empty set is left out. */
	if (bits == 0)
		return 0;

	/* The record owns the list as soon as it is attached. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(root, key, array);
	if (error != 0) {
		mj_free(array);
		return error;
	}

	/* Adds the word of every bit that is set. */
	for (at = 0; at < count; at++) {
		if ((bits & table[at].value) == 0)
			continue;
		error = item_string_append(array, table[at].word);
		if (error != 0)
			return error;
	}

	/* Succeeded: the set is written. */
	return 0;
}

/* Reads one word into its number; a missing or unknown one gives absent. */
static int
item_word_read(
	struct mj_value *object,
	const char *key,
	const struct item_word *table,
	size_t count,
	unsigned absent,
	unsigned *value)
{
	struct mj_value *node;
	size_t at;
	int same;

	*value = absent;

	/* A missing word gives the usual value. */
	node = mj_get(object, key);
	if (node == NULL)
		return 0;
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;

	/* Looks for the word in the table. */
	for (at = 0; at < count; at++) {
		same = strcmp(node->text, table[at].word);
		if (same == 0)
			*value = table[at].value;
	}

	/* Succeeded: the word is read. */
	return 0;
}

/* Writes the word of a number; 0, the usual value, is left out. */
static int
item_word_write(
	struct mj_value *object,
	const char *key,
	const struct item_word *table,
	size_t count,
	unsigned value)
{
	size_t at;
	int error;

	/* The usual value is what a missing word reads as. */
	if (value == 0)
		return 0;

	/* Writes the first word that stands for the number. */
	for (at = 0; at < count; at++) {
		if (table[at].value != value)
			continue;
		error = ol_json_set_text(object, key, table[at].word);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the word is written. */
	return 0;
}

/* Adds one string to a list. */
static int
item_string_append(
	struct mj_value *array,
	const char *text)
{
	struct mj_value *element;

	/* Makes the element and copies the text into it. */
	element = mj_new(MJ_STRING);
	if (element == NULL)
		return ENOMEM;
	element->text = strdup(text);
	if (element->text == NULL) {
		mj_free(element);
		return ENOMEM;
	}

	/* The list owns the element from here. */
	mj_append(array, element);

	/* Succeeded: the string is added. */
	return 0;
}

/* Reads one's answer, how the time shows, and what may be done. */
static int
item_choices_read(
	struct mj_value *root,
	struct ce_event *event)
{
	unsigned tells;
	int error;

	/* The single values. */
	error = item_word_read(root, "answer", item_answer, sizeof(item_answer) / sizeof(item_answer[0]), CE_ANSWER_NONE, &event->answer);
	if (error != 0)
		return error;
	error = item_word_read(root, "show", item_show, sizeof(item_show) / sizeof(item_show[0]), CE_SHOW_BUSY, &event->show);
	if (error != 0)
		return error;

	/* Without "can" an event is only looked at. */
	error = item_words_read(root, "can", item_can, sizeof(item_can) / sizeof(item_can[0]), &event->can);
	if (error != 0)
		return error;
	error = item_words_read(root, "more", item_more, sizeof(item_more) / sizeof(item_more[0]), &event->more);
	if (error != 0)
		return error;

	/* What a change tells the others, and whether the event is private. */
	error = item_words_read(root, "tells", item_tells, sizeof(item_tells) / sizeof(item_tells[0]), &tells);
	if (error != 0)
		return error;
	event->marks |= tells;
	error = item_mark_read(root, "private", CE_PRIVATE, &event->marks);
	if (error != 0)
		return error;

	/* Succeeded: the choices are read. */
	return 0;
}

/* Reads the people of the meeting and how many there are in all. */
static int
item_people_read(
	struct mj_value *root,
	struct ce_event *event)
{
	struct mj_value *node;
	struct mj_value *child;
	size_t count;
	int64_t all;
	int error;

	node = mj_get(root, "people");
	if (node != NULL && node->type != MJ_ARRAY)
		return EINVAL;

	/* Counts the people before anything is made for them. */
	count = 0;
	if (node != NULL) {
		for (child = node->child; child != NULL; child = child->next)
			count++;
	}

	/* Refuses more than an event keeps. */
	if (count > CE_PEOPLE_MAX)
		return EINVAL;

	/* Reads them one by one; the event counts each before it is filled. */
	if (count != 0) {
		event->people = calloc(count, sizeof(*event->people));
		if (event->people == NULL)
			return ENOMEM;
		for (child = node->child; child != NULL; child = child->next) {
			if (child->type != MJ_OBJECT)
				return EINVAL;
			event->person_count++;
			error = item_person_read(child, &event->people[event->person_count - 1]);
			if (error != 0)
				return error;
		}
	}

	/* The number of all is never below the number told. */
	error = ce_json_number(root, "people_count", 0, ITEM_PEOPLE_ALL_MAX, 0, &all);
	if (error != 0)
		return error;
	if ((size_t)all < event->person_count)
		all = (int64_t)event->person_count;
	event->people_all = (unsigned)all;

	/* Succeeded: the people are read. */
	return 0;
}

/* Reads one person. */
static int
item_person_read(
	struct mj_value *object,
	struct ce_person *person)
{
	int64_t self;
	int64_t host;
	int error;

	/* The name and the mail may be missing. */
	error = ce_json_copy(object, "name", CE_PERSON_NAME_MAX, &person->name);
	if (error != 0)
		return error;
	error = ce_json_copy(object, "mail", CE_PERSON_MAIL_MAX, &person->mail);
	if (error != 0)
		return error;

	/* What the person answered and is in the meeting. */
	error = item_word_read(object, "answer", item_answer, sizeof(item_answer) / sizeof(item_answer[0]), CE_ANSWER_NONE, &person->answer);
	if (error != 0)
		return error;
	error = item_word_read(object, "part", item_part, sizeof(item_part) / sizeof(item_part[0]), CE_PART_MUST, &person->part);
	if (error != 0)
		return error;

	/* Whether it is oneself, and whether it holds the meeting. */
	error = ce_json_number(object, "self", 0, 1, 0, &self);
	if (error != 0)
		return error;
	person->self = (int)self;
	error = ce_json_number(object, "host", 0, 1, 0, &host);
	if (error != 0)
		return error;
	person->host = (int)host;

	/* Succeeded: the person is read. */
	return 0;
}

/* Writes one's answer, how the time shows, and what may be done. */
static int
item_choices_write(
	struct mj_value *root,
	const struct ce_item *item,
	unsigned level)
{
	const struct ce_event *event;
	unsigned can;
	int left_out;
	int error;

	event = item->event;

	/*
	 * Notes that were left out must not be written back as empty, and
	 * without its whole object an event cannot be written back at all.
	 */
	can = event->can;
	if (level >= ITEM_LEVEL_NO_NOTES)
		can &= ~CE_CAN_NOTES;
	left_out = item_raw_left_out(item, level);
	if (left_out != 0)
		can = 0;

	/* The single values. */
	error = item_word_write(root, "answer", item_answer, sizeof(item_answer) / sizeof(item_answer[0]), event->answer);
	if (error != 0)
		return error;
	error = item_word_write(root, "show", item_show, sizeof(item_show) / sizeof(item_show[0]), event->show);
	if (error != 0)
		return error;

	/* The sets. */
	error = item_words_write(root, "can", item_can, sizeof(item_can) / sizeof(item_can[0]), can);
	if (error != 0)
		return error;
	error = item_words_write(root, "more", item_more, sizeof(item_more) / sizeof(item_more[0]), event->more);
	if (error != 0)
		return error;
	error = item_words_write(root, "tells", item_tells, sizeof(item_tells) / sizeof(item_tells[0]), event->marks & ITEM_TELLS_MARKS);
	if (error != 0)
		return error;

	/* Private is a mark of its own, not the "private" of "more". */
	if ((event->marks & CE_PRIVATE) != 0) {
		error = ol_json_set_integer(root, "private", 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the choices are written. */
	return 0;
}

/* Writes the people, at most as many as an event keeps, and their number. */
static int
item_people_write(
	struct mj_value *root,
	const struct ce_event *event,
	unsigned level)
{
	struct mj_value *array;
	const struct ce_person *person;
	size_t at;
	size_t all;
	size_t written;
	size_t others;
	int error;

	/* The number of all is at least the number held. */
	all = event->person_count;
	if (event->people_all > all)
		all = event->people_all;
	written = 0;

	/* The record owns the list as soon as it is attached. */
	if (event->person_count != 0) {
		array = mj_new(MJ_ARRAY);
		if (array == NULL)
			return ENOMEM;
		error = mj_attach(root, "people", array);
		if (error != 0) {
			mj_free(array);
			return error;
		}

		/*
		 * Writes the first ones.  In a large item only a few others
		 * stay beside oneself and the host, so that the meeting does
		 * not look like an event of oneself alone.
		 */
		others = 0;
		for (at = 0; at < event->person_count && written < CE_PEOPLE_MAX; at++) {
			person = &event->people[at];
			if (level >= ITEM_LEVEL_FEW_PEOPLE && person->self == 0 && person->host == 0) {
				/* Passes over the others after the ones kept. */
				if (others == CE_ITEM_PEOPLE_KEPT)
					continue;
				others++;
			}
			error = item_person_write(array, person);
			if (error != 0)
				return error;
			written++;
		}
	}

	/* Tells the number only when it says more than the list. */
	if (all > written) {
		error = ol_json_set_integer(root, "people_count", (int64_t)all);
		if (error != 0)
			return error;
	}

	/* Succeeded: the people are written. */
	return 0;
}

/* Adds one person to the list. */
static int
item_person_write(
	struct mj_value *array,
	const struct ce_person *person)
{
	struct mj_value *object;
	size_t length;
	int cut;
	int error;

	/* The list owns the person from here. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	mj_append(array, object);

	/* A long name is cut. */
	cut = 0;
	error = ce_json_put(object, "name", person->name, CE_PERSON_NAME_MAX, &cut);
	if (error != 0)
		return error;

	/* A cut mail would name somebody else, so a long one is left out. */
	length = 0;
	if (person->mail != NULL)
		length = strlen(person->mail);
	if (length <= CE_PERSON_MAIL_MAX) {
		error = ce_json_put(object, "mail", person->mail, CE_PERSON_MAIL_MAX, NULL);
		if (error != 0)
			return error;
	}

	/* The answer and the part. */
	error = item_word_write(object, "answer", item_answer, sizeof(item_answer) / sizeof(item_answer[0]), person->answer);
	if (error != 0)
		return error;
	error = item_word_write(object, "part", item_part, sizeof(item_part) / sizeof(item_part[0]), person->part);
	if (error != 0)
		return error;

	/* The two flags are told only when set. */
	if (person->self != 0) {
		error = ol_json_set_integer(object, "self", 1);
		if (error != 0)
			return error;
	}
	if (person->host != 0) {
		error = ol_json_set_integer(object, "host", 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the person is added. */
	return 0;
}

/* Reads the zones, the whole object and the service's own part. */
static int
item_parts_read(
	struct mj_value *root,
	struct ce_item *item)
{
	struct mj_value *node;
	int error;

	/* The two texts, which may hold line ends. */
	error = ce_json_copy(root, "zones", CE_ITEM_ZONES_MAX, &item->zones);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "raw", CE_ITEM_RAW_MAX, &item->raw);
	if (error != 0)
		return error;

	/* The service's part is kept as an object of its own. */
	node = mj_get(root, "svc");
	if (node == NULL)
		return 0;
	if (node->type != MJ_OBJECT)
		return EINVAL;
	error = item_clone(node, &item->svc);
	if (error != 0)
		return error;

	/* Succeeded: the parts are read. */
	return 0;
}

/* Writes the zones, the whole object and the service's own part. */
static int
item_parts_write(
	struct mj_value *root,
	const struct ce_item *item,
	unsigned level)
{
	struct mj_value *copy;
	size_t length;
	int left_out;
	int error;

	/* Zones over their limit are left out. */
	length = 0;
	if (item->zones != NULL)
		length = strlen(item->zones);
	if (length <= CE_ITEM_ZONES_MAX) {
		error = ce_json_put(root, "zones", item->zones, CE_ITEM_ZONES_MAX, NULL);
		if (error != 0)
			return error;
	}

	/* The whole object goes when too large for itself or for the record. */
	left_out = item_raw_left_out(item, level);
	if (left_out == 0) {
		error = ce_json_put(root, "raw", item->raw, CE_ITEM_RAW_MAX, NULL);
		if (error != 0)
			return error;
	}

	/* The record holds a copy of the service's part. */
	if (item->svc == NULL)
		return 0;
	error = item_clone(item->svc, &copy);
	if (error != 0)
		return error;
	error = mj_attach(root, "svc", copy);
	if (error != 0) {
		mj_free(copy);
		return error;
	}

	/* Succeeded: the parts are written. */
	return 0;
}

/* Copies a tree by writing it and reading it back. */
static int
item_clone(
	const struct mj_value *from,
	struct mj_value **copy)
{
	char *text;
	size_t length;
	int error;

	*copy = NULL;
	text = NULL;
	length = 0;
	error = ol_json_write(from, &text, &length);
	if (error != 0)
		return error;

	/* Reads the text into a tree of its own. */
	error = ol_json_parse(text, length, copy);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Tells whether the whole object is not written at a level. */
static int
item_raw_left_out(
	const struct ce_item *item,
	unsigned level)
{
	size_t length;

	/* An item without one has nothing to leave out. */
	if (item->raw == NULL)
		return 0;

	/* It goes at the last level, or when it is too large by itself. */
	if (level >= ITEM_LEVEL_NO_RAW)
		return 1;
	length = strlen(item->raw);
	if (length > CE_ITEM_RAW_MAX)
		return 1;

	/* The whole object stays. */
	return 0;
}

/* Refuses a service's part that is no object or too large. */
static int
item_svc_check(
	const struct mj_value *svc)
{
	char *text;
	size_t length;
	int error;

	/* An item without one is fine. */
	if (svc == NULL)
		return 0;

	/* Only an object is read back. */
	if (svc->type != MJ_OBJECT)
		return EINVAL;

	/* Measures it as it is written. */
	text = NULL;
	length = 0;
	error = ol_json_write(svc, &text, &length);
	if (error != 0)
		return error;
	free(text);

	/* The daemon's own part has a limit of its own. */
	if (length > CE_ITEM_SVC_MAX)
		return EMSGSIZE;

	/* Succeeded: the part may stand in an item. */
	return 0;
}
