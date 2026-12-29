/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's recurrence rules (recur.h).
 *
 * A rule is read from its RRULE value and written back in one fixed order.
 * A series is listed by walking the rule's periods (days, weeks, months or
 * years), testing each day of a period against every BY part, cutting the
 * period's set by BYSETPOS, and merging the result of every rule with DTSTART
 * and the added dates in clock order.
 */

#include "recur.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most rules, added dates and excluded names one series is listed with. */
#define CE_RULE_MAX 4U
#define CE_MORE_MAX 5000U
#define CE_LESS_MAX 7000U

/* Room for the days of one period: a year of weeks is at most 53 weeks. */
#define CE_PERIOD_ROOM 384U

/* The longest RRULE part value read into the numbers of one list. */
#define CE_NUMBER_MAX 1000000L

/* Seconds in a day. */
#define CE_DAY_SECONDS 86400

/* Where a turn came from. */
#define CE_FROM_START 1U
#define CE_FROM_RULE 2U
#define CE_FROM_MORE 4U

/*
 * One rule's place in its walk over periods, holding the matching days of the
 * current period and the next turn it has to give.
 */
struct ce_cursor {
	const struct ce_rule *rule;
	int64_t period;
	int32_t days[CE_PERIOD_ROOM];
	unsigned length;
	unsigned at;
	unsigned given;
	int done;
	int ready;
	struct ce_time head;
};

/*
 * The merge of DTSTART, the rules and the added dates of one series.  Lives
 * for one call of a public function.
 */
struct ce_walk {
	const struct ce_zone *zone;
	struct ce_time start;
	int all_day;
	int64_t start_day;
	int64_t last_day;
	struct ce_cursor cursors[CE_RULE_MAX];
	size_t cursor_count;
	struct ce_time *more;
	size_t more_count;
	size_t more_at;
	int start_given;
	size_t candidates;
	unsigned partly;
};

/* The two-letter weekday names, Sunday first. */
static const char *const ce_weekday_names[7] = {
	"SU", "MO", "TU", "WE", "TH", "FR", "SA"
};

static int ce_word_same(const char *text, size_t length, const char *word);
static int ce_weekday_of(const char *text, size_t length, int *weekday);
static int ce_number_read(const char *text, size_t length, long *number);
static int ce_digits_read(const char *text, size_t count, int *number);
static int ce_stamp_read(const char *text, size_t length, struct ce_time *clock, int *is_date, int *is_utc);
static int ce_list_read(const char *text, size_t length, long low, long high, int negative, long *numbers, unsigned *count, unsigned room);
static void ce_rule_part(struct ce_rule *rule, unsigned *seen, const char *name, size_t name_length, const char *value, size_t value_length, const struct ce_time *start, int all_day);
static void ce_part_days(struct ce_rule *rule, const char *value, size_t length);
static void ce_part_clock(struct ce_rule *rule, const char *value, size_t length, long high, int expected, int all_day);
static void ce_rule_check(struct ce_rule *rule);
static int ce_rule_append(char *text, size_t room, size_t *used, const char *piece);
static int ce_rule_append_list(char *text, size_t room, size_t *used, const char *name, const long *numbers, unsigned count);
static int64_t ce_clock_key(const struct ce_time *clock);
static int64_t ce_floor_days(int64_t seconds);
static int ce_weekday(int64_t day);
static int64_t ce_week_one(int year, int week_start);
static int ce_week_year(int64_t day, int week_start);
static int ce_month_length(int year, int month);
static int ce_period_bounds(const struct ce_walk *walk, const struct ce_rule *rule, int64_t period, int64_t *first, unsigned *length);
static int64_t ce_period_skip(const struct ce_walk *walk, const struct ce_rule *rule, int64_t day);
static int ce_day_weekno(const struct ce_rule *rule, int64_t day);
static int ce_day_weekday(const struct ce_rule *rule, int64_t day, int year, int month, int month_day);
static int ce_day_match(const struct ce_walk *walk, const struct ce_rule *rule, int64_t day);
static void ce_period_positions(const struct ce_rule *rule, struct ce_cursor *cursor);
static void ce_cursor_fill(struct ce_walk *walk, struct ce_cursor *cursor);
static int ce_past_until(const struct ce_walk *walk, const struct ce_rule *rule, const struct ce_time *clock, int64_t day);
static void ce_cursor_next(struct ce_walk *walk, struct ce_cursor *cursor);
static int ce_time_compare(const void *left, const void *right);
static int ce_name_compare(const void *left, const void *right);
static int ce_walk_begin(struct ce_walk *walk, const struct ce_repeat *repeat, int has_skip, int64_t skip_day, int64_t last_day);
static void ce_walk_end(struct ce_walk *walk);
static int ce_walk_next(struct ce_walk *walk, struct ce_time *clock, unsigned *from);

/*
 * Reads one RRULE value into a rule.
 *
 * EINVAL says the value is not a rule at all.  A rule that holds something
 * not understood is read with strange set.
 */
int
ce_rule_read(
	const char *value,
	const struct ce_time *start,
	int all_day,
	struct ce_rule *rule)
{
	const char *at;
	const char *end;
	const char *equals;
	unsigned seen;
	size_t length;

	/* Refuses missing arguments. */
	if (value == NULL || start == NULL || rule == NULL)
		return EINVAL;

	/* Starts from the values a rule has when nothing is written. */
	memset(rule, 0, sizeof(*rule));
	rule->interval = 1;
	rule->week_start = 1;
	seen = 0;

	/* Reads the parts one by one; a part is NAME=VALUE. */
	at = value;
	while (*at != '\0') {
		end = strchr(at, ';');
		if (end == NULL)
			end = at + strlen(at);

		length = (size_t)(end - at);
		if (length != 0) {
			equals = memchr(at, '=', length);
			if (equals == NULL || equals == at)
				return EINVAL;

			ce_rule_part(rule, &seen, at, (size_t)(equals - at), equals + 1, (size_t)(end - equals - 1), start, all_day);
		}

		at = end;
		if (*at == ';')
			at++;
	}

	/* A rule with no frequency is not a rule. */
	if ((seen & 1U) == 0)
		return EINVAL;

	/* A frequency nobody can name is not a rule either. */
	if (rule->freq == 0 && rule->strange == 0)
		return EINVAL;

	ce_rule_check(rule);

	/* Succeeded: the rule is read. */
	return 0;
}

/*
 * Writes a rule as an RRULE value.
 *
 * The parts come in a fixed order and the defaults are left out.
 */
int
ce_rule_write(
	const struct ce_rule *rule,
	char *text,
	size_t room)
{
	static const char *const frequencies[4] = { "DAILY", "WEEKLY", "MONTHLY", "YEARLY" };
	char piece[64];
	long numbers[128];
	size_t used;
	unsigned count;
	unsigned i;
	int error;
	int month;

	/* Refuses a rule that cannot be told again. */
	if (rule == NULL || text == NULL)
		return EINVAL;
	if (rule->strange != 0 || rule->freq < CE_FREQ_DAILY || rule->freq > CE_FREQ_YEARLY)
		return EINVAL;

	/* The frequency comes first. */
	used = 0;
	snprintf(piece, sizeof(piece), "FREQ=%s", frequencies[rule->freq - 1U]);
	error = ce_rule_append(text, room, &used, piece);
	if (error != 0)
		return error;

	/* The end: a time or a count. */
	if (rule->has_until != 0) {
		if (rule->until_day != 0) {
			snprintf(piece, sizeof(piece), ";UNTIL=%04d%02d%02d", rule->until.year, rule->until.month, rule->until.day);
		} else {
			snprintf(piece, sizeof(piece), ";UNTIL=%04d%02d%02dT%02d%02d%02d%s", rule->until.year, rule->until.month, rule->until.day,
				 rule->until.hour, rule->until.minute, rule->until.second, rule->until_utc != 0 ? "Z" : "");
		}

		error = ce_rule_append(text, room, &used, piece);
		if (error != 0)
			return error;
	} else if (rule->count != 0) {
		snprintf(piece, sizeof(piece), ";COUNT=%u", rule->count);
		error = ce_rule_append(text, room, &used, piece);
		if (error != 0)
			return error;
	}

	/* The interval and the week start are written only when not the default. */
	if (rule->interval != 1) {
		snprintf(piece, sizeof(piece), ";INTERVAL=%u", rule->interval);
		error = ce_rule_append(text, room, &used, piece);
		if (error != 0)
			return error;
	}

	if (rule->week_start != 1) {
		snprintf(piece, sizeof(piece), ";WKST=%s", ce_weekday_names[rule->week_start]);
		error = ce_rule_append(text, room, &used, piece);
		if (error != 0)
			return error;
	}

	/* The months of the mask, in order. */
	count = 0;
	for (month = 1; month <= 12; month++) {
		if ((rule->months & (1U << month)) != 0) {
			numbers[count] = month;
			count++;
		}
	}
	error = ce_rule_append_list(text, room, &used, "BYMONTH", numbers, count);
	if (error != 0)
		return error;

	/* The weeks of the year. */
	for (i = 0; i < rule->week_count; i++)
		numbers[i] = rule->weeks[i];
	error = ce_rule_append_list(text, room, &used, "BYWEEKNO", numbers, rule->week_count);
	if (error != 0)
		return error;

	/* The days of the year. */
	for (i = 0; i < rule->year_day_count; i++)
		numbers[i] = rule->year_days[i];
	error = ce_rule_append_list(text, room, &used, "BYYEARDAY", numbers, rule->year_day_count);
	if (error != 0)
		return error;

	/* The days of the month. */
	for (i = 0; i < rule->month_day_count; i++)
		numbers[i] = rule->month_days[i];
	error = ce_rule_append_list(text, room, &used, "BYMONTHDAY", numbers, rule->month_day_count);
	if (error != 0)
		return error;

	/* The weekdays, each with its place when it has one. */
	for (i = 0; i < rule->day_count; i++) {
		if (rule->days[i].nth != 0) {
			snprintf(piece, sizeof(piece), "%s%d%s", i == 0 ? ";BYDAY=" : ",", rule->days[i].nth, ce_weekday_names[rule->days[i].weekday]);
		} else {
			snprintf(piece, sizeof(piece), "%s%s", i == 0 ? ";BYDAY=" : ",", ce_weekday_names[rule->days[i].weekday]);
		}

		error = ce_rule_append(text, room, &used, piece);
		if (error != 0)
			return error;
	}

	/* The places within a period's set. */
	for (i = 0; i < rule->position_count; i++)
		numbers[i] = rule->positions[i];
	error = ce_rule_append_list(text, room, &used, "BYSETPOS", numbers, rule->position_count);
	if (error != 0)
		return error;

	/* Succeeded: the rule is written. */
	return 0;
}

/*
 * Gives the turns of a series that start in a range, in time order.
 *
 * A turn is given when from <= its moment < to.  The function stops when each
 * answers anything but 0 and returns that answer.
 */
int
ce_repeat_each(
	const struct ce_repeat *repeat,
	int64_t from,
	int64_t to,
	const struct ce_zone *shown,
	int (*each)(void *context, const struct ce_turn *turn),
	void *context,
	unsigned *partly)
{
	struct ce_walk walk;
	struct ce_turn turn;
	struct ce_time clock;
	char (*less)[CE_NAME_ROOM];
	size_t less_count;
	unsigned from_bits;
	unsigned given;
	int64_t skip_day;
	int64_t last_day;
	int result;
	int error;
	int more;

	/* Refuses missing arguments. */
	if (partly != NULL)
		*partly = 0;
	if (repeat == NULL || each == NULL)
		return EINVAL;
	if (from >= to)
		return 0;

	/* Two days of margin on each side covers every offset. */
	skip_day = ce_floor_days(from) - 2;
	last_day = ce_floor_days(to) + 2;
	error = ce_walk_begin(&walk, repeat, 1, skip_day, last_day);
	if (error != 0)
		return error;
	if (shown == NULL)
		shown = walk.zone;

	/* Sorts a copy of the excluded names so each turn is looked up fast. */
	less = NULL;
	less_count = repeat->less_count;
	if (less_count > CE_LESS_MAX) {
		less_count = CE_LESS_MAX;
		walk.partly |= CE_PARTLY_LIMIT;
	}
	if (less_count != 0) {
		less = malloc(less_count * sizeof(*less));
		if (less == NULL) {
			ce_walk_end(&walk);
			return ENOMEM;
		}

		memcpy(less, repeat->less, less_count * sizeof(*less));
		qsort(less, less_count, sizeof(*less), ce_name_compare);
	}

	/* Takes the turns in order until the range is passed. */
	given = 0;
	result = 0;
	for (;;) {
		more = ce_walk_next(&walk, &clock, &from_bits);
		if (more == 0)
			break;

		memset(&turn, 0, sizeof(turn));
		turn.clock = clock;
		error = ce_name_of(&clock, walk.all_day, turn.name);
		if (error != 0)
			continue;

		/* A name that was excluded is not given. */
		if (less != NULL && bsearch(turn.name, less, less_count, sizeof(*less), ce_name_compare) != NULL)
			continue;

		/* An all-day turn begins at midnight where it is shown. */
		if (walk.all_day != 0) {
			turn.instant = ce_zone_instant(shown, &clock, NULL);
		} else {
			turn.instant = ce_zone_instant(walk.zone, &clock, NULL);
		}

		if (turn.instant >= to && turn.instant - to > 2 * CE_DAY_SECONDS)
			break;
		if (turn.instant < from || turn.instant >= to)
			continue;

		/* Stops at the most turns one call gives. */
		if (given >= CE_TURN_MAX) {
			walk.partly |= CE_PARTLY_LIMIT;
			break;
		}
		given++;

		result = each(context, &turn);
		if (result != 0)
			break;
	}

	if (partly != NULL)
		*partly = walk.partly;
	free(less);
	ce_walk_end(&walk);

	/* Reports the answer that stopped the walk, or 0. */
	return result;
}

/*
 * Gives the turn before the named one.
 *
 * The excluded names are not looked at: a removed or changed turn is still a
 * turn of the series.  ENOENT says the named turn is the first.
 */
int
ce_repeat_before(
	const struct ce_repeat *repeat,
	const char *name,
	struct ce_turn *turn)
{
	struct ce_walk walk;
	struct ce_time wanted;
	struct ce_time clock;
	struct ce_time last;
	unsigned from_bits;
	int64_t target;
	int all_day;
	int found;
	int more;
	int error;

	/* Refuses a name that does not fit the series. */
	if (repeat == NULL || turn == NULL)
		return EINVAL;
	error = ce_name_read(name, &wanted, &all_day);
	if (error != 0)
		return error;
	if (all_day != (repeat->all_day != 0))
		return EINVAL;

	target = ce_clock_key(&wanted);
	error = ce_walk_begin(&walk, repeat, 0, 0, ce_days(wanted.year, wanted.month, wanted.day) + 1);
	if (error != 0)
		return error;

	/* Remembers the latest turn that is still earlier than the name. */
	found = 0;
	for (;;) {
		more = ce_walk_next(&walk, &clock, &from_bits);
		if (more == 0)
			break;
		if (ce_clock_key(&clock) >= target)
			break;

		last = clock;
		found = 1;
	}
	ce_walk_end(&walk);

	/* A walk cut short cannot say which turn came last. */
	if ((walk.partly & CE_PARTLY_LIMIT) != 0)
		return EOVERFLOW;
	if (found == 0)
		return ENOENT;

	memset(turn, 0, sizeof(*turn));
	turn->clock = last;
	turn->instant = ce_zone_instant(walk.zone, &last, NULL);
	error = ce_name_of(&last, walk.all_day, turn->name);
	if (error != 0)
		return error;

	/* Succeeded: the earlier turn is given. */
	return 0;
}

/*
 * Counts the turns of DTSTART and the rule before the named turn.
 *
 * Used to give the later part of a series the rest of a COUNT.  Added dates
 * are not counted, and a series of two rules or more is not counted at all.
 */
int
ce_repeat_count_before(
	const struct ce_repeat *repeat,
	const char *name,
	unsigned *count)
{
	struct ce_walk walk;
	struct ce_time wanted;
	struct ce_time clock;
	unsigned from_bits;
	unsigned turns;
	int64_t target;
	int all_day;
	int more;
	int error;

	/* Refuses what cannot be counted. */
	if (repeat == NULL || count == NULL)
		return EINVAL;
	if (repeat->rule_count >= 2)
		return ENOTSUP;
	error = ce_name_read(name, &wanted, &all_day);
	if (error != 0)
		return error;
	if (all_day != (repeat->all_day != 0))
		return EINVAL;

	target = ce_clock_key(&wanted);
	error = ce_walk_begin(&walk, repeat, 0, 0, ce_days(wanted.year, wanted.month, wanted.day) + 1);
	if (error != 0)
		return error;

	/* Counts every turn of the series earlier than the name. */
	turns = 0;
	for (;;) {
		more = ce_walk_next(&walk, &clock, &from_bits);
		if (more == 0)
			break;
		if (ce_clock_key(&clock) >= target)
			break;
		if ((from_bits & (CE_FROM_START | CE_FROM_RULE)) != 0)
			turns++;
	}
	ce_walk_end(&walk);

	if ((walk.partly & CE_PARTLY_LIMIT) != 0)
		return EOVERFLOW;

	/* Succeeded: the number is given. */
	*count = turns;
	return 0;
}

/*
 * Writes the name of the turn that starts at a clock.
 */
int
ce_name_of(
	const struct ce_time *clock,
	int all_day,
	char name[CE_NAME_ROOM])
{
	int valid;

	/* Refuses a clock that is not a date of the calendar. */
	if (clock == NULL || name == NULL)
		return EINVAL;
	valid = ce_time_valid(clock);
	if (valid == 0)
		return EINVAL;

	if (all_day != 0) {
		snprintf(name, CE_NAME_ROOM, "%04d%02d%02d", clock->year, clock->month, clock->day);
	} else {
		snprintf(name, CE_NAME_ROOM, "%04d%02d%02dT%02d%02d%02d", clock->year, clock->month, clock->day, clock->hour, clock->minute, clock->second);
	}

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Reads a turn's name back into its clock.
 */
int
ce_name_read(
	const char *name,
	struct ce_time *clock,
	int *all_day)
{
	size_t length;
	int is_date;
	int is_utc;
	int error;

	/* Refuses missing arguments. */
	if (name == NULL || clock == NULL || all_day == NULL)
		return EINVAL;

	length = strlen(name);
	if (length != 8 && length != 15)
		return EINVAL;

	error = ce_stamp_read(name, length, clock, &is_date, &is_utc);
	if (error != 0)
		return error;

	/* Succeeded: the clock is read. */
	*all_day = is_date;
	return 0;
}

/* Tells whether a piece of text is a word, without minding ASCII case. */
static int
ce_word_same(
	const char *text,
	size_t length,
	const char *word)
{
	size_t i;
	char one;

	/* Compares the bytes one at a time. */
	for (i = 0; i < length; i++) {
		one = text[i];
		if (one >= 'a' && one <= 'z')
			one = (char)(one - 'a' + 'A');
		if (word[i] == '\0' || one != word[i])
			return 0;
	}
	if (word[length] != '\0')
		return 0;

	/* Succeeded: the text is the word. */
	return 1;
}

/* Reads a two-letter weekday name. */
static int
ce_weekday_of(
	const char *text,
	size_t length,
	int *weekday)
{
	int i;
	int same;

	/* Looks for the name among the seven. */
	for (i = 0; i < 7; i++) {
		same = ce_word_same(text, length, ce_weekday_names[i]);
		if (same != 0) {
			*weekday = i;
			return 0;
		}
	}

	/* The text names no weekday. */
	return EINVAL;
}

/* Reads a signed number of bounded size that fills the text. */
static int
ce_number_read(
	const char *text,
	size_t length,
	long *number)
{
	size_t i;
	long value;
	int negative;

	/* Takes a sign. */
	i = 0;
	negative = 0;
	if (i < length && (text[i] == '+' || text[i] == '-')) {
		if (text[i] == '-')
			negative = 1;
		i++;
	}
	if (i >= length)
		return EINVAL;

	/* Takes the digits, keeping the number small. */
	value = 0;
	for (; i < length; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;

		value = value * 10 + (text[i] - '0');
		if (value > CE_NUMBER_MAX)
			return ERANGE;
	}

	if (negative != 0)
		value = -value;

	/* Succeeded: the number is read. */
	*number = value;
	return 0;
}

/* Reads a fixed number of decimal digits. */
static int
ce_digits_read(
	const char *text,
	size_t count,
	int *number)
{
	size_t i;
	int value;

	/* Takes the digits one at a time. */
	value = 0;
	for (i = 0; i < count; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;

		value = value * 10 + (text[i] - '0');
	}

	/* Succeeded: the number is read. */
	*number = value;
	return 0;
}

/* Reads a DATE or DATE-TIME value, saying which it was. */
static int
ce_stamp_read(
	const char *text,
	size_t length,
	struct ce_time *clock,
	int *is_date,
	int *is_utc)
{
	int error;
	int valid;

	/* Tells the three shapes apart by their length. */
	*is_date = 0;
	*is_utc = 0;
	if (length == 8) {
		*is_date = 1;
	} else if (length == 16 && (text[15] == 'Z' || text[15] == 'z')) {
		*is_utc = 1;
	} else if (length != 15) {
		return EINVAL;
	}

	memset(clock, 0, sizeof(*clock));
	error = ce_digits_read(text, 4, &clock->year);
	if (error != 0)
		return error;
	error = ce_digits_read(text + 4, 2, &clock->month);
	if (error != 0)
		return error;
	error = ce_digits_read(text + 6, 2, &clock->day);
	if (error != 0)
		return error;

	/* A time follows the date after a T. */
	if (*is_date == 0) {
		if (text[8] != 'T' && text[8] != 't')
			return EINVAL;

		error = ce_digits_read(text + 9, 2, &clock->hour);
		if (error != 0)
			return error;
		error = ce_digits_read(text + 11, 2, &clock->minute);
		if (error != 0)
			return error;
		error = ce_digits_read(text + 13, 2, &clock->second);
		if (error != 0)
			return error;

		/* A leap second is taken as the second before it. */
		if (clock->second == 60)
			clock->second = 59;
	}

	valid = ce_time_valid(clock);
	if (valid == 0)
		return EINVAL;

	/* Succeeded: the clock is read. */
	return 0;
}

/*
 * Reads a comma list of numbers between low and high; negative says the same
 * numbers counted from the end are allowed too.  Repeats are kept once.
 */
static int
ce_list_read(
	const char *text,
	size_t length,
	long low,
	long high,
	int negative,
	long *numbers,
	unsigned *count,
	unsigned room)
{
	const char *comma;
	size_t at;
	size_t item;
	long number;
	long size;
	unsigned i;
	int seen;
	int error;

	/* Takes the items between commas one at a time. */
	at = 0;
	for (;;) {
		comma = memchr(text + at, ',', length - at);
		if (comma == NULL) {
			item = length - at;
		} else {
			item = (size_t)(comma - (text + at));
		}

		error = ce_number_read(text + at, item, &number);
		if (error != 0)
			return error;

		size = number < 0 ? -number : number;
		if (size < low || size > high || (number < 0 && negative == 0))
			return ERANGE;

		/* A number already listed is not listed again. */
		seen = 0;
		for (i = 0; i < *count; i++) {
			if (numbers[i] == number)
				seen = 1;
		}
		if (seen == 0) {
			if (*count >= room)
				return ERANGE;

			numbers[*count] = number;
			*count += 1;
		}

		if (comma == NULL)
			break;
		at += item + 1;
	}

	/* Succeeded: the list is read. */
	return 0;
}

/* Reads one NAME=VALUE part into the rule, marking what is not understood. */
static void
ce_rule_part(
	struct ce_rule *rule,
	unsigned *seen,
	const char *name,
	size_t name_length,
	const char *value,
	size_t value_length,
	const struct ce_time *start,
	int all_day)
{
	static const char *const names[14] = {
		"FREQ", "UNTIL", "COUNT", "INTERVAL", "BYSECOND", "BYMINUTE", "BYHOUR",
		"BYDAY", "BYMONTHDAY", "BYYEARDAY", "BYWEEKNO", "BYMONTH", "BYSETPOS", "WKST"
	};
	long numbers[128];
	long number;
	unsigned count;
	unsigned which;
	unsigned i;
	int same;
	int is_date;
	int is_utc;
	int error;

	/* Finds the part's name; an unknown one makes the rule strange. */
	which = 14;
	for (i = 0; i < 14; i++) {
		same = ce_word_same(name, name_length, names[i]);
		if (same != 0) {
			which = i;
			break;
		}
	}
	if (which == 14) {
		rule->strange = 1;
		return;
	}

	/* A part given twice makes the rule strange. */
	if ((*seen & (1U << which)) != 0) {
		rule->strange = 1;
		return;
	}
	*seen |= 1U << which;

	/* Reads the value of each kind of part. */
	count = 0;
	switch (which) {
	case 0:
		if (ce_word_same(value, value_length, "DAILY")) {
			rule->freq = CE_FREQ_DAILY;
		} else if (ce_word_same(value, value_length, "WEEKLY")) {
			rule->freq = CE_FREQ_WEEKLY;
		} else if (ce_word_same(value, value_length, "MONTHLY")) {
			rule->freq = CE_FREQ_MONTHLY;
		} else if (ce_word_same(value, value_length, "YEARLY")) {
			rule->freq = CE_FREQ_YEARLY;
		} else if (ce_word_same(value, value_length, "HOURLY") ||
			   ce_word_same(value, value_length, "MINUTELY") ||
			   ce_word_same(value, value_length, "SECONDLY")) {
			rule->strange = 1;
		}
		break;
	case 1:
		error = ce_stamp_read(value, value_length, &rule->until, &is_date, &is_utc);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		rule->has_until = 1;
		rule->until_day = is_date;
		rule->until_utc = is_utc;
		break;
	case 2:
		error = ce_number_read(value, value_length, &number);
		if (error != 0 || number < 1) {
			rule->strange = 1;
			break;
		}
		rule->count = (unsigned)number;
		break;
	case 3:
		error = ce_number_read(value, value_length, &number);
		if (error != 0 || number < 1 || number > 9999) {
			rule->strange = 1;
			break;
		}
		rule->interval = (unsigned)number;
		break;
	case 4:
		ce_part_clock(rule, value, value_length, 60, start->second, all_day);
		break;
	case 5:
		ce_part_clock(rule, value, value_length, 59, start->minute, all_day);
		break;
	case 6:
		ce_part_clock(rule, value, value_length, 23, start->hour, all_day);
		break;
	case 7:
		ce_part_days(rule, value, value_length);
		break;
	case 8:
		error = ce_list_read(value, value_length, 1, 31, 1, numbers, &count, 62);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		for (i = 0; i < count; i++)
			rule->month_days[i] = (int8_t)numbers[i];
		rule->month_day_count = count;
		break;
	case 9:
		error = ce_list_read(value, value_length, 1, 366, 1, numbers, &count, 64);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		for (i = 0; i < count; i++)
			rule->year_days[i] = (int16_t)numbers[i];
		rule->year_day_count = count;
		break;
	case 10:
		error = ce_list_read(value, value_length, 1, 53, 1, numbers, &count, 106);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		for (i = 0; i < count; i++)
			rule->weeks[i] = (int8_t)numbers[i];
		rule->week_count = count;
		break;
	case 11:
		error = ce_list_read(value, value_length, 1, 12, 0, numbers, &count, 12);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		for (i = 0; i < count; i++)
			rule->months |= 1U << numbers[i];
		break;
	case 12:
		error = ce_list_read(value, value_length, 1, 366, 1, numbers, &count, 64);
		if (error != 0) {
			rule->strange = 1;
			break;
		}
		for (i = 0; i < count; i++)
			rule->positions[i] = (int16_t)numbers[i];
		rule->position_count = count;
		break;
	default:
		error = ce_weekday_of(value, value_length, &rule->week_start);
		if (error != 0)
			rule->strange = 1;
		break;
	}
}

/* Reads BYDAY's list of weekdays, each with an optional place. */
static void
ce_part_days(
	struct ce_rule *rule,
	const char *value,
	size_t length)
{
	const char *comma;
	size_t at;
	size_t item;
	long number;
	unsigned i;
	int weekday;
	int error;
	int seen;

	/* Takes the items between commas one at a time. */
	at = 0;
	for (;;) {
		comma = memchr(value + at, ',', length - at);
		if (comma == NULL) {
			item = length - at;
		} else {
			item = (size_t)(comma - (value + at));
		}

		/* The weekday is the last two letters; a place may lead. */
		if (item < 2) {
			rule->strange = 1;
			return;
		}
		error = ce_weekday_of(value + at + item - 2, 2, &weekday);
		if (error != 0) {
			rule->strange = 1;
			return;
		}
		number = 0;
		if (item > 2) {
			error = ce_number_read(value + at, item - 2, &number);
			if (error != 0 || number == 0 || number > 53 || number < -53) {
				rule->strange = 1;
				return;
			}
		}

		/* A day already listed is not listed again. */
		seen = 0;
		for (i = 0; i < rule->day_count; i++) {
			if (rule->days[i].nth == (int)number && rule->days[i].weekday == weekday)
				seen = 1;
		}
		if (seen == 0) {
			if (rule->day_count >= 64) {
				rule->strange = 1;
				return;
			}
			rule->days[rule->day_count].nth = (int)number;
			rule->days[rule->day_count].weekday = weekday;
			rule->day_count++;
		}

		if (comma == NULL)
			break;
		at += item + 1;
	}
}

/*
 * Accepts BYHOUR, BYMINUTE or BYSECOND only when it says no more than the
 * start already does.  An all-day series ignores them.
 */
static void
ce_part_clock(
	struct ce_rule *rule,
	const char *value,
	size_t length,
	long high,
	int expected,
	int all_day)
{
	long numbers[64];
	unsigned count;
	int error;

	/* A date has no time to repeat at. */
	if (all_day != 0)
		return;

	count = 0;
	error = ce_list_read(value, length, 0, high, 0, numbers, &count, 64);
	if (error != 0 || count != 1 || numbers[0] != expected)
		rule->strange = 1;
}

/* Marks the combinations RFC 5545 does not allow. */
static void
ce_rule_check(
	struct ce_rule *rule)
{
	unsigned i;
	int numbered;

	/* An end by time and an end by count exclude each other. */
	if (rule->has_until != 0 && rule->count != 0)
		rule->strange = 1;

	/* Week numbers and days of the year belong to years only. */
	if (rule->freq != CE_FREQ_YEARLY) {
		if (rule->week_count != 0 || rule->year_day_count != 0)
			rule->strange = 1;
	}
	if (rule->freq == CE_FREQ_WEEKLY && rule->month_day_count != 0)
		rule->strange = 1;

	/* A place among the weekdays belongs to months and years. */
	numbered = 0;
	for (i = 0; i < rule->day_count; i++) {
		if (rule->days[i].nth != 0)
			numbered = 1;
	}
	if (numbered != 0) {
		if (rule->freq != CE_FREQ_MONTHLY && rule->freq != CE_FREQ_YEARLY)
			rule->strange = 1;
		if (rule->week_count != 0)
			rule->strange = 1;
	}

	/* BYSETPOS needs another BY part to pick from. */
	if (rule->position_count != 0) {
		if (rule->months == 0 && rule->week_count == 0 && rule->year_day_count == 0 &&
		    rule->month_day_count == 0 && rule->day_count == 0)
			rule->strange = 1;
	}
}

/* Adds a piece to the written rule, refusing to overrun the room. */
static int
ce_rule_append(
	char *text,
	size_t room,
	size_t *used,
	const char *piece)
{
	size_t length;

	/* Refuses a piece that leaves no room for the end. */
	length = strlen(piece);
	if (*used + length >= room)
		return EMSGSIZE;

	memcpy(text + *used, piece, length + 1);
	*used += length;

	/* Succeeded: the piece is added. */
	return 0;
}

/* Writes one BY part that is a comma list of numbers. */
static int
ce_rule_append_list(
	char *text,
	size_t room,
	size_t *used,
	const char *name,
	const long *numbers,
	unsigned count)
{
	char piece[64];
	unsigned i;
	int error;

	/* Writes each number after the name or a comma. */
	for (i = 0; i < count; i++) {
		if (i == 0) {
			snprintf(piece, sizeof(piece), ";%s=%ld", name, numbers[i]);
		} else {
			snprintf(piece, sizeof(piece), ",%ld", numbers[i]);
		}

		error = ce_rule_append(text, room, used, piece);
		if (error != 0)
			return error;
	}

	/* Succeeded: the part is written. */
	return 0;
}

/* Gives a clock a number that grows with it. */
static int64_t
ce_clock_key(
	const struct ce_time *clock)
{
	int64_t days;

	days = ce_days(clock->year, clock->month, clock->day);

	/* Succeeded: seconds as if the clock were UTC. */
	return days * CE_DAY_SECONDS + clock->hour * 3600 + clock->minute * 60 + clock->second;
}

/* Gives the day a moment falls on, kept within the years the calendar holds. */
static int64_t
ce_floor_days(
	int64_t seconds)
{
	int64_t day;
	int64_t lowest;
	int64_t highest;

	day = seconds / CE_DAY_SECONDS;
	if (seconds % CE_DAY_SECONDS < 0)
		day--;

	lowest = ce_days(1, 1, 1);
	highest = ce_days(9999, 12, 31);
	if (day < lowest)
		day = lowest;
	if (day > highest)
		day = highest;

	/* Succeeded: the day number. */
	return day;
}

/* Gives the weekday of a day number; 0 is Sunday. */
static int
ce_weekday(
	int64_t day)
{
	int64_t left;

	/* 1970-01-01 was a Thursday. */
	left = (day + 4) % 7;
	if (left < 0)
		left += 7;

	/* Succeeded: 0 to 6. */
	return (int)left;
}

/* Gives the first day of week one of a year: the week that holds January 4. */
static int64_t
ce_week_one(
	int year,
	int week_start)
{
	int64_t fourth;
	int back;

	fourth = ce_days(year, 1, 4);
	back = (ce_weekday(fourth) - week_start + 7) % 7;

	/* Succeeded: the week start on or before January 4. */
	return fourth - back;
}

/* Gives the year whose numbered weeks hold a day. */
static int
ce_week_year(
	int64_t day,
	int week_start)
{
	int year;
	int month;
	int month_day;

	ce_days_date(day, &year, &month, &month_day);
	if (day < ce_week_one(year, week_start))
		return year - 1;
	if (day >= ce_week_one(year + 1, week_start))
		return year + 1;

	/* Succeeded: the calendar year. */
	return year;
}

/* Gives the number of days of a month. */
static int
ce_month_length(
	int year,
	int month)
{
	int next_year;
	int next_month;

	next_year = year;
	next_month = month + 1;
	if (next_month > 12) {
		next_month = 1;
		next_year++;
	}

	/* Succeeded: the distance between the two first days. */
	return (int)(ce_days(next_year, next_month, 1) - ce_days(year, month, 1));
}

/* Gives the first day and length of the rule's period of an index. */
static int
ce_period_bounds(
	const struct ce_walk *walk,
	const struct ce_rule *rule,
	int64_t period,
	int64_t *first,
	unsigned *length)
{
	int64_t months;
	int64_t year;
	int64_t week;
	int back;
	int month;

	/* Each frequency counts its own periods from the start. */
	switch (rule->freq) {
	case CE_FREQ_DAILY:
		*first = walk->start_day + period * rule->interval;
		*length = 1;
		break;
	case CE_FREQ_WEEKLY:
		back = (ce_weekday(walk->start_day) - rule->week_start + 7) % 7;
		week = walk->start_day - back;
		*first = week + 7 * period * rule->interval;
		*length = 7;
		break;
	case CE_FREQ_MONTHLY:
		months = (int64_t)walk->start.year * 12 + walk->start.month - 1 + period * rule->interval;
		year = months / 12;
		if (year > 9999)
			return ERANGE;
		month = (int)(months % 12) + 1;
		*first = ce_days((int)year, month, 1);
		*length = (unsigned)ce_month_length((int)year, month);
		break;
	default:
		year = walk->start.year;
		if (rule->week_count != 0)
			year = ce_week_year(walk->start_day, rule->week_start);
		year += period * rule->interval;
		if (year > 9999)
			return ERANGE;
		if (rule->week_count != 0) {
			*first = ce_week_one((int)year, rule->week_start);
			*length = (unsigned)(ce_week_one((int)year + 1, rule->week_start) - *first);
		} else {
			*first = ce_days((int)year, 1, 1);
			*length = (unsigned)(ce_days((int)year + 1, 1, 1) - *first);
		}
		break;
	}

	/* A period past the last year of the calendar ends the walk. */
	if (*first > ce_days(9999, 12, 31))
		return ERANGE;

	/* Succeeded: the period is given. */
	return 0;
}

/*
 * Gives the period to start from when turns before a day are not wanted: two
 * periods early, on the rule's own step.
 */
static int64_t
ce_period_skip(
	const struct ce_walk *walk,
	const struct ce_rule *rule,
	int64_t day)
{
	int64_t period;
	int64_t week;
	int64_t months;
	int year;
	int month;
	int month_day;
	int back;
	int start_year;

	if (day <= walk->start_day)
		return 0;

	ce_days_date(day, &year, &month, &month_day);

	/* Counts whole periods between the start and the day. */
	switch (rule->freq) {
	case CE_FREQ_DAILY:
		period = (day - walk->start_day) / rule->interval;
		break;
	case CE_FREQ_WEEKLY:
		back = (ce_weekday(walk->start_day) - rule->week_start + 7) % 7;
		week = walk->start_day - back;
		period = (day - week) / (7 * (int64_t)rule->interval);
		break;
	case CE_FREQ_MONTHLY:
		months = ((int64_t)year * 12 + month - 1) - ((int64_t)walk->start.year * 12 + walk->start.month - 1);
		period = months / rule->interval;
		break;
	default:
		start_year = walk->start.year;
		if (rule->week_count != 0)
			start_year = ce_week_year(walk->start_day, rule->week_start);
		period = (year - start_year) / (int64_t)rule->interval;
		break;
	}

	period -= 2;
	if (period < 0)
		period = 0;

	/* Succeeded: the first period to walk. */
	return period;
}

/* Tells whether the day's week number is one BYWEEKNO names. */
static int
ce_day_weekno(
	const struct ce_rule *rule,
	int64_t day)
{
	int64_t first;
	int64_t next;
	int year;
	int week;
	int weeks;
	unsigned i;

	year = ce_week_year(day, rule->week_start);
	first = ce_week_one(year, rule->week_start);
	next = ce_week_one(year + 1, rule->week_start);
	week = (int)((day - first) / 7) + 1;
	weeks = (int)((next - first) / 7);

	/* A negative week counts from the last one. */
	for (i = 0; i < rule->week_count; i++) {
		if (rule->weeks[i] == week || rule->weeks[i] == week - weeks - 1)
			return 1;
	}

	/* The week is not named. */
	return 0;
}

/* Tells whether the day is one BYDAY names. */
static int
ce_day_weekday(
	const struct ce_rule *rule,
	int64_t day,
	int year,
	int month,
	int month_day)
{
	int64_t year_first;
	int weekday;
	int place;
	int length;
	int from_start;
	int from_end;
	unsigned i;

	weekday = ce_weekday(day);

	/* The place counts within the month, or within the year. */
	if (rule->freq == CE_FREQ_MONTHLY || rule->months != 0) {
		place = month_day;
		length = ce_month_length(year, month);
	} else {
		year_first = ce_days(year, 1, 1);
		place = (int)(day - year_first) + 1;
		length = (int)(ce_days(year + 1, 1, 1) - year_first);
	}
	from_start = (place - 1) / 7 + 1;
	from_end = -((length - place) / 7 + 1);

	/* Looks for the weekday, at its place when a place is given. */
	for (i = 0; i < rule->day_count; i++) {
		if (rule->days[i].weekday != weekday)
			continue;
		if (rule->days[i].nth == 0 || rule->days[i].nth == from_start || rule->days[i].nth == from_end)
			return 1;
	}

	/* The day is not named. */
	return 0;
}

/* Tells whether a day of a period belongs to the rule's set. */
static int
ce_day_match(
	const struct ce_walk *walk,
	const struct ce_rule *rule,
	int64_t day)
{
	int year;
	int month;
	int month_day;
	int length;
	int year_day;
	int year_length;
	int64_t year_first;
	int found;
	int parts;
	unsigned i;

	ce_days_date(day, &year, &month, &month_day);
	if (year > 9999 || year < 1)
		return 0;

	/* BYMONTH keeps only the named months. */
	if (rule->months != 0 && (rule->months & (1U << month)) == 0)
		return 0;

	/* BYWEEKNO keeps the named weeks. */
	if (rule->week_count != 0) {
		found = ce_day_weekno(rule, day);
		if (found == 0)
			return 0;
	}

	/* BYYEARDAY keeps the named days of the year. */
	if (rule->year_day_count != 0) {
		year_first = ce_days(year, 1, 1);
		year_day = (int)(day - year_first) + 1;
		year_length = (int)(ce_days(year + 1, 1, 1) - year_first);
		found = 0;
		for (i = 0; i < rule->year_day_count; i++) {
			if (rule->year_days[i] == year_day || rule->year_days[i] == year_day - year_length - 1)
				found = 1;
		}
		if (found == 0)
			return 0;
	}

	/* BYMONTHDAY keeps the named days of the month. */
	if (rule->month_day_count != 0) {
		length = ce_month_length(year, month);
		found = 0;
		for (i = 0; i < rule->month_day_count; i++) {
			if (rule->month_days[i] == month_day || rule->month_days[i] == month_day - length - 1)
				found = 1;
		}
		if (found == 0)
			return 0;
	}

	/* BYDAY keeps the named weekdays. */
	if (rule->day_count != 0) {
		found = ce_day_weekday(rule, day, year, month, month_day);
		if (found == 0)
			return 0;
	}

	/* What the rule leaves out is taken from the start. */
	parts = rule->year_day_count != 0 || rule->month_day_count != 0 || rule->day_count != 0;
	if (parts != 0)
		return 1;

	switch (rule->freq) {
	case CE_FREQ_WEEKLY:
		if (ce_weekday(day) != ce_weekday(walk->start_day))
			return 0;
		break;
	case CE_FREQ_MONTHLY:
		if (month_day != walk->start.day)
			return 0;
		break;
	case CE_FREQ_YEARLY:
		if (rule->week_count != 0) {
			if (ce_weekday(day) != ce_weekday(walk->start_day))
				return 0;
			break;
		}
		if (month_day != walk->start.day)
			return 0;
		if (rule->months == 0 && month != walk->start.month)
			return 0;
		break;
	default:
		break;
	}

	/* Succeeded: the day is in the set. */
	return 1;
}

/* Cuts a period's set down to the places BYSETPOS names. */
static void
ce_period_positions(
	const struct ce_rule *rule,
	struct ce_cursor *cursor)
{
	unsigned char picked[CE_PERIOD_ROOM];
	unsigned length;
	unsigned kept;
	unsigned i;
	int place;

	length = cursor->length;
	memset(picked, 0, sizeof(picked));

	/* Marks each named place that the set has. */
	for (i = 0; i < rule->position_count; i++) {
		place = rule->positions[i];
		if (place > 0) {
			place -= 1;
		} else {
			place += (int)length;
		}
		if (place >= 0 && place < (int)length)
			picked[place] = 1;
	}

	/* Keeps the marked days in their order. */
	kept = 0;
	for (i = 0; i < length; i++) {
		if (picked[i] != 0) {
			cursor->days[kept] = cursor->days[i];
			kept++;
		}
	}
	cursor->length = kept;
}

/* Walks periods until one holds days, or the walk is over. */
static void
ce_cursor_fill(
	struct ce_walk *walk,
	struct ce_cursor *cursor)
{
	int64_t first;
	int64_t day;
	unsigned length;
	unsigned i;
	int matched;
	int error;

	/* Fills the buffer from the following periods. */
	while (cursor->at >= cursor->length) {
		if (walk->candidates >= CE_CANDIDATE_MAX) {
			walk->partly |= CE_PARTLY_LIMIT;
			cursor->done = 1;
			return;
		}

		error = ce_period_bounds(walk, cursor->rule, cursor->period, &first, &length);
		if (error != 0 || first > walk->last_day) {
			cursor->done = 1;
			return;
		}
		walk->candidates += length;
		cursor->period++;

		cursor->length = 0;
		cursor->at = 0;
		for (i = 0; i < length && cursor->length < CE_PERIOD_ROOM; i++) {
			day = first + i;
			matched = ce_day_match(walk, cursor->rule, day);
			if (matched == 0)
				continue;

			cursor->days[cursor->length] = (int32_t)day;
			cursor->length++;
		}

		if (cursor->rule->position_count != 0)
			ce_period_positions(cursor->rule, cursor);
	}
}

/* Tells whether a candidate lies after the rule's UNTIL. */
static int
ce_past_until(
	const struct ce_walk *walk,
	const struct ce_rule *rule,
	const struct ce_time *clock,
	int64_t day)
{
	int64_t until_day;
	int64_t until_instant;
	int64_t instant;

	if (rule->has_until == 0)
		return 0;

	/* A date bounds by the day, and so does any UNTIL of an all-day series. */
	until_day = ce_days(rule->until.year, rule->until.month, rule->until.day);
	if (walk->all_day != 0 || rule->until_day != 0) {
		if (day > until_day)
			return 1;
		return 0;
	}

	/* A UTC time bounds by the moment. */
	if (rule->until_utc != 0) {
		until_instant = ce_zone_instant(ce_zone_utc(), &rule->until, NULL);
		instant = ce_zone_instant(walk->zone, clock, NULL);
		if (instant > until_instant)
			return 1;
		return 0;
	}

	/* A local time bounds by the series' clock. */
	if (ce_clock_key(clock) > ce_clock_key(&rule->until))
		return 1;

	/* The candidate is within the bound. */
	return 0;
}

/* Moves a rule to its next turn after DTSTART. */
static void
ce_cursor_next(
	struct ce_walk *walk,
	struct ce_cursor *cursor)
{
	struct ce_time clock;
	int64_t day;
	unsigned how;
	int past;

	/* Takes candidates until one is a turn. */
	for (;;) {
		if (cursor->rule->count != 0 && cursor->given >= cursor->rule->count) {
			cursor->done = 1;
			return;
		}

		ce_cursor_fill(walk, cursor);
		if (cursor->done != 0)
			return;

		day = cursor->days[cursor->at];
		cursor->at++;
		if (day <= walk->start_day)
			continue;

		clock = walk->start;
		ce_days_date(day, &clock.year, &clock.month, &clock.day);

		past = ce_past_until(walk, cursor->rule, &clock, day);
		if (past != 0) {
			cursor->done = 1;
			return;
		}

		/* A time the zone's clock jumps over does not happen and is not counted. */
		if (walk->all_day == 0) {
			how = CE_CLOCK_ONCE;
			ce_zone_instant(walk->zone, &clock, &how);
			if (how == CE_CLOCK_SKIPPED)
				continue;
		}

		cursor->given++;
		cursor->head = clock;
		cursor->ready = 1;
		return;
	}
}

/* Orders two clocks for sorting. */
static int
ce_time_compare(
	const void *left,
	const void *right)
{
	int64_t one;
	int64_t other;

	one = ce_clock_key(left);
	other = ce_clock_key(right);
	if (one < other)
		return -1;
	if (one > other)
		return 1;

	/* The clocks are the same. */
	return 0;
}

/* Orders two turn names for sorting and searching. */
static int
ce_name_compare(
	const void *left,
	const void *right)
{
	int order;

	order = strncmp(left, right, CE_NAME_ROOM);

	/* Succeeded: the order of the two names. */
	return order;
}

/* Sets up the merge of one series. */
static int
ce_walk_begin(
	struct ce_walk *walk,
	const struct ce_repeat *repeat,
	int has_skip,
	int64_t skip_day,
	int64_t last_day)
{
	const struct ce_rule *rule;
	struct ce_cursor *cursor;
	size_t i;
	int valid;
	int strange;

	/* Refuses a series that cannot be walked. */
	memset(walk, 0, sizeof(*walk));
	if (repeat->rule_count > CE_RULE_MAX)
		return EINVAL;
	if (repeat->rule_count != 0 && repeat->rules == NULL)
		return EINVAL;
	if (repeat->more_count != 0 && repeat->more == NULL)
		return EINVAL;
	if (repeat->less_count != 0 && repeat->less == NULL)
		return EINVAL;
	valid = ce_time_valid(&repeat->start);
	if (valid == 0)
		return EINVAL;

	walk->zone = repeat->zone;
	if (walk->zone == NULL)
		walk->zone = ce_zone_system();
	walk->start = repeat->start;
	walk->all_day = repeat->all_day != 0;
	if (walk->all_day != 0) {
		walk->start.hour = 0;
		walk->start.minute = 0;
		walk->start.second = 0;
	}
	walk->start_day = ce_days(walk->start.year, walk->start.month, walk->start.day);
	walk->last_day = last_day;

	/* Copies the added dates and puts them in order. */
	walk->more_count = repeat->more_count;
	if (walk->more_count > CE_MORE_MAX) {
		walk->more_count = CE_MORE_MAX;
		walk->partly |= CE_PARTLY_LIMIT;
	}
	if (walk->more_count != 0) {
		walk->more = malloc(walk->more_count * sizeof(*walk->more));
		if (walk->more == NULL)
			return ENOMEM;

		memcpy(walk->more, repeat->more, walk->more_count * sizeof(*walk->more));
		for (i = 0; i < walk->more_count; i++) {
			if (walk->all_day != 0) {
				walk->more[i].hour = 0;
				walk->more[i].minute = 0;
				walk->more[i].second = 0;
			}
		}
		qsort(walk->more, walk->more_count, sizeof(*walk->more), ce_time_compare);
	}

	/* One rule that is not understood leaves only the first turn of the rules. */
	strange = 0;
	for (i = 0; i < repeat->rule_count; i++) {
		if (repeat->rules[i].strange != 0 || repeat->rules[i].freq == 0)
			strange = 1;
	}
	if (strange != 0) {
		walk->partly |= CE_PARTLY_STRANGE;
		return 0;
	}

	/* Gives each rule its place to start from. */
	for (i = 0; i < repeat->rule_count; i++) {
		rule = &repeat->rules[i];
		cursor = &walk->cursors[i];
		cursor->rule = rule;
		cursor->given = 1;
		if (has_skip != 0 && rule->count == 0)
			cursor->period = ce_period_skip(walk, rule, skip_day);
	}
	walk->cursor_count = repeat->rule_count;

	/* Succeeded: the walk is ready. */
	return 0;
}

/* Releases what a walk holds. */
static void
ce_walk_end(
	struct ce_walk *walk)
{
	free(walk->more);
	walk->more = NULL;
}

/* Gives the next clock of the merge and where it came from. */
static int
ce_walk_next(
	struct ce_walk *walk,
	struct ce_time *clock,
	unsigned *from)
{
	struct ce_cursor *cursor;
	int64_t lowest;
	int64_t key;
	size_t i;
	int any;

	/* Makes sure each rule has its next turn ready. */
	for (i = 0; i < walk->cursor_count; i++) {
		cursor = &walk->cursors[i];
		if (cursor->done == 0 && cursor->ready == 0)
			ce_cursor_next(walk, cursor);
	}

	/* Finds the earliest of DTSTART, the rules and the added dates. */
	any = 0;
	lowest = 0;
	if (walk->start_given == 0) {
		lowest = ce_clock_key(&walk->start);
		*clock = walk->start;
		any = 1;
	}
	for (i = 0; i < walk->cursor_count; i++) {
		cursor = &walk->cursors[i];
		if (cursor->ready == 0)
			continue;
		key = ce_clock_key(&cursor->head);
		if (any == 0 || key < lowest) {
			lowest = key;
			*clock = cursor->head;
			any = 1;
		}
	}
	if (walk->more_at < walk->more_count) {
		key = ce_clock_key(&walk->more[walk->more_at]);
		if (any == 0 || key < lowest) {
			lowest = key;
			*clock = walk->more[walk->more_at];
			any = 1;
		}
	}
	if (any == 0)
		return 0;

	/* Takes that clock from every source that has it, so it is given once. */
	*from = 0;
	if (walk->start_given == 0 && ce_clock_key(&walk->start) == lowest) {
		walk->start_given = 1;
		*from |= CE_FROM_START;
	}
	for (i = 0; i < walk->cursor_count; i++) {
		cursor = &walk->cursors[i];
		if (cursor->ready != 0 && ce_clock_key(&cursor->head) == lowest) {
			cursor->ready = 0;
			*from |= CE_FROM_RULE;
		}
	}
	while (walk->more_at < walk->more_count && ce_clock_key(&walk->more[walk->more_at]) == lowest) {
		walk->more_at++;
		*from |= CE_FROM_MORE;
	}

	/* Succeeded: one turn is given. */
	return 1;
}
