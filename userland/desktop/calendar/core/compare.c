/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compares waiting changes with what the service has (compare.h).
 *
 * A value is compared by what it means: the offset of a zone and not its
 * name, what a repetition rule says and not how it is written.  A service
 * gives back what was sent in its own words, and that must not be taken for
 * somebody else's change.
 */

#include "userland/desktop/calendar/core/compare.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "userland/desktop/libonline/json.h"

/* The fields of a change, in the order they are looked at and named. */
#define COMPARE_TITLE 0U
#define COMPARE_PLACE 1U
#define COMPARE_NOTES 2U
#define COMPARE_WHEN 3U
#define COMPARE_RULES 4U
#define COMPARE_ALARMS 5U
#define COMPARE_FIELDS 6U

/* What one field of a change is to the event of now. */
#define COMPARE_ABSENT 0U	/* the change leaves it alone */
#define COMPARE_THERE 1U	/* the new value is there already */
#define COMPARE_SEND 2U		/* the old value is still there */
#define COMPARE_OTHER 3U	/* a third value is there */

/* Room of a rewritten rule line, and how deep a copied value goes. */
#define COMPARE_RULE_ROOM 4096
#define COMPARE_DEPTH 8U

/* The names of the fields, the name of field n at n. */
static const char *const compare_fields[COMPARE_FIELDS] = {
	"title",
	"place",
	"notes",
	"when",
	"rules",
	"alarms"
};

/* The clock a rule is read against when no start is known. */
static const struct ce_time compare_clock = { 2000, 1, 1, 0, 0, 0 };

/* The alarms of one value: the calendar's own, or a list of minutes. */
struct compare_alarms {
	int standard;
	long long *minutes;
	size_t count;
};

static int compare_index(const char *field, unsigned *index);
static int compare_scalar(int type, const char *text, struct mj_value **value);
static int compare_times_value(const struct ce_event *event, struct mj_value **value);
static int compare_time_attach(struct mj_value *object, const char *key, const struct ce_when *when);
static int compare_lines_value(const char *const *rules, size_t rule_count, struct mj_value **value);
static int compare_is_rrule(const char *line);
static int compare_alarms_value(const struct ce_event *event, struct mj_value **value);
static int compare_words(const struct mj_value *a, const struct mj_value *b, int *same);
static const char *compare_trimmed(const char *text, size_t *length);
static int compare_notes(const struct mj_value *a, const struct mj_value *b, int *same);
static int compare_notes_plain(const struct mj_value *value, char **plain);
static int compare_when(struct mj_value *a, struct mj_value *b, int *same);
static int compare_when_read(struct mj_value *value, struct ce_when *start, struct ce_when *end);
static int compare_moment(const struct ce_when *a, const struct ce_when *b);
static int compare_rules(const struct mj_value *a, const struct ce_time *a_start, const struct mj_value *b, const struct ce_time *b_start, int *same);
static int compare_lines(const struct mj_value *value, const struct ce_time *start, char ***lines, size_t *count);
static void compare_lines_free(char **lines, size_t count);
static int compare_rule(const char *line, const struct ce_time *start, char **text);
static void compare_rule_fill(struct ce_rule *rule, const struct ce_time *start);
static void compare_rule_order(struct ce_rule *rule);
static int compare_line_order(const void *left, const void *right);
static int compare_day_order(const void *left, const void *right);
static int compare_month_day_order(const void *left, const void *right);
static int compare_alarms(const struct mj_value *a, const struct mj_value *b, int *same);
static int compare_alarms_read(const struct mj_value *value, struct compare_alarms *alarms);
static int compare_minute_order(const void *left, const void *right);
static int compare_start(struct mj_value *object, const struct ce_time *fallback, struct ce_time *start);
static int compare_state(const struct ce_item *now, const char *field, struct mj_value *set, const struct ce_time *set_start, struct mj_value *was, const struct ce_time *was_start, unsigned *state);
static int compare_names(const unsigned *states, struct mj_value **fields);
static int compare_left(struct mj_value *set, struct mj_value *was, const unsigned *states, struct mj_value **left);
static int compare_move(struct mj_value *object, const char *key, struct mj_value *from);
static int compare_copy(const struct mj_value *from, unsigned depth, struct mj_value **copy);

/*
 * Gives the value of one field of an event as a change carries it.
 */
int
ce_field_value(
	const struct ce_event *event,
	const char *const *rules,
	size_t rule_count,
	const char *field,
	struct mj_value **value)
{
	const char *text;
	unsigned index;
	int error;

	/* Empties the output and refuses missing arguments. */
	if (value == NULL)
		return EINVAL;
	*value = NULL;
	if (event == NULL || field == NULL || (rules == NULL && rule_count != 0))
		return EINVAL;
	error = compare_index(field, &index);
	if (error != 0)
		return error;

	/* A missing text is the empty text. */
	text = NULL;
	switch (index) {
	case COMPARE_TITLE:
		text = event->title;
		break;
	case COMPARE_PLACE:
		text = event->place;
		break;
	case COMPARE_NOTES:
		text = event->notes;
		break;
	default:
		break;
	}
	if (text == NULL)
		text = "";

	/* Each field has its own shape. */
	if (index == COMPARE_WHEN) {
		error = compare_times_value(event, value);
	} else if (index == COMPARE_RULES) {
		error = compare_lines_value(rules, rule_count, value);
	} else if (index == COMPARE_ALARMS) {
		error = compare_alarms_value(event, value);
	} else {
		error = compare_scalar(MJ_STRING, text, value);
	}
	if (error != 0)
		return error;

	/* Succeeded: the value is the caller's. */
	return 0;
}

/*
 * Tells whether two values of a field mean the same.
 */
int
ce_field_same(
	const char *field,
	struct mj_value *a,
	const struct ce_time *a_start,
	struct mj_value *b,
	const struct ce_time *b_start,
	int *same)
{
	unsigned index;
	int error;

	/* Empties the output and refuses missing arguments. */
	if (same == NULL)
		return EINVAL;
	*same = 0;
	if (field == NULL || a == NULL || b == NULL)
		return EINVAL;
	error = compare_index(field, &index);
	if (error != 0)
		return error;

	/* Each field has its own idea of the same. */
	if (index == COMPARE_NOTES) {
		error = compare_notes(a, b, same);
	} else if (index == COMPARE_WHEN) {
		error = compare_when(a, b, same);
	} else if (index == COMPARE_RULES) {
		error = compare_rules(a, a_start, b, b_start, same);
	} else if (index == COMPARE_ALARMS) {
		error = compare_alarms(a, b, same);
	} else {
		error = compare_words(a, b, same);
	}
	if (error != 0)
		return error;

	/* Succeeded: same says whether they are. */
	return 0;
}

/*
 * Compares a waiting change with the event as the service has it now.
 *
 * One field that clashes keeps the whole change back, and the times and the
 * repetition of a change that holds both clash together.
 */
int
ce_compare(
	const struct ce_item *now,
	struct mj_value *patch,
	unsigned *answer,
	struct mj_value **left,
	struct mj_value **fields)
{
	struct mj_value *set;
	struct mj_value *was;
	struct mj_value *child;
	struct mj_value *wanted;
	struct mj_value *old;
	struct ce_time now_start;
	struct ce_time set_start;
	struct ce_time was_start;
	unsigned states[COMPARE_FIELDS];
	unsigned index;
	unsigned at;
	int clash;
	int send;
	int error;

	/* Empties the outputs and refuses missing arguments. */
	if (answer != NULL)
		*answer = CE_DONE;
	if (left != NULL)
		*left = NULL;
	if (fields != NULL)
		*fields = NULL;
	if (now == NULL || now->event == NULL || patch == NULL || answer == NULL || left == NULL || fields == NULL)
		return EINVAL;

	/* A change is an object of new values, with the old ones beside them. */
	set = mj_get(patch, "set");
	if (set == NULL || set->type != MJ_OBJECT)
		return EINVAL;
	was = mj_get(patch, "was");
	if (was != NULL && was->type != MJ_OBJECT)
		return EINVAL;
	for (child = set->child; child != NULL; child = child->next) {
		error = compare_index(child->key, &index);
		if (error != 0)
			return error;
	}

	/* Each side's repetition is read against the start of its own times. */
	now_start = now->event->start.clock;
	error = compare_start(set, &now_start, &set_start);
	if (error != 0)
		return error;
	error = compare_start(was, &now_start, &was_start);
	if (error != 0)
		return error;

	/* Looks at each field the change holds. */
	for (at = 0; at < COMPARE_FIELDS; at++) {
		states[at] = COMPARE_ABSENT;
		wanted = mj_get(set, compare_fields[at]);
		if (wanted == NULL)
			continue;
		old = mj_get(was, compare_fields[at]);
		error = compare_state(now, compare_fields[at], wanted, &set_start, old, &was_start, &states[at]);
		if (error != 0)
			return error;
	}

	/* The times and the repetition go together or not at all. */
	if (states[COMPARE_WHEN] != COMPARE_ABSENT && states[COMPARE_RULES] != COMPARE_ABSENT &&
	    (states[COMPARE_WHEN] == COMPARE_OTHER || states[COMPARE_RULES] == COMPARE_OTHER)) {
		states[COMPARE_WHEN] = COMPARE_OTHER;
		states[COMPARE_RULES] = COMPARE_OTHER;
	}

	/* Counts what clashes and what is still to send. */
	clash = 0;
	send = 0;
	for (at = 0; at < COMPARE_FIELDS; at++) {
		if (states[at] == COMPARE_OTHER)
			clash = 1;
		if (states[at] == COMPARE_SEND)
			send = 1;
	}

	/* Gives the answer with the list that belongs to it. */
	if (clash != 0) {
		error = compare_names(states, fields);
		if (error != 0)
			return error;
		*answer = CE_CLASH;
	} else if (send != 0) {
		error = compare_left(set, was, states, left);
		if (error != 0)
			return error;
		*answer = CE_FREE;
	}

	/* Succeeded: the change is answered. */
	return 0;
}

/* Gives the place of a field's name; EINVAL: no such field. */
static int
compare_index(
	const char *field,
	unsigned *index)
{
	unsigned at;
	int order;

	for (at = 0; at < COMPARE_FIELDS; at++) {
		order = strcmp(field, compare_fields[at]);
		if (order == 0) {
			*index = at;
			return 0;
		}
	}

	return EINVAL;
}

/* Makes a string or a number of a text. */
static int
compare_scalar(
	int type,
	const char *text,
	struct mj_value **value)
{
	struct mj_value *made;

	made = mj_new(type);
	if (made == NULL)
		return ENOMEM;
	made->text = strdup(text);
	if (made->text == NULL) {
		mj_free(made);
		return ENOMEM;
	}

	/* Succeeded: the value is the caller's. */
	*value = made;
	return 0;
}

/* Makes {"start","end"} of an event's times. */
static int
compare_times_value(
	const struct ce_event *event,
	struct mj_value **value)
{
	struct mj_value *object;
	int error;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = compare_time_attach(object, "start", &event->start);
	if (error == 0)
		error = compare_time_attach(object, "end", &event->end);
	if (error != 0) {
		mj_free(object);
		return error;
	}

	/* Succeeded: the value is the caller's. */
	*value = object;
	return 0;
}

/* Adds one time to an object. */
static int
compare_time_attach(
	struct mj_value *object,
	const char *key,
	const struct ce_when *when)
{
	struct mj_value *time;
	int error;

	error = ce_when_to_json(when, &time);
	if (error != 0)
		return error;
	error = mj_attach(object, key, time);
	if (error != 0) {
		mj_free(time);
		return error;
	}

	/* Succeeded: the object owns the time. */
	return 0;
}

/* Makes the array of the RRULE lines of a repetition. */
static int
compare_lines_value(
	const char *const *rules,
	size_t rule_count,
	struct mj_value **value)
{
	struct mj_value *array;
	struct mj_value *line;
	size_t at;
	int rule;
	int error;

	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	for (at = 0; at < rule_count; at++) {
		/* Added and removed days stay with the series, not with its rule. */
		rule = compare_is_rrule(rules[at]);
		if (rule == 0)
			continue;
		error = compare_scalar(MJ_STRING, rules[at], &line);
		if (error != 0) {
			mj_free(array);
			return error;
		}
		mj_append(array, line);
	}

	/* Succeeded: the value is the caller's. */
	*value = array;
	return 0;
}

/* Tells whether a line of a repetition is an RRULE, whatever its letters. */
static int
compare_is_rrule(
	const char *line)
{
	int order;

	order = strncasecmp(line, "RRULE", 5);
	if (order != 0)
		return 0;

	/* The name ends at the value or at a parameter. */
	return line[5] == ':' || line[5] == ';';
}

/* Makes the alarms of an event: "default" for the calendar's, or a list. */
static int
compare_alarms_value(
	const struct ce_event *event,
	struct mj_value **value)
{
	struct mj_value *array;
	struct mj_value *minute;
	char digits[16];
	unsigned at;
	int error;

	/* The calendar's own alarms are a word. */
	if ((event->marks & CE_ALARM_DEFAULT) != 0U) {
		error = compare_scalar(MJ_STRING, "default", value);
		if (error != 0)
			return error;
		return 0;
	}

	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	for (at = 0; at < event->alarm_count; at++) {
		snprintf(digits, sizeof(digits), "%d", event->alarms[at]);
		error = compare_scalar(MJ_NUMBER, digits, &minute);
		if (error != 0) {
			mj_free(array);
			return error;
		}
		mj_append(array, minute);
	}

	/* Succeeded: the value is the caller's. */
	*value = array;
	return 0;
}

/* Compares two titles or places, without the blanks around them. */
static int
compare_words(
	const struct mj_value *a,
	const struct mj_value *b,
	int *same)
{
	const char *first;
	const char *second;
	size_t first_length;
	size_t second_length;
	int order;

	if (a->type != MJ_STRING || a->text == NULL || b->type != MJ_STRING || b->text == NULL)
		return EINVAL;

	first = compare_trimmed(a->text, &first_length);
	second = compare_trimmed(b->text, &second_length);
	*same = 0;
	if (first_length == second_length) {
		order = memcmp(first, second, first_length);
		*same = order == 0;
	}

	/* Succeeded: same says whether they are. */
	return 0;
}

/* Gives where a text starts and how long it is without blanks around it. */
static const char *
compare_trimmed(
	const char *text,
	size_t *length)
{
	size_t end;

	while (*text == ' ' || *text == '\t')
		text++;
	end = strlen(text);
	while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\t'))
		end--;
	*length = end;

	/* Succeeded: the middle of the text. */
	return text;
}

/* Compares two notes, without what editors add at the ends of lines. */
static int
compare_notes(
	const struct mj_value *a,
	const struct mj_value *b,
	int *same)
{
	char *first;
	char *second;
	int order;
	int error;

	error = compare_notes_plain(a, &first);
	if (error != 0)
		return error;
	error = compare_notes_plain(b, &second);
	if (error != 0) {
		free(first);
		return error;
	}
	order = strcmp(first, second);
	*same = order == 0;
	free(first);
	free(second);

	/* Succeeded: same says whether they are. */
	return 0;
}

/*
 * Gives notes with LF line ends, no blanks at the ends of lines and no empty
 * lines at the end.
 */
static int
compare_notes_plain(
	const struct mj_value *value,
	char **plain)
{
	const char *at;
	const char *end;
	char *out;
	size_t used;
	size_t length;

	if (value->type != MJ_STRING || value->text == NULL)
		return EINVAL;

	/* A line never grows, and one LF more may be added at the end. */
	out = malloc(strlen(value->text) + 2);
	if (out == NULL)
		return ENOMEM;

	/* Copies the lines one by one without their ends. */
	used = 0;
	at = value->text;
	while (*at != '\0') {
		end = strchr(at, '\n');
		if (end == NULL) {
			end = at + strlen(at);
			length = (size_t)(end - at);
		} else {
			length = (size_t)(end - at);
			if (length > 0 && at[length - 1] == '\r')
				length--;
			end++;
		}
		while (length > 0 && (at[length - 1] == ' ' || at[length - 1] == '\t'))
			length--;
		memcpy(out + used, at, length);
		used += length;
		out[used] = '\n';
		used++;
		at = end;
	}

	/* Empty lines at the end say nothing. */
	while (used > 0 && out[used - 1] == '\n')
		used--;
	out[used] = '\0';

	/* Succeeded: the plain text is the caller's. */
	*plain = out;
	return 0;
}

/* Compares two {"start","end"}. */
static int
compare_when(
	struct mj_value *a,
	struct mj_value *b,
	int *same)
{
	struct ce_when a_start;
	struct ce_when a_end;
	struct ce_when b_start;
	struct ce_when b_end;
	int starts;
	int ends;
	int error;

	error = compare_when_read(a, &a_start, &a_end);
	if (error != 0)
		return error;
	error = compare_when_read(b, &b_start, &b_end);
	if (error != 0)
		return error;
	starts = compare_moment(&a_start, &b_start);
	ends = compare_moment(&a_end, &b_end);
	*same = starts != 0 && ends != 0;

	/* Succeeded: same says whether they are. */
	return 0;
}

/* Reads the two times of a value. */
static int
compare_when_read(
	struct mj_value *value,
	struct ce_when *start,
	struct ce_when *end)
{
	struct mj_value *node;
	int error;

	node = mj_get(value, "start");
	error = ce_when_from_json(node, start);
	if (error != 0)
		return error;
	node = mj_get(value, "end");
	error = ce_when_from_json(node, end);
	if (error != 0)
		return error;

	/* Succeeded: both times are read. */
	return 0;
}

/*
 * Tells whether two times are the same.  Zones known here are the same when
 * their offsets at the moment are, whatever their names.
 */
static int
compare_moment(
	const struct ce_when *a,
	const struct ce_when *b)
{
	struct ce_time clock;
	int a_named;
	int b_named;
	int a_east;
	int b_east;
	int order;

	if (a->all_day != b->all_day)
		return 0;
	if (a->all_day != 0)
		return a->clock.year == b->clock.year && a->clock.month == b->clock.month && a->clock.day == b->clock.day;

	/* A time on the reader's own clock is only its clock. */
	a_named = a->zone_name[0] != '\0';
	b_named = b->zone_name[0] != '\0';
	if (a_named != b_named)
		return 0;
	if (a_named == 0) {
		return a->clock.year == b->clock.year && a->clock.month == b->clock.month && a->clock.day == b->clock.day &&
		       a->clock.hour == b->clock.hour && a->clock.minute == b->clock.minute && a->clock.second == b->clock.second;
	}

	/* The moment, and the offset the zone has then. */
	if (a->zone != NULL && b->zone != NULL) {
		if (a->instant != b->instant)
			return 0;
		ce_zone_clock(a->zone, a->instant, &clock, &a_east);
		ce_zone_clock(b->zone, b->instant, &clock, &b_east);
		return a_east == b_east;
	}

	/* A zone nobody knows leaves the told moment and the name. */
	if (a->instant == CE_NO_INSTANT || a->instant != b->instant)
		return 0;
	order = strcmp(a->zone_name, b->zone_name);

	/* Succeeded: the same when the names are. */
	return order == 0;
}

/* Compares two arrays of lines of a repetition, in any order. */
static int
compare_rules(
	const struct mj_value *a,
	const struct ce_time *a_start,
	const struct mj_value *b,
	const struct ce_time *b_start,
	int *same)
{
	char **first;
	char **second;
	size_t first_count;
	size_t second_count;
	size_t at;
	int order;
	int error;

	error = compare_lines(a, a_start, &first, &first_count);
	if (error != 0)
		return error;
	error = compare_lines(b, b_start, &second, &second_count);
	if (error != 0) {
		compare_lines_free(first, first_count);
		return error;
	}

	/* Both are in order, so equal sets are equal line by line. */
	*same = first_count == second_count;
	for (at = 0; *same != 0 && at < first_count; at++) {
		order = strcmp(first[at], second[at]);
		*same = order == 0;
	}
	compare_lines_free(first, first_count);
	compare_lines_free(second, second_count);

	/* Succeeded: same says whether they are. */
	return 0;
}

/* Gives the lines of a value as they are compared, in order. */
static int
compare_lines(
	const struct mj_value *value,
	const struct ce_time *start,
	char ***lines,
	size_t *count)
{
	const struct mj_value *child;
	char **made;
	size_t total;
	size_t used;
	int error;

	/* Only an array of strings is a repetition. */
	if (value->type != MJ_ARRAY)
		return EINVAL;
	total = 0;
	for (child = value->child; child != NULL; child = child->next) {
		if (child->type != MJ_STRING || child->text == NULL)
			return EINVAL;
		total++;
	}

	made = NULL;
	if (total != 0) {
		made = calloc(total, sizeof(*made));
		if (made == NULL)
			return ENOMEM;
	}
	used = 0;
	for (child = value->child; child != NULL; child = child->next) {
		error = compare_rule(child->text, start, &made[used]);
		if (error != 0) {
			compare_lines_free(made, used);
			return error;
		}
		used++;
	}
	if (used != 0)
		qsort(made, used, sizeof(*made), compare_line_order);

	/* Succeeded: the lines are the caller's. */
	*lines = made;
	*count = used;
	return 0;
}

/* Releases compared lines. */
static void
compare_lines_free(
	char **lines,
	size_t count)
{
	size_t at;

	for (at = 0; at < count; at++)
		free(lines[at]);
	free(lines);
}

/*
 * Gives a line as it is compared.  A rule that is understood is written the
 * one way, with what it leaves to the start filled in when the start is
 * known; any other line is compared as it is.
 */
static int
compare_rule(
	const char *line,
	const struct ce_time *start,
	char **text)
{
	char written[COMPARE_RULE_ROOM];
	struct ce_rule rule;
	const struct ce_time *against;
	const char *value;
	int named;
	int error;

	/* Finds the rule's value after the name and its parameters. */
	value = NULL;
	named = compare_is_rrule(line);
	if (named != 0)
		value = strchr(line, ':');

	/* Writes an understood rule again. */
	if (value != NULL) {
		against = start;
		if (against == NULL)
			against = &compare_clock;
		error = ce_rule_read(value + 1, against, 0, &rule);
		if (error == 0 && rule.strange == 0U) {
			if (start != NULL)
				compare_rule_fill(&rule, start);
			compare_rule_order(&rule);
			memcpy(written, "RRULE:", 6);
			error = ce_rule_write(&rule, written + 6, sizeof(written) - 6);
			if (error == 0)
				line = written;
		}
	}

	*text = strdup(line);
	if (*text == NULL)
		return ENOMEM;

	/* Succeeded: the line is the caller's. */
	return 0;
}

/* Adds what a rule takes from its start when it does not say. */
static void
compare_rule_fill(
	struct ce_rule *rule,
	const struct ce_time *start)
{
	int64_t days;

	if (rule->freq == CE_FREQ_WEEKLY && rule->day_count == 0U) {
		/* 1970-01-01 was a Thursday, the fourth day after Sunday. */
		days = ce_days(start->year, start->month, start->day);
		rule->days[0].nth = 0;
		rule->days[0].weekday = (int)((days % 7 + 11) % 7);
		rule->day_count = 1;
	} else if (rule->freq == CE_FREQ_MONTHLY && rule->day_count == 0U && rule->month_day_count == 0U) {
		rule->month_days[0] = (int8_t)start->day;
		rule->month_day_count = 1;
	} else if (rule->freq == CE_FREQ_YEARLY && rule->day_count == 0U && rule->month_day_count == 0U &&
		   rule->year_day_count == 0U && rule->week_count == 0U) {
		rule->month_days[0] = (int8_t)start->day;
		rule->month_day_count = 1;
		if (rule->months == 0U)
			rule->months = 1U << start->month;
	}
}

/* Puts the weekdays and month days of a rule in one order. */
static void
compare_rule_order(
	struct ce_rule *rule)
{
	if (rule->day_count != 0U)
		qsort(rule->days, rule->day_count, sizeof(rule->days[0]), compare_day_order);
	if (rule->month_day_count != 0U)
		qsort(rule->month_days, rule->month_day_count, sizeof(rule->month_days[0]), compare_month_day_order);
}

/* Orders lines by their bytes. */
static int
compare_line_order(
	const void *left,
	const void *right)
{
	char *const *first;
	char *const *second;

	first = left;
	second = right;
	return strcmp(*first, *second);
}

/* Orders weekdays by their place, then by the day. */
static int
compare_day_order(
	const void *left,
	const void *right)
{
	const struct ce_by_day *first;
	const struct ce_by_day *second;

	first = left;
	second = right;
	if (first->nth != second->nth)
		return first->nth - second->nth;
	return first->weekday - second->weekday;
}

/* Orders days of the month by number. */
static int
compare_month_day_order(
	const void *left,
	const void *right)
{
	const int8_t *first;
	const int8_t *second;

	first = left;
	second = right;
	return *first - *second;
}

/* Compares two alarms values, as sets of minutes. */
static int
compare_alarms(
	const struct mj_value *a,
	const struct mj_value *b,
	int *same)
{
	struct compare_alarms first;
	struct compare_alarms second;
	size_t at;
	int error;

	error = compare_alarms_read(a, &first);
	if (error != 0)
		return error;
	error = compare_alarms_read(b, &second);
	if (error != 0) {
		free(first.minutes);
		return error;
	}

	*same = first.standard == second.standard && first.count == second.count;
	for (at = 0; *same != 0 && at < first.count; at++)
		*same = first.minutes[at] == second.minutes[at];
	free(first.minutes);
	free(second.minutes);

	/* Succeeded: same says whether they are. */
	return 0;
}

/* Reads "default" or a list of minutes, sorted and without repeats. */
static int
compare_alarms_read(
	const struct mj_value *value,
	struct compare_alarms *alarms)
{
	const struct mj_value *child;
	char *end;
	size_t total;
	size_t at;
	size_t kept;
	int order;

	alarms->standard = 0;
	alarms->minutes = NULL;
	alarms->count = 0;

	/* The calendar's own alarms are the word "default". */
	if (value->type == MJ_STRING && value->text != NULL) {
		order = strcmp(value->text, "default");
		if (order != 0)
			return EINVAL;
		alarms->standard = 1;
		return 0;
	}

	/* Otherwise an array of whole numbers. */
	if (value->type != MJ_ARRAY)
		return EINVAL;
	total = 0;
	for (child = value->child; child != NULL; child = child->next) {
		if (child->type != MJ_NUMBER || child->text == NULL)
			return EINVAL;
		total++;
	}
	if (total == 0)
		return 0;
	alarms->minutes = malloc(total * sizeof(*alarms->minutes));
	if (alarms->minutes == NULL)
		return ENOMEM;
	at = 0;
	for (child = value->child; child != NULL; child = child->next) {
		errno = 0;
		alarms->minutes[at] = strtoll(child->text, &end, 10);
		if (*end != '\0' || errno != 0) {
			free(alarms->minutes);
			alarms->minutes = NULL;
			return EINVAL;
		}
		at++;
	}

	/* A minute told twice is one alarm. */
	qsort(alarms->minutes, total, sizeof(*alarms->minutes), compare_minute_order);
	kept = 1;
	for (at = 1; at < total; at++) {
		if (alarms->minutes[at] == alarms->minutes[kept - 1])
			continue;
		alarms->minutes[kept] = alarms->minutes[at];
		kept++;
	}
	alarms->count = kept;

	/* Succeeded: the alarms are read. */
	return 0;
}

/* Orders minutes. */
static int
compare_minute_order(
	const void *left,
	const void *right)
{
	const long long *first;
	const long long *second;

	first = left;
	second = right;
	if (*first < *second)
		return -1;
	if (*first > *second)
		return 1;
	return 0;
}

/* Gives the start clock of a side: its own "when", or the fallback. */
static int
compare_start(
	struct mj_value *object,
	const struct ce_time *fallback,
	struct ce_time *start)
{
	struct mj_value *value;
	struct mj_value *node;
	struct ce_when when;
	int error;

	*start = *fallback;
	value = mj_get(object, "when");
	if (value == NULL)
		return 0;
	node = mj_get(value, "start");
	error = ce_when_from_json(node, &when);
	if (error != 0)
		return error;

	/* Succeeded: the side starts at its own time. */
	*start = when.clock;
	return 0;
}

/* Tells what one changed field is to the event of now. */
static int
compare_state(
	const struct ce_item *now,
	const char *field,
	struct mj_value *set,
	const struct ce_time *set_start,
	struct mj_value *was,
	const struct ce_time *was_start,
	unsigned *state)
{
	struct mj_value *current;
	const struct ce_time *now_start;
	int same;
	int error;

	error = ce_field_value(now->event, (const char *const *)now->rules, now->rule_count, field, &current);
	if (error != 0)
		return error;
	now_start = &now->event->start.clock;

	/* The new value first: a change that got through is not a clash. */
	error = ce_field_same(field, current, now_start, set, set_start, &same);
	if (error == 0 && same != 0) {
		*state = COMPARE_THERE;
	} else if (error == 0) {
		*state = COMPARE_OTHER;
		if (was != NULL) {
			error = ce_field_same(field, current, now_start, was, was_start, &same);
			if (error == 0 && same != 0)
				*state = COMPARE_SEND;
		}
	}
	mj_free(current);
	if (error != 0)
		return error;

	/* Succeeded: the field is told. */
	return 0;
}

/* Makes the array of the names of the fields that clash. */
static int
compare_names(
	const unsigned *states,
	struct mj_value **fields)
{
	struct mj_value *array;
	struct mj_value *name;
	unsigned at;
	int error;

	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	for (at = 0; at < COMPARE_FIELDS; at++) {
		if (states[at] != COMPARE_OTHER)
			continue;
		error = compare_scalar(MJ_STRING, compare_fields[at], &name);
		if (error != 0) {
			mj_free(array);
			return error;
		}
		mj_append(array, name);
	}

	/* Succeeded: the list is the caller's. */
	*fields = array;
	return 0;
}

/* Makes {"set","was"} of the fields still to send. */
static int
compare_left(
	struct mj_value *set,
	struct mj_value *was,
	const unsigned *states,
	struct mj_value **left)
{
	struct mj_value *root;
	struct mj_value *new_set;
	struct mj_value *new_was;
	struct mj_value *from;
	unsigned at;
	int error;

	/* The two objects hang on the root at once, so one release is enough. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	new_set = mj_new(MJ_OBJECT);
	if (new_set == NULL) {
		mj_free(root);
		return ENOMEM;
	}
	error = mj_attach(root, "set", new_set);
	if (error != 0) {
		mj_free(new_set);
		mj_free(root);
		return error;
	}
	new_was = mj_new(MJ_OBJECT);
	if (new_was == NULL) {
		mj_free(root);
		return ENOMEM;
	}
	error = mj_attach(root, "was", new_was);
	if (error != 0) {
		mj_free(new_was);
		mj_free(root);
		return error;
	}

	/* A field to send has both values: it was compared with the old one. */
	for (at = 0; at < COMPARE_FIELDS && error == 0; at++) {
		if (states[at] != COMPARE_SEND)
			continue;
		from = mj_get(set, compare_fields[at]);
		error = compare_move(new_set, compare_fields[at], from);
		if (error == 0) {
			from = mj_get(was, compare_fields[at]);
			error = compare_move(new_was, compare_fields[at], from);
		}
	}
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: what is left is the caller's. */
	*left = root;
	return 0;
}

/* Puts a copy of a value into an object under a name. */
static int
compare_move(
	struct mj_value *object,
	const char *key,
	struct mj_value *from)
{
	struct mj_value *copy;
	int error;

	error = compare_copy(from, 0U, &copy);
	if (error != 0)
		return error;
	error = mj_attach(object, key, copy);
	if (error != 0) {
		mj_free(copy);
		return error;
	}

	/* Succeeded: the object owns the copy. */
	return 0;
}

/* Copies a value with all it holds. */
static int
compare_copy(
	const struct mj_value *from,
	unsigned depth,
	struct mj_value **copy)
{
	const struct mj_value *child;
	struct mj_value *made;
	struct mj_value *part;
	int error;

	if (depth > COMPARE_DEPTH)
		return EINVAL;

	made = mj_new(from->type);
	if (made == NULL)
		return ENOMEM;
	if (from->text != NULL) {
		made->text = strdup(from->text);
		if (made->text == NULL) {
			mj_free(made);
			return ENOMEM;
		}
	}

	/* The children keep their names and their order. */
	for (child = from->child; child != NULL; child = child->next) {
		error = compare_copy(child, depth + 1U, &part);
		if (error != 0) {
			mj_free(made);
			return error;
		}
		if (child->key != NULL) {
			part->key = strdup(child->key);
			if (part->key == NULL) {
				mj_free(part);
				mj_free(made);
				return ENOMEM;
			}
		}
		mj_append(made, part);
	}

	/* Succeeded: the copy is the caller's. */
	*copy = made;
	return 0;
}
