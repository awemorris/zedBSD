/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph's recurrence and RRULE lines (graph-rule.h).
 *
 * Graph names six patterns (daily, weekly, absolute and relative monthly and
 * yearly) and three ranges (no end, a number of turns, an end date in a zone).
 * A recurrence is read into a rule of Calendar's core and written as one line
 * by the core; a rule that none of the six patterns says is refused.  A month
 * too short for a day is left to the service, which spreads the turns itself.
 */

#include "userland/desktop/calendarsync/graph-rule.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The head of a repetition line in a record. */
#define RULE_HEAD		"RRULE:"
#define RULE_HEAD_LENGTH	6U

/* The largest interval and the most turns a recurrence may name. */
#define RULE_INTERVAL_MAX	999
#define RULE_COUNT_MAX		9999

/* The patterns, in the order of rule_patterns. */
#define PATTERN_DAILY			0
#define PATTERN_WEEKLY			1
#define PATTERN_ABSOLUTE_MONTHLY	2
#define PATTERN_RELATIVE_MONTHLY	3
#define PATTERN_ABSOLUTE_YEARLY		4
#define PATTERN_RELATIVE_YEARLY		5
#define PATTERN_COUNT			6

/* The ranges, in the order of rule_ranges. */
#define RANGE_NO_END		0
#define RANGE_NUMBERED		1
#define RANGE_END_DATE		2
#define RANGE_COUNT		3

/* The indexes of a relative pattern, in the order of rule_indexes. */
#define INDEX_COUNT		5

/* What a rule needs of a pattern to be written. */
struct rule_shape {
	int pattern;
	int month;
	int month_day;
	unsigned weekdays;
	int place;
};

/* The service's names of the patterns. */
static const char *const rule_patterns[PATTERN_COUNT] = {
	"daily", "weekly", "absoluteMonthly", "relativeMonthly", "absoluteYearly", "relativeYearly"
};

/* The service's names of the ranges. */
static const char *const rule_ranges[RANGE_COUNT] = {
	"noEnd", "numbered", "endDate"
};

/* The service's names of the weekdays, Sunday first as in struct ce_by_day. */
static const char *const rule_weekdays[7] = {
	"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"
};

/* The service's names of the places in a month, and the places they stand for. */
static const char *const rule_indexes[INDEX_COUNT] = {
	"first", "second", "third", "fourth", "last"
};

/* The places of rule_indexes as BYDAY and BYSETPOS count them. */
static const int rule_places[INDEX_COUNT] = { 1, 2, 3, 4, -1 };

static int rule_find(const char *const *names, int count, const char *word);
static int rule_number(struct mj_value *object, const char *key, int64_t low, int64_t high, int *number);
static int rule_word(struct mj_value *object, const char *key, const char **word);
static int rule_pattern_read(struct mj_value *pattern, struct ce_rule *rule);
static int rule_weekdays_read(struct mj_value *pattern, unsigned *weekdays);
static int rule_relative_read(struct mj_value *pattern, struct ce_rule *rule);
static void rule_weekdays_put(struct ce_rule *rule, unsigned weekdays);
static int rule_range_read(struct mj_value *range, const struct ce_zone *zone, int all_day, struct ce_rule *rule);
static int rule_end_read(struct mj_value *range, const struct ce_zone *zone, int all_day, struct ce_rule *rule);
static int rule_date_read(const char *text, struct ce_time *date);
static int rule_shape_of(const struct ce_rule *rule, const struct ce_time *start, struct rule_shape *shape);
static int rule_shape_weekly(const struct ce_rule *rule, const struct ce_time *start, struct rule_shape *shape);
static int rule_shape_monthly(const struct ce_rule *rule, const struct ce_time *start, struct rule_shape *shape);
static int rule_shape_yearly(const struct ce_rule *rule, const struct ce_time *start, struct rule_shape *shape);
static int rule_shape_relative(const struct ce_rule *rule, struct rule_shape *shape);
static int rule_pattern_write(const struct ce_rule *rule, const struct rule_shape *shape, struct mj_value *pattern);
static int rule_weekdays_write(unsigned weekdays, struct mj_value *pattern);
static int rule_range_write(const struct ce_rule *rule, const struct ce_time *start, int all_day, const struct ce_zone *zone, const char *zone_name, struct mj_value *range);
static void rule_last_day(const struct ce_rule *rule, const struct ce_time *start, int all_day, const struct ce_zone *zone, struct ce_time *day);
static int rule_date_write(struct mj_value *object, const char *key, const struct ce_time *date);

/*
 * Reads a recurrence of the service into one RRULE line.
 *
 * zone is the event's and serves an end date whose range names none; NULL is
 * taken as UTC.  ENOTSUP says that no line says the recurrence; EMSGSIZE that
 * the line does not fit in room.
 */
int
cg_rule_read(
	struct mj_value *recurrence,
	const struct ce_zone *zone,
	int all_day,
	char *line,
	size_t room)
{
	struct ce_rule rule;
	struct ce_rule written;
	struct ce_time epoch;
	struct mj_value *pattern;
	struct mj_value *range;
	int error;

	/* Refuses nowhere to write. */
	if (line == NULL)
		return EINVAL;

	/* Starts from the values a rule has when nothing is written. */
	memset(&rule, 0, sizeof(rule));
	rule.interval = 1U;
	rule.week_start = 1;

	/* Reads the pattern into the rule. */
	pattern = ol_json_object(recurrence, "pattern");
	error = rule_pattern_read(pattern, &rule);
	if (error != 0)
		return error;

	/* Reads the end into the rule. */
	range = ol_json_object(recurrence, "range");
	error = rule_range_read(range, zone, all_day, &rule);
	if (error != 0)
		return error;

	/* Refuses a room that cannot hold the head and an end. */
	if (room <= RULE_HEAD_LENGTH)
		return EMSGSIZE;

	/* Writes the head, then the value the core writes. */
	memcpy(line, RULE_HEAD, RULE_HEAD_LENGTH);
	error = ce_rule_write(&rule, line + RULE_HEAD_LENGTH, room - RULE_HEAD_LENGTH);
	if (error == EMSGSIZE)
		return EMSGSIZE;
	if (error != 0)
		return ENOTSUP;

	/* A line the core does not read back whole says nothing. */
	memset(&epoch, 0, sizeof(epoch));
	epoch.year = 1970;
	epoch.month = 1;
	epoch.day = 1;
	error = ce_rule_read(line + RULE_HEAD_LENGTH, &epoch, all_day, &written);
	if (error != 0)
		return ENOTSUP;
	if (written.strange != 0U)
		return ENOTSUP;

	/* Succeeded: the line says the recurrence. */
	return 0;
}

/*
 * Writes a rule as a recurrence of the service.
 *
 * ENOTSUP says that none of the six patterns says the rule.  The caller frees
 * *recurrence with mj_free.
 */
int
cg_rule_write(
	const struct ce_rule *rule,
	const struct ce_time *start,
	int all_day,
	const struct ce_zone *zone,
	const char *zone_name,
	struct mj_value **recurrence)
{
	struct rule_shape shape;
	struct mj_value *object;
	struct mj_value *pattern;
	struct mj_value *range;
	int valid;
	int error;

	/* Refuses missing arguments and a start that is no date. */
	if (recurrence == NULL)
		return EINVAL;
	*recurrence = NULL;
	if (rule == NULL || start == NULL)
		return EINVAL;
	valid = ce_time_valid(start);
	if (valid == 0)
		return EINVAL;

	/* Finds the pattern that says the rule. */
	error = rule_shape_of(rule, start, &shape);
	if (error != 0)
		return error;

	/* Builds the recurrence; every part belongs to the object once attached. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	pattern = mj_new(MJ_OBJECT);
	if (pattern == NULL) {
		mj_free(object);
		return ENOMEM;
	}
	error = mj_attach(object, "pattern", pattern);
	if (error != 0) {
		mj_free(pattern);
		mj_free(object);
		return error;
	}
	range = mj_new(MJ_OBJECT);
	if (range == NULL) {
		mj_free(object);
		return ENOMEM;
	}
	error = mj_attach(object, "range", range);
	if (error != 0) {
		mj_free(range);
		mj_free(object);
		return error;
	}

	/* Fills the pattern. */
	error = rule_pattern_write(rule, &shape, pattern);
	if (error != 0) {
		mj_free(object);
		return error;
	}

	/* Fills the end. */
	error = rule_range_write(rule, start, all_day, zone, zone_name, range);
	if (error != 0) {
		mj_free(object);
		return error;
	}

	/* Succeeded: the caller owns the recurrence. */
	*recurrence = object;
	return 0;
}

/* Gives the index of a word among names, or -1. */
static int
rule_find(
	const char *const *names,
	int count,
	const char *word)
{
	int index;
	int same;

	/* Compares the word with each name. */
	for (index = 0; index < count; index++) {
		same = strcmp(names[index], word);
		if (same == 0)
			return index;
	}

	/* The word is none of the names. */
	return -1;
}

/* Reads a whole number that is a JSON number from low to high; ENOTSUP otherwise. */
static int
rule_number(
	struct mj_value *object,
	const char *key,
	int64_t low,
	int64_t high,
	int *number)
{
	struct mj_value *member;
	int64_t value;
	int error;

	/* Only a JSON number is taken; a string of digits is not. */
	member = mj_get(object, key);
	if (member == NULL || member->type != MJ_NUMBER)
		return ENOTSUP;
	error = ol_json_integer(object, key, &value);
	if (error != 0)
		return ENOTSUP;
	if (value < low || value > high)
		return ENOTSUP;

	/* Succeeded: the number is in its range. */
	*number = (int)value;
	return 0;
}

/* Reads a string member that may be absent or null; ENOTSUP for any other type. */
static int
rule_word(
	struct mj_value *object,
	const char *key,
	const char **word)
{
	struct mj_value *member;
	int differs;

	/* Looks at what the member is. */
	*word = NULL;
	member = mj_get(object, key);
	if (member == NULL)
		return 0;
	if (member->type == MJ_STRING) {
		*word = member->text;
		return 0;
	}

	/* A null says nothing, the same as an absent member. */
	if (member->type != MJ_LITERAL)
		return ENOTSUP;
	differs = strcmp(member->text, "null");
	if (differs != 0)
		return ENOTSUP;

	/* Succeeded: there is no word. */
	return 0;
}

/* Reads the pattern: how often, and on which days. */
static int
rule_pattern_read(
	struct mj_value *pattern,
	struct ce_rule *rule)
{
	const char *type;
	const char *first;
	unsigned weekdays;
	int which;
	int interval;
	int month;
	int month_day;
	int week_start;
	int error;

	/* A recurrence without a pattern or its type cannot be told. */
	if (pattern == NULL)
		return ENOTSUP;
	type = ol_json_text(pattern, "type");
	if (type == NULL)
		return ENOTSUP;
	which = rule_find(rule_patterns, PATTERN_COUNT, type);
	if (which < 0)
		return ENOTSUP;

	/* Every pattern says every how many periods it comes. */
	error = rule_number(pattern, "interval", 1, RULE_INTERVAL_MAX, &interval);
	if (error != 0)
		return error;
	rule->interval = (unsigned)interval;

	/* Reads what the kind of pattern adds. */
	switch (which) {
	case PATTERN_DAILY:
		rule->freq = CE_FREQ_DAILY;
		break;
	case PATTERN_WEEKLY:
		rule->freq = CE_FREQ_WEEKLY;
		error = rule_weekdays_read(pattern, &weekdays);
		if (error != 0)
			return error;
		rule_weekdays_put(rule, weekdays);

		/* The week starts on Sunday unless the service says otherwise. */
		error = rule_word(pattern, "firstDayOfWeek", &first);
		if (error != 0)
			return error;
		week_start = 0;
		if (first != NULL)
			week_start = rule_find(rule_weekdays, 7, first);
		if (week_start < 0)
			return ENOTSUP;
		rule->week_start = week_start;
		break;
	case PATTERN_ABSOLUTE_MONTHLY:
	case PATTERN_ABSOLUTE_YEARLY:
		rule->freq = CE_FREQ_MONTHLY;
		if (which == PATTERN_ABSOLUTE_YEARLY)
			rule->freq = CE_FREQ_YEARLY;

		/* A yearly pattern names its month. */
		if (which == PATTERN_ABSOLUTE_YEARLY) {
			error = rule_number(pattern, "month", 1, 12, &month);
			if (error != 0)
				return error;
			rule->months = 1U << month;
		}

		/* The day of the month. */
		error = rule_number(pattern, "dayOfMonth", 1, 31, &month_day);
		if (error != 0)
			return error;
		rule->month_days[0] = (int8_t)month_day;
		rule->month_day_count = 1U;
		break;
	default:
		rule->freq = CE_FREQ_MONTHLY;
		if (which == PATTERN_RELATIVE_YEARLY) {
			rule->freq = CE_FREQ_YEARLY;
			error = rule_number(pattern, "month", 1, 12, &month);
			if (error != 0)
				return error;
			rule->months = 1U << month;
		}

		/* A place among the named weekdays. */
		error = rule_relative_read(pattern, rule);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the pattern is in the rule. */
	return 0;
}

/* Reads daysOfWeek into a mask of weekdays, Sunday being bit 0. */
static int
rule_weekdays_read(
	struct mj_value *pattern,
	unsigned *weekdays)
{
	struct mj_value *list;
	struct mj_value *entry;
	int weekday;

	/* The list must be an array of names of days. */
	list = ol_json_array(pattern, "daysOfWeek");
	if (list == NULL)
		return ENOTSUP;

	/* Gathers each day; one named twice is taken once. */
	*weekdays = 0U;
	for (entry = list->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_STRING)
			return ENOTSUP;
		weekday = rule_find(rule_weekdays, 7, entry->text);
		if (weekday < 0)
			return ENOTSUP;
		*weekdays |= 1U << weekday;
	}
	if (*weekdays == 0U)
		return ENOTSUP;

	/* Succeeded: at least one day is named. */
	return 0;
}

/* Reads a relative pattern: one weekday takes its place in BYDAY, more take BYSETPOS. */
static int
rule_relative_read(
	struct mj_value *pattern,
	struct ce_rule *rule)
{
	const char *word;
	unsigned weekdays;
	int which;
	int error;

	/* Reads the days. */
	error = rule_weekdays_read(pattern, &weekdays);
	if (error != 0)
		return error;

	/* The place is the first unless the service names one. */
	error = rule_word(pattern, "index", &word);
	if (error != 0)
		return error;
	which = 0;
	if (word != NULL)
		which = rule_find(rule_indexes, INDEX_COUNT, word);
	if (which < 0)
		return ENOTSUP;

	/* Puts the place on the one day, or on the set of days. */
	rule_weekdays_put(rule, weekdays);
	if (rule->day_count == 1U) {
		rule->days[0].nth = rule_places[which];
	} else {
		rule->positions[0] = (int16_t)rule_places[which];
		rule->position_count = 1U;
	}

	/* Succeeded: the place and the days are in the rule. */
	return 0;
}

/* Puts the days of a mask into BYDAY, Sunday first. */
static void
rule_weekdays_put(
	struct ce_rule *rule,
	unsigned weekdays)
{
	int weekday;

	/* Adds each day of the mask in the order of the week. */
	rule->day_count = 0U;
	for (weekday = 0; weekday < 7; weekday++) {
		if ((weekdays & (1U << weekday)) != 0U) {
			rule->days[rule->day_count].nth = 0;
			rule->days[rule->day_count].weekday = weekday;
			rule->day_count++;
		}
	}
}

/* Reads the range: how the series ends. */
static int
rule_range_read(
	struct mj_value *range,
	const struct ce_zone *zone,
	int all_day,
	struct ce_rule *rule)
{
	const char *type;
	int which;
	int count;
	int error;

	/* A recurrence without a range or its type cannot be told. */
	if (range == NULL)
		return ENOTSUP;
	type = ol_json_text(range, "type");
	if (type == NULL)
		return ENOTSUP;
	which = rule_find(rule_ranges, RANGE_COUNT, type);
	if (which < 0)
		return ENOTSUP;

	/* The other members of a range without an end are not looked at. */
	if (which == RANGE_NO_END)
		return 0;

	/* A number of turns. */
	if (which == RANGE_NUMBERED) {
		error = rule_number(range, "numberOfOccurrences", 1, RULE_COUNT_MAX, &count);
		if (error != 0)
			return error;
		rule->count = (unsigned)count;
		return 0;
	}

	/* A last day. */
	error = rule_end_read(range, zone, all_day, rule);
	if (error != 0)
		return error;

	/* Succeeded: the end is in the rule. */
	return 0;
}

/* Reads endDate into UNTIL: the date itself, or the end of that day in the range's zone as UTC. */
static int
rule_end_read(
	struct mj_value *range,
	const struct ce_zone *zone,
	int all_day,
	struct ce_rule *rule)
{
	const struct ce_zone *named;
	const char *word;
	struct ce_time date;
	int64_t instant;
	int error;

	/* The last day. */
	word = ol_json_text(range, "endDate");
	if (word == NULL)
		return ENOTSUP;
	error = rule_date_read(word, &date);
	if (error != 0)
		return error;

	/* A day-long series ends on the date itself. */
	if (all_day != 0) {
		rule->until = date;
		rule->has_until = 1;
		rule->until_day = 1;
		return 0;
	}

	/* The zone the range names, else the event's, else UTC. */
	error = rule_word(range, "recurrenceTimeZone", &word);
	if (error != 0)
		return error;
	named = NULL;
	if (word != NULL) {
		named = ce_zone_of_windows(word);
		if (named == NULL)
			named = ce_zone_named(word);
	}
	if (named == NULL)
		named = zone;
	if (named == NULL)
		named = ce_zone_utc();

	/* The last second of that day, told in UTC. */
	date.hour = 23;
	date.minute = 59;
	date.second = 59;
	instant = ce_zone_instant(named, &date, NULL);
	ce_zone_clock(ce_zone_utc(), instant, &rule->until, NULL);
	rule->has_until = 1;
	rule->until_utc = 1;

	/* Succeeded: the series ends at the end of its last day. */
	return 0;
}

/* Reads a date written YYYY-MM-DD; ENOTSUP for any other text. */
static int
rule_date_read(
	const char *text,
	struct ce_time *date)
{
	size_t length;
	size_t index;
	int number;
	int valid;

	/* The shape is fixed. */
	length = strlen(text);
	if (length != 10U)
		return ENOTSUP;
	if (text[4] != '-' || text[7] != '-')
		return ENOTSUP;

	/* Reads the digits of the three numbers. */
	memset(date, 0, sizeof(*date));
	number = 0;
	for (index = 0U; index < length; index++) {
		if (index == 4U) {
			date->year = number;
			number = 0;
		} else if (index == 7U) {
			date->month = number;
			number = 0;
		} else if (text[index] < '0' || text[index] > '9') {
			return ENOTSUP;
		} else {
			number = number * 10 + (text[index] - '0');
		}
	}
	date->day = number;

	/* The date must be one the calendar has. */
	valid = ce_time_valid(date);
	if (valid == 0)
		return ENOTSUP;

	/* Succeeded: the date is read. */
	return 0;
}

/* Finds the pattern of a rule, with the days it takes from the start; ENOTSUP for none. */
static int
rule_shape_of(
	const struct ce_rule *rule,
	const struct ce_time *start,
	struct rule_shape *shape)
{
	int error;

	/* Refuses what no pattern or range of the service can carry. */
	if (rule->strange != 0U)
		return ENOTSUP;
	if (rule->interval < 1U || rule->interval > RULE_INTERVAL_MAX)
		return ENOTSUP;
	if (rule->count > RULE_COUNT_MAX)
		return ENOTSUP;
	if (rule->week_count != 0U || rule->year_day_count != 0U)
		return ENOTSUP;

	/* Each frequency has its own patterns. */
	memset(shape, 0, sizeof(*shape));
	switch (rule->freq) {
	case CE_FREQ_DAILY:
		if (rule->day_count != 0U || rule->month_day_count != 0U)
			return ENOTSUP;
		if (rule->months != 0U || rule->position_count != 0U)
			return ENOTSUP;
		shape->pattern = PATTERN_DAILY;
		break;
	case CE_FREQ_WEEKLY:
		error = rule_shape_weekly(rule, start, shape);
		if (error != 0)
			return error;
		break;
	case CE_FREQ_MONTHLY:
		error = rule_shape_monthly(rule, start, shape);
		if (error != 0)
			return error;
		break;
	case CE_FREQ_YEARLY:
		error = rule_shape_yearly(rule, start, shape);
		if (error != 0)
			return error;
		break;
	default:
		return ENOTSUP;
	}

	/* Succeeded: a pattern says the rule. */
	return 0;
}

/* The weekly pattern: plain weekdays, or the start's when the rule names none. */
static int
rule_shape_weekly(
	const struct ce_rule *rule,
	const struct ce_time *start,
	struct rule_shape *shape)
{
	unsigned index;
	int64_t day;
	int weekday;

	/* A week takes no months, days of the month or places. */
	if (rule->months != 0U || rule->month_day_count != 0U || rule->position_count != 0U)
		return ENOTSUP;

	/* Gathers the days the rule names. */
	for (index = 0U; index < rule->day_count; index++) {
		if (rule->days[index].nth != 0)
			return ENOTSUP;
		shape->weekdays |= 1U << rule->days[index].weekday;
	}

	/* Without a day, the series falls on the start's weekday; 1970-01-01 was a Thursday. */
	if (shape->weekdays == 0U) {
		day = ce_days(start->year, start->month, start->day);
		weekday = (int)(((day + 4) % 7 + 7) % 7);
		shape->weekdays = 1U << weekday;
	}

	/* Succeeded: a weekly pattern says the rule. */
	shape->pattern = PATTERN_WEEKLY;
	return 0;
}

/* The monthly patterns: a day of the month, or a place among weekdays. */
static int
rule_shape_monthly(
	const struct ce_rule *rule,
	const struct ce_time *start,
	struct rule_shape *shape)
{
	int error;

	/* A monthly pattern runs in every month. */
	if (rule->months != 0U)
		return ENOTSUP;

	/* A rule with weekdays is relative. */
	if (rule->day_count != 0U) {
		error = rule_shape_relative(rule, shape);
		if (error != 0)
			return error;
		shape->pattern = PATTERN_RELATIVE_MONTHLY;
		return 0;
	}

	/* Otherwise one day of the month, the start's when none is named. */
	if (rule->position_count != 0U || rule->month_day_count > 1U)
		return ENOTSUP;
	shape->month_day = start->day;
	if (rule->month_day_count == 1U)
		shape->month_day = rule->month_days[0];
	if (shape->month_day < 1)
		return ENOTSUP;

	/* Succeeded: an absolute monthly pattern says the rule. */
	shape->pattern = PATTERN_ABSOLUTE_MONTHLY;
	return 0;
}

/* The yearly patterns: one month, with a day or a place among weekdays. */
static int
rule_shape_yearly(
	const struct ce_rule *rule,
	const struct ce_time *start,
	struct rule_shape *shape)
{
	int month;
	int months;
	int error;

	/* Finds the one month the rule names. */
	months = 0;
	for (month = 1; month <= 12; month++) {
		if ((rule->months & (1U << month)) != 0U) {
			shape->month = month;
			months++;
		}
	}
	if (months > 1)
		return ENOTSUP;

	/* Without a month, BY parts run over every month and no pattern says that. */
	if (months == 0) {
		if (rule->day_count != 0U || rule->month_day_count != 0U || rule->position_count != 0U)
			return ENOTSUP;
		shape->month = start->month;
	}

	/* A rule with weekdays is relative. */
	if (rule->day_count != 0U) {
		error = rule_shape_relative(rule, shape);
		if (error != 0)
			return error;
		shape->pattern = PATTERN_RELATIVE_YEARLY;
		return 0;
	}

	/* Otherwise one day of that month, the start's when none is named. */
	if (rule->position_count != 0U || rule->month_day_count > 1U)
		return ENOTSUP;
	shape->month_day = start->day;
	if (rule->month_day_count == 1U)
		shape->month_day = rule->month_days[0];
	if (shape->month_day < 1)
		return ENOTSUP;

	/* Succeeded: an absolute yearly pattern says the rule. */
	shape->pattern = PATTERN_ABSOLUTE_YEARLY;
	return 0;
}

/* A relative pattern: one weekday with its place, or plain weekdays with one BYSETPOS. */
static int
rule_shape_relative(
	const struct ce_rule *rule,
	struct rule_shape *shape)
{
	unsigned index;

	/* Days of the month and weekdays together have no pattern. */
	if (rule->month_day_count != 0U)
		return ENOTSUP;

	/* Takes the place from the one day or from BYSETPOS. */
	if (rule->day_count == 1U && rule->days[0].nth != 0) {
		if (rule->position_count != 0U)
			return ENOTSUP;
		shape->place = rule->days[0].nth;
		shape->weekdays = 1U << rule->days[0].weekday;
	} else {
		if (rule->position_count != 1U)
			return ENOTSUP;
		shape->place = rule->positions[0];
		for (index = 0U; index < rule->day_count; index++) {
			if (rule->days[index].nth != 0)
				return ENOTSUP;
			shape->weekdays |= 1U << rule->days[index].weekday;
		}
	}

	/* The service names only the first four places and the last. */
	if (shape->place != -1 && (shape->place < 1 || shape->place > 4))
		return ENOTSUP;

	/* Succeeded: the place and the days are known. */
	return 0;
}

/* Writes the pattern object of a shape. */
static int
rule_pattern_write(
	const struct ce_rule *rule,
	const struct rule_shape *shape,
	struct mj_value *pattern)
{
	int index;
	int error;

	/* The type and the interval are in every pattern. */
	error = ol_json_set_text(pattern, "type", rule_patterns[shape->pattern]);
	if (error != 0)
		return error;
	error = ol_json_set_integer(pattern, "interval", (int64_t)rule->interval);
	if (error != 0)
		return error;

	/* The month of a yearly pattern. */
	if (shape->pattern == PATTERN_ABSOLUTE_YEARLY || shape->pattern == PATTERN_RELATIVE_YEARLY) {
		error = ol_json_set_integer(pattern, "month", shape->month);
		if (error != 0)
			return error;
	}

	/* The day of an absolute pattern. */
	if (shape->pattern == PATTERN_ABSOLUTE_MONTHLY || shape->pattern == PATTERN_ABSOLUTE_YEARLY) {
		error = ol_json_set_integer(pattern, "dayOfMonth", shape->month_day);
		if (error != 0)
			return error;
	}

	/* The weekdays of a weekly or relative pattern. */
	if (shape->weekdays != 0U) {
		error = rule_weekdays_write(shape->weekdays, pattern);
		if (error != 0)
			return error;
	}

	/* A week says where it starts. */
	if (shape->pattern == PATTERN_WEEKLY) {
		error = ol_json_set_text(pattern, "firstDayOfWeek", rule_weekdays[rule->week_start]);
		if (error != 0)
			return error;
	}

	/* A relative pattern says its place. */
	if (shape->place != 0) {
		index = shape->place - 1;
		if (shape->place == -1)
			index = INDEX_COUNT - 1;
		error = ol_json_set_text(pattern, "index", rule_indexes[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pattern is written. */
	return 0;
}

/* Writes daysOfWeek from a mask of weekdays, Sunday first. */
static int
rule_weekdays_write(
	unsigned weekdays,
	struct mj_value *pattern)
{
	struct mj_value *list;
	struct mj_value *entry;
	int weekday;
	int error;

	/* Attaches the list first; the pattern owns it from then on. */
	list = mj_new(MJ_ARRAY);
	if (list == NULL)
		return ENOMEM;
	error = mj_attach(pattern, "daysOfWeek", list);
	if (error != 0) {
		mj_free(list);
		return error;
	}

	/* Adds the name of each day. */
	for (weekday = 0; weekday < 7; weekday++) {
		if ((weekdays & (1U << weekday)) == 0U)
			continue;
		entry = mj_new(MJ_STRING);
		if (entry == NULL)
			return ENOMEM;
		entry->text = strdup(rule_weekdays[weekday]);
		if (entry->text == NULL) {
			mj_free(entry);
			return ENOMEM;
		}
		mj_append(list, entry);
	}

	/* Succeeded: the days are written. */
	return 0;
}

/* Writes the range object: the end of the series, with its first day and zone. */
static int
rule_range_write(
	const struct ce_rule *rule,
	const struct ce_time *start,
	int all_day,
	const struct ce_zone *zone,
	const char *zone_name,
	struct mj_value *range)
{
	struct ce_time last;
	const char *type;
	int error;

	/* Names the kind of end. */
	type = rule_ranges[RANGE_NO_END];
	if (rule->has_until != 0) {
		type = rule_ranges[RANGE_END_DATE];
	} else if (rule->count != 0U) {
		type = rule_ranges[RANGE_NUMBERED];
	}
	error = ol_json_set_text(range, "type", type);
	if (error != 0)
		return error;
	error = rule_date_write(range, "startDate", start);
	if (error != 0)
		return error;

	/* The last day, or the number of turns. */
	if (rule->has_until != 0) {
		rule_last_day(rule, start, all_day, zone, &last);
		error = rule_date_write(range, "endDate", &last);
		if (error != 0)
			return error;
	} else if (rule->count != 0U) {
		error = ol_json_set_integer(range, "numberOfOccurrences", (int64_t)rule->count);
		if (error != 0)
			return error;
	}

	/* The zone the dates are in; a day-long series has none. */
	if (zone_name != NULL) {
		error = ol_json_set_text(range, "recurrenceTimeZone", zone_name);
		if (error != 0)
			return error;
	}

	/* Succeeded: the range is written. */
	return 0;
}

/*
 * Gives the last day of a rule that ends at a time: that day in the start's
 * zone, or the day before when the time comes before the start's own time.
 */
static void
rule_last_day(
	const struct ce_rule *rule,
	const struct ce_time *start,
	int all_day,
	const struct ce_zone *zone,
	struct ce_time *day)
{
	const struct ce_zone *event_zone;
	int64_t instant;
	int64_t number;
	long until_second;
	long start_second;

	/* A date ends on itself. */
	*day = rule->until;
	if (all_day != 0 || rule->until_day != 0)
		return;

	/* A UTC time is moved onto the event's clock; an unknown zone is UTC. */
	event_zone = zone;
	if (event_zone == NULL)
		event_zone = ce_zone_utc();
	if (rule->until_utc != 0) {
		instant = ce_zone_instant(ce_zone_utc(), &rule->until, NULL);
		ce_zone_clock(event_zone, instant, day, NULL);
	}

	/* A turn of that day starts later than the end, so the day before is the last. */
	until_second = day->hour * 3600L + day->minute * 60L + day->second;
	start_second = start->hour * 3600L + start->minute * 60L + start->second;
	if (until_second < start_second) {
		number = ce_days(day->year, day->month, day->day) - 1;
		ce_days_date(number, &day->year, &day->month, &day->day);
	}
}

/* Writes a date as YYYY-MM-DD. */
static int
rule_date_write(
	struct mj_value *object,
	const char *key,
	const struct ce_time *date)
{
	char text[32];
	int error;

	/* Formats the date. */
	snprintf(text, sizeof(text), "%04d-%02d-%02d", date->year, date->month, date->day);
	error = ol_json_set_text(object, key, text);
	if (error != 0)
		return error;

	/* Succeeded: the date is written. */
	return 0;
}
