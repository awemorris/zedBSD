/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's recurrence rules (userland/desktop/calendar/core/recur.[ch]).
 *
 * Covers the examples of RFC 5545 section 3.8.5.3 (dates copied from the RFC
 * text), a second, slow counter written here that walks day by day and is
 * compared with the library over random rules, the daylight saving edges,
 * UNTIL in every form, the turn before a turn and the count before it, and
 * the reading and writing of rule texts.
 */

#include "userland/desktop/calendar/core/recur.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TURN_ROOM 4000

/* One example of RFC 5545 section 3.8.5.3. */
struct example {
	const char *start;
	const char *rule;
	const char *dates;
	int finite;
};

/* The turns one listing gave. */
struct list {
	struct ce_turn turns[TURN_ROOM];
	size_t count;
};

/* Count of failed assertions across all tests. */
static unsigned test_failures;

static void test_check(int held, const char *what, int line);
static int take_turn(void *context, const struct ce_turn *turn);
static size_t expected_read(const char *spec, char names[][CE_NAME_ROOM], size_t room);
static void test_rfc(void);
static void test_random(void);
static void test_edges(void);
static void test_parting(void);
static void test_texts(void);

#define CHECK(held)	test_check((held) != 0, #held, __LINE__)

/* The listings are large, so they are not put on the stack. */
static struct list got;

static void
test_check(
	int held,
	const char *what,
	int line)
{
	if (held != 0)
		return;

	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

/* Keeps one turn of a listing. */
static int
take_turn(
	void *context,
	const struct ce_turn *turn)
{
	struct list *list;

	list = context;
	if (list->count < TURN_ROOM) {
		list->turns[list->count] = *turn;
		list->count++;
	}

	return 0;
}

/* Turns "1997 9/2,4-6 10/1" into turn names of the date. */
static size_t
expected_read(
	const char *spec,
	char names[][CE_NAME_ROOM],
	size_t room)
{
	char copy[2048];
	char *token;
	char *item;
	char *next;
	size_t count;
	int year;
	int month;
	int low;
	int high;
	int day;

	snprintf(copy, sizeof(copy), "%s", spec);
	count = 0;
	year = 0;
	for (token = strtok(copy, " "); token != NULL; token = strtok(NULL, " ")) {
		if (strchr(token, '/') == NULL) {
			year = atoi(token);
			continue;
		}

		month = atoi(token);
		item = strchr(token, '/') + 1;
		while (item != NULL) {
			next = strchr(item, ',');
			low = atoi(item);
			high = low;
			if (strchr(item, '-') != NULL && (next == NULL || strchr(item, '-') < next))
				high = atoi(strchr(item, '-') + 1);
			for (day = low; day <= high && count < room; day++) {
				snprintf(names[count], CE_NAME_ROOM, "%04d%02d%02dT090000", year, month, day);
				count++;
			}
			item = next == NULL ? NULL : next + 1;
		}
	}

	return count;
}

/* The examples of RFC 5545 section 3.8.5.3. */
static void
test_rfc(void)
{
	static const struct example examples[] = {
		{ "19970902T090000", "FREQ=DAILY;COUNT=10", "1997 9/2-11", 1 },
		{ "19970902T090000", "FREQ=DAILY;UNTIL=19971224T000000Z", "1997 9/2-30 10/1-31 11/1-30 12/1-23", 1 },
		{ "19970902T090000", "FREQ=DAILY;INTERVAL=2", "1997 9/2,4,6,8,10,12,14,16,18,20,22,24,26,28,30 10/2,4,6,8,10,12,14,16,18,20,22,24,26,28,30 11/1,3,5,7,9,11,13,15,17,19,21,23,25,27,29 12/1,3", 0 },
		{ "19970902T090000", "FREQ=DAILY;INTERVAL=10;COUNT=5", "1997 9/2,12,22 10/2,12", 1 },
		{ "19980101T090000", "FREQ=YEARLY;UNTIL=20000131T140000Z;BYMONTH=1;BYDAY=SU,MO,TU,WE,TH,FR,SA", "1998 1/1-31 1999 1/1-31 2000 1/1-31", 1 },
		{ "19980101T090000", "FREQ=DAILY;UNTIL=20000131T140000Z;BYMONTH=1", "1998 1/1-31 1999 1/1-31 2000 1/1-31", 1 },
		{ "19970902T090000", "FREQ=WEEKLY;COUNT=10", "1997 9/2,9,16,23,30 10/7,14,21,28 11/4", 1 },
		{ "19970902T090000", "FREQ=WEEKLY;UNTIL=19971224T000000Z", "1997 9/2,9,16,23,30 10/7,14,21,28 11/4,11,18,25 12/2,9,16,23", 1 },
		{ "19970902T090000", "FREQ=WEEKLY;INTERVAL=2;WKST=SU", "1997 9/2,16,30 10/14,28 11/11,25 12/9,23 1998 1/6,20 2/3,17", 0 },
		{ "19970902T090000", "FREQ=WEEKLY;UNTIL=19971007T000000Z;WKST=SU;BYDAY=TU,TH", "1997 9/2,4,9,11,16,18,23,25,30 10/2", 1 },
		{ "19970902T090000", "FREQ=WEEKLY;COUNT=10;WKST=SU;BYDAY=TU,TH", "1997 9/2,4,9,11,16,18,23,25,30 10/2", 1 },
		{ "19970901T090000", "FREQ=WEEKLY;INTERVAL=2;UNTIL=19971224T000000Z;WKST=SU;BYDAY=MO,WE,FR", "1997 9/1,3,5,15,17,19,29 10/1,3,13,15,17,27,29,31 11/10,12,14,24,26,28 12/8,10,12,22", 1 },
		{ "19970902T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=8;WKST=SU;BYDAY=TU,TH", "1997 9/2,4,16,18,30 10/2,14,16", 1 },
		{ "19970905T090000", "FREQ=MONTHLY;COUNT=10;BYDAY=1FR", "1997 9/5 10/3 11/7 12/5 1998 1/2 2/6 3/6 4/3 5/1 6/5", 1 },
		{ "19970905T090000", "FREQ=MONTHLY;UNTIL=19971224T000000Z;BYDAY=1FR", "1997 9/5 10/3 11/7 12/5", 1 },
		{ "19970907T090000", "FREQ=MONTHLY;INTERVAL=2;COUNT=10;BYDAY=1SU,-1SU", "1997 9/7,28 11/2,30 1998 1/4,25 3/1,29 5/3,31", 1 },
		{ "19970922T090000", "FREQ=MONTHLY;COUNT=6;BYDAY=-2MO", "1997 9/22 10/20 11/17 12/22 1998 1/19 2/16", 1 },
		{ "19970928T090000", "FREQ=MONTHLY;BYMONTHDAY=-3", "1997 9/28 10/29 11/28 12/29 1998 1/29 2/26", 0 },
		{ "19970902T090000", "FREQ=MONTHLY;COUNT=10;BYMONTHDAY=2,15", "1997 9/2,15 10/2,15 11/2,15 12/2,15 1998 1/2,15", 1 },
		{ "19970930T090000", "FREQ=MONTHLY;COUNT=10;BYMONTHDAY=1,-1", "1997 9/30 10/1,31 11/1,30 12/1,31 1998 1/1,31 2/1", 1 },
		{ "19970910T090000", "FREQ=MONTHLY;INTERVAL=18;COUNT=10;BYMONTHDAY=10,11,12,13,14,15", "1997 9/10-15 1999 3/10-13", 1 },
		{ "19970902T090000", "FREQ=MONTHLY;INTERVAL=2;BYDAY=TU", "1997 9/2,9,16,23,30 11/4,11,18,25 1998 1/6,13,20,27 3/3,10,17,24,31", 0 },
		{ "19970610T090000", "FREQ=YEARLY;COUNT=10;BYMONTH=6,7", "1997 6/10 7/10 1998 6/10 7/10 1999 6/10 7/10 2000 6/10 7/10 2001 6/10 7/10", 1 },
		{ "19970310T090000", "FREQ=YEARLY;INTERVAL=2;COUNT=10;BYMONTH=1,2,3", "1997 3/10 1999 1/10 2/10 3/10 2001 1/10 2/10 3/10 2003 1/10 2/10 3/10", 1 },
		{ "19970101T090000", "FREQ=YEARLY;INTERVAL=3;COUNT=10;BYYEARDAY=1,100,200", "1997 1/1 4/10 7/19 2000 1/1 4/9 7/18 2003 1/1 4/10 7/19 2006 1/1", 1 },
		{ "19970519T090000", "FREQ=YEARLY;BYDAY=20MO", "1997 5/19 1998 5/18 1999 5/17", 0 },
		{ "19970512T090000", "FREQ=YEARLY;BYWEEKNO=20;BYDAY=MO", "1997 5/12 1998 5/11 1999 5/17", 0 },
		{ "19970313T090000", "FREQ=YEARLY;BYMONTH=3;BYDAY=TH", "1997 3/13,20,27 1998 3/5,12,19,26 1999 3/4,11,18,25", 0 },
		{ "19970605T090000", "FREQ=YEARLY;BYDAY=TH;BYMONTH=6,7,8", "1997 6/5,12,19,26 7/3,10,17,24,31 8/7,14,21,28 1998 6/4,11,18,25 7/2,9,16,23,30 8/6,13,20,27 1999 6/3,10,17,24 7/1,8,15,22,29 8/5,12,19,26", 0 },
		{ "19970913T090000", "FREQ=MONTHLY;BYDAY=SA;BYMONTHDAY=7,8,9,10,11,12,13", "1997 9/13 10/11 11/8 12/13 1998 1/10 2/7 3/7 4/11 5/9 6/13", 0 },
		{ "19961105T090000", "FREQ=YEARLY;INTERVAL=4;BYMONTH=11;BYDAY=TU;BYMONTHDAY=2,3,4,5,6,7,8", "1996 11/5 2000 11/7 2004 11/2", 0 },
		{ "19970904T090000", "FREQ=MONTHLY;COUNT=3;BYDAY=TU,WE,TH;BYSETPOS=3", "1997 9/4 10/7 11/6", 1 },
		{ "19970929T090000", "FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-2", "1997 9/29 10/30 11/27 12/30 1998 1/29 2/26 3/30", 0 },
		{ "19970805T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=4;BYDAY=TU,SU;WKST=MO", "1997 8/5,10,19,24", 1 },
		{ "19970805T090000", "FREQ=WEEKLY;INTERVAL=2;COUNT=4;BYDAY=TU,SU;WKST=SU", "1997 8/5,17,19,31", 1 },
		{ "20070115T090000", "FREQ=MONTHLY;BYMONTHDAY=15,30;COUNT=5", "2007 1/15,30 2/15 3/15,30", 1 }
	};
	static const char *const strange[] = {
		"FREQ=HOURLY;INTERVAL=3;UNTIL=19970902T170000Z",
		"FREQ=MINUTELY;INTERVAL=15;COUNT=6",
		"FREQ=MINUTELY;INTERVAL=90;COUNT=4",
		"FREQ=DAILY;BYHOUR=9,10,11,12,13,14,15,16;BYMINUTE=0,20,40",
		"FREQ=MINUTELY;INTERVAL=20;BYHOUR=9,10,11,12,13,14,15,16"
	};
	static char names[400][CE_NAME_ROOM];
	static const char exdate[1][CE_NAME_ROOM] = { "19970902T090000" };
	const struct ce_zone *zone;
	struct ce_repeat repeat;
	struct ce_rule rule;
	struct ce_time clock;
	unsigned partly;
	size_t expected;
	size_t i;
	size_t j;
	size_t found;
	int all_day;
	int same;

	zone = ce_zone_named("America/New_York");
	CHECK(zone != NULL);
	for (i = 0; i < sizeof(examples) / sizeof(examples[0]); i++) {
		CHECK(ce_name_read(examples[i].start, &clock, &all_day) == 0);
		CHECK(ce_rule_read(examples[i].rule, &clock, 0, &rule) == 0);
		CHECK(rule.strange == 0);
		memset(&repeat, 0, sizeof(repeat));
		repeat.start = clock;
		repeat.zone = zone;
		repeat.rules = &rule;
		repeat.rule_count = 1;

		/* The Friday the 13th example removes its own start. */
		if (strstr(examples[i].rule, "BYMONTHDAY=13") != NULL && strstr(examples[i].rule, "BYDAY=FR") != NULL) {
			repeat.less = exdate;
			repeat.less_count = 1;
		}

		got.count = 0;
		CHECK(ce_repeat_each(&repeat, 0, INT64_C(1500000000), zone, take_turn, &got, &partly) == 0);
		expected = expected_read(examples[i].dates, names, 400);
		found = got.count;
		same = found >= expected;
		if (examples[i].finite != 0 && found != expected)
			same = 0;
		for (j = 0; same != 0 && j < expected; j++) {
			if (strcmp(got.turns[j].name, names[j]) != 0)
				same = 0;
		}
		if (same == 0)
			printf("example %zu (%s): %zu turns, expected %zu\n", i, examples[i].rule, found, expected);
		CHECK(same != 0);
	}

	/* The Friday 13th case above is the listed one; the others are strange. */
	{
		static const char *const friday = "FREQ=MONTHLY;BYDAY=FR;BYMONTHDAY=13";

		CHECK(ce_name_read("19970902T090000", &clock, &all_day) == 0);
		CHECK(ce_rule_read(friday, &clock, 0, &rule) == 0);
		memset(&repeat, 0, sizeof(repeat));
		repeat.start = clock;
		repeat.zone = zone;
		repeat.rules = &rule;
		repeat.rule_count = 1;
		repeat.less = exdate;
		repeat.less_count = 1;
		got.count = 0;
		CHECK(ce_repeat_each(&repeat, 0, INT64_C(975000000), zone, take_turn, &got, &partly) == 0);
		CHECK(got.count >= 5 && strcmp(got.turns[0].name, "19980213T090000") == 0);
		CHECK(strcmp(got.turns[3].name, "19990813T090000") == 0);
		CHECK(strcmp(got.turns[4].name, "20001013T090000") == 0);
	}

	for (i = 0; i < sizeof(strange) / sizeof(strange[0]); i++) {
		CHECK(ce_name_read("19970902T090000", &clock, &all_day) == 0);
		CHECK(ce_rule_read(strange[i], &clock, 0, &rule) == 0);
		CHECK(rule.strange == 1);
		memset(&repeat, 0, sizeof(repeat));
		repeat.start = clock;
		repeat.zone = zone;
		repeat.rules = &rule;
		repeat.rule_count = 1;
		got.count = 0;
		CHECK(ce_repeat_each(&repeat, 0, INT64_C(1500000000), zone, take_turn, &got, &partly) == 0);
		CHECK(got.count == 1 && partly == CE_PARTLY_STRANGE);
	}
}

/* A day of the slow counter: a civil date stepped one day at a time. */
struct civil {
	int year;
	int month;
	int day;
	int weekday;
	int yearday;
	int64_t number;
};

static int
slow_leap(int year)
{
	return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int
slow_length(int year, int month)
{
	static const int lengths[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	if (month == 2 && slow_leap(year))
		return 29;
	return lengths[month - 1];
}

static void
slow_step(struct civil *d)
{
	d->number++;
	d->weekday = (d->weekday + 1) % 7;
	d->day++;
	d->yearday++;
	if (d->day > slow_length(d->year, d->month)) {
		d->day = 1;
		d->month++;
		if (d->month > 12) {
			d->month = 1;
			d->year++;
			d->yearday = 1;
		}
	}
}

/* The fourth day of the week a day lies in names the week's year and number. */
static void
slow_week(const struct civil *d, int week_start, int *year, int *week)
{
	int64_t number;
	int y;
	int month;
	int month_day;

	number = d->number - (d->weekday - week_start + 7) % 7 + 3;
	ce_days_date(number, &y, &month, &month_day);
	*year = y;
	*week = (int)((number - ce_days(y, 1, 1)) / 7) + 1;
}

static int
slow_weeks_of(int year, int week_start)
{
	struct civil d;
	int64_t number;
	int y;
	int week;
	int i;

	number = ce_days(year, 12, 20);
	d.number = number;
	d.weekday = (int)(((number + 4) % 7 + 7) % 7);
	week = 0;
	for (i = 0; i < 20; i++) {
		int wy;
		int w;

		slow_week(&d, week_start, &wy, &w);
		if (wy == year && w > week)
			week = w;
		d.number++;
		d.weekday = (d.weekday + 1) % 7;
	}
	y = week;
	return y;
}

/* Tells whether the slow counter takes a day, not looking at the interval. */
static int
slow_match(const struct ce_rule *rule, const struct civil *d, const struct civil *start)
{
	unsigned i;
	int hit;
	int length;
	int year_length;
	int place;
	int total;
	int wy;
	int week;

	if (rule->months != 0 && (rule->months & (1U << d->month)) == 0)
		return 0;
	length = slow_length(d->year, d->month);
	year_length = slow_leap(d->year) ? 366 : 365;
	if (rule->week_count != 0) {
		slow_week(d, rule->week_start, &wy, &week);
		total = slow_weeks_of(wy, rule->week_start);
		hit = 0;
		for (i = 0; i < rule->week_count; i++)
			hit |= rule->weeks[i] == week || rule->weeks[i] == week - total - 1;
		if (!hit)
			return 0;
	}
	if (rule->year_day_count != 0) {
		hit = 0;
		for (i = 0; i < rule->year_day_count; i++)
			hit |= rule->year_days[i] == d->yearday || rule->year_days[i] == d->yearday - year_length - 1;
		if (!hit)
			return 0;
	}
	if (rule->month_day_count != 0) {
		hit = 0;
		for (i = 0; i < rule->month_day_count; i++)
			hit |= rule->month_days[i] == d->day || rule->month_days[i] == d->day - length - 1;
		if (!hit)
			return 0;
	}
	if (rule->day_count != 0) {
		hit = 0;
		place = d->day;
		total = length;
		if (rule->freq == CE_FREQ_YEARLY && rule->months == 0) {
			place = d->yearday;
			total = year_length;
		}
		for (i = 0; i < rule->day_count; i++) {
			if (rule->days[i].weekday != d->weekday)
				continue;
			hit |= rule->days[i].nth == 0 || rule->days[i].nth == (place - 1) / 7 + 1 || rule->days[i].nth == -((total - place) / 7 + 1);
		}
		if (!hit)
			return 0;
	}
	if (rule->year_day_count != 0 || rule->month_day_count != 0 || rule->day_count != 0)
		return 1;
	if (rule->freq == CE_FREQ_WEEKLY)
		return d->weekday == start->weekday;
	if (rule->freq == CE_FREQ_MONTHLY)
		return d->day == start->day;
	if (rule->freq == CE_FREQ_YEARLY) {
		if (rule->week_count != 0)
			return d->weekday == start->weekday;
		if (d->day != start->day)
			return 0;
		if (rule->months == 0 && d->month != start->month)
			return 0;
	}
	return 1;
}

/* The period a day belongs to, counted from the start's period. */
static int64_t
slow_period(const struct ce_rule *rule, const struct civil *d, const struct civil *start)
{
	int wy;
	int week;
	int start_wy;

	switch (rule->freq) {
	case CE_FREQ_DAILY:
		return d->number - start->number;
	case CE_FREQ_WEEKLY:
		return ((d->number - (d->weekday - rule->week_start + 7) % 7) -
			(start->number - (start->weekday - rule->week_start + 7) % 7)) / 7;
	case CE_FREQ_MONTHLY:
		return (d->year * 12 + d->month) - (start->year * 12 + start->month);
	default:
		if (rule->week_count != 0) {
			slow_week(d, rule->week_start, &wy, &week);
			slow_week(start, rule->week_start, &start_wy, &week);
			return wy - start_wy;
		}
		return d->year - start->year;
	}
}

/*
 * The slow counter: every day of a long span is looked at, gathered by
 * period, cut by BYSETPOS, and counted.
 */
static size_t
slow_list(const struct ce_rule *rule, const struct ce_time *clock, int64_t last, int64_t *days, size_t room)
{
	static int64_t set[800];
	struct civil d;
	struct civil start;
	int64_t period;
	int64_t current;
	int64_t until;
	size_t set_count;
	size_t count;
	size_t i;
	unsigned given;
	unsigned p;
	int flush;
	int done;
	int picked;
	int y;
	int m;
	int n;

	start.year = clock->year;
	start.month = clock->month;
	start.day = clock->day;
	start.number = ce_days(clock->year, clock->month, clock->day);
	start.weekday = (int)(((start.number + 4) % 7 + 7) % 7);
	start.yearday = (int)(start.number - ce_days(clock->year, 1, 1)) + 1;
	d.number = start.number - 800;
	ce_days_date(d.number, &y, &m, &n);
	d.year = y;
	d.month = m;
	d.day = n;
	d.weekday = (int)(((d.number + 4) % 7 + 7) % 7);
	d.yearday = (int)(d.number - ce_days(y, 1, 1)) + 1;

	until = INT64_MAX;
	if (rule->has_until != 0)
		until = ce_days(rule->until.year, rule->until.month, rule->until.day);

	days[0] = start.number;
	count = 1;
	given = 1;
	set_count = 0;
	current = INT64_MIN;
	done = 0;
	while (done == 0 && d.number <= last + 400) {
		period = slow_period(rule, &d, &start);
		flush = period != current;
		if (flush != 0) {
			/* Gives the set of the period that just ended. */
			for (i = 0; i < set_count && done == 0; i++) {
				picked = rule->position_count == 0;
				for (p = 0; p < rule->position_count; p++) {
					if (rule->positions[p] == (int)i + 1 || rule->positions[p] == (int)i - (int)set_count)
						picked = 1;
				}
				if (picked == 0 || set[i] <= start.number)
					continue;
				if (set[i] > until || (rule->count != 0 && given >= rule->count) || set[i] > last) {
					done = 1;
					break;
				}
				if (count < room)
					days[count++] = set[i];
				given++;
			}
			set_count = 0;
			current = period;
		}
		if (period >= 0 && period % rule->interval == 0 && slow_match(rule, &d, &start) && set_count < 800)
			set[set_count++] = d.number;
		slow_step(&d);
	}

	return count;
}

static uint32_t random_state = 20261;

static unsigned
random_below(unsigned limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % limit;
}

/* Builds a rule text that is inside what the library understands. */
static void
random_rule(char *text, size_t room)
{
	static const char *const days[7] = { "SU", "MO", "TU", "WE", "TH", "FR", "SA" };
	static const char *const freqs[4] = { "DAILY", "WEEKLY", "MONTHLY", "YEARLY" };
	unsigned freq;
	unsigned i;
	unsigned n;
	size_t used;
	int weekno;
	int any;

	freq = random_below(4);
	used = (size_t)snprintf(text, room, "FREQ=%s", freqs[freq]);
	any = 0;
	weekno = 0;
	if (random_below(3) == 0)
		used += (size_t)snprintf(text + used, room - used, ";INTERVAL=%u", 1 + random_below(4));
	if (random_below(4) == 0)
		used += (size_t)snprintf(text + used, room - used, ";COUNT=%u", 1 + random_below(20));
	else if (random_below(3) == 0)
		used += (size_t)snprintf(text + used, room - used, ";UNTIL=%04u%02u%02u", 2010 + random_below(10), 1 + random_below(12), 1 + random_below(28));
	if (random_below(4) == 0)
		used += (size_t)snprintf(text + used, room - used, ";WKST=%s", days[random_below(7)]);
	if (random_below(3) == 0) {
		used += (size_t)snprintf(text + used, room - used, ";BYMONTH=%u,%u", 1 + random_below(12), 1 + random_below(12));
		any = 1;
	}
	if (freq == 3 && random_below(5) == 0) {
		used += (size_t)snprintf(text + used, room - used, ";BYWEEKNO=%d", random_below(2) ? (int)(1 + random_below(53)) : -(int)(1 + random_below(5)));
		weekno = 1;
		any = 1;
	}
	if (freq == 3 && random_below(5) == 0) {
		used += (size_t)snprintf(text + used, room - used, ";BYYEARDAY=%u,-%u", 1 + random_below(366), 1 + random_below(30));
		any = 1;
	}
	if (freq != 1 && random_below(3) == 0) {
		used += (size_t)snprintf(text + used, room - used, ";BYMONTHDAY=%u,-%u", 1 + random_below(31), 1 + random_below(10));
		any = 1;
	}
	if (random_below(3) == 0) {
		n = 1 + random_below(3);
		for (i = 0; i < n; i++) {
			used += (size_t)snprintf(text + used, room - used, "%s", i == 0 ? ";BYDAY=" : ",");
			if (freq >= 2 && !weekno && random_below(2) == 0)
				used += (size_t)snprintf(text + used, room - used, "%s%u", random_below(2) ? "-" : "", 1 + random_below(5));
			used += (size_t)snprintf(text + used, room - used, "%s", days[random_below(7)]);
		}
		any = 1;
	}
	if (any && random_below(4) == 0)
		used += (size_t)snprintf(text + used, room - used, ";BYSETPOS=%s%u", random_below(2) ? "-" : "", 1 + random_below(5));
	(void)used;
}

/* Compares the library with the slow counter over random rules and ranges. */
static void
test_random(void)
{
	static int64_t days[TURN_ROOM];
	struct ce_repeat repeat;
	struct ce_rule rule;
	struct ce_time clock;
	char text[512];
	char written[512];
	struct ce_rule again;
	unsigned partly;
	unsigned done;
	int64_t first;
	int64_t last;
	int64_t from;
	int64_t to;
	size_t expected;
	size_t wanted;
	size_t i;
	unsigned range;
	int bad;
	int failed;

	failed = 0;
	for (done = 0; done < 1500; done++) {
		random_rule(text, sizeof(text));
		memset(&clock, 0, sizeof(clock));
		ce_days_date(ce_days(2005, 1, 1) + random_below(2000), &clock.year, &clock.month, &clock.day);
		clock.hour = 9;
		if (ce_rule_read(text, &clock, 0, &rule) != 0 || rule.strange != 0) {
			printf("random rule not read: %s\n", text);
			failed++;
			continue;
		}
		CHECK(ce_rule_write(&rule, written, sizeof(written)) == 0);
		CHECK(ce_rule_read(written, &clock, 0, &again) == 0);
		CHECK(memcmp(&rule, &again, sizeof(rule)) == 0);

		memset(&repeat, 0, sizeof(repeat));
		repeat.start = clock;
		repeat.zone = ce_zone_utc();
		repeat.rules = &rule;
		repeat.rule_count = 1;
		first = ce_days(clock.year, clock.month, clock.day);
		last = first + 2500;
		expected = slow_list(&rule, &clock, last, days, TURN_ROOM);

		/* The whole span and two parts of it. */
		for (range = 0; range < 3; range++) {
			from = first - 100;
			to = last;
			if (range != 0) {
				from = first + random_below(2000);
				to = from + 1 + random_below(400);
			}
			got.count = 0;
			CHECK(ce_repeat_each(&repeat, from * 86400, to * 86400, ce_zone_utc(), take_turn, &got, &partly) == 0);
			wanted = 0;
			bad = 0;
			for (i = 0; i < expected; i++) {
				int64_t instant;

				instant = days[i] * 86400 + 9 * 3600;
				if (instant < from * 86400 || instant >= to * 86400)
					continue;
				if (wanted >= got.count || got.turns[wanted].instant != instant)
					bad = 1;
				wanted++;
			}
			if (wanted != got.count)
				bad = 1;
			if (bad != 0) {
				printf("random differs: %s start %04d%02d%02d range %u: %zu against %zu\n", text, clock.year, clock.month, clock.day, range, got.count, wanted);
				failed++;
				break;
			}
		}
		if (failed > 5)
			break;
	}
	CHECK(failed == 0);
}

/* Lists a series over a range and returns how many turns there are. */
static size_t
list_between(
	const struct ce_repeat *repeat,
	int64_t from,
	int64_t to,
	const struct ce_zone *shown)
{
	unsigned partly;

	got.count = 0;
	CHECK(ce_repeat_each(repeat, from, to, shown, take_turn, &got, &partly) == 0);
	return got.count;
}

/* Sets up a series of one rule read from text. */
static void
series(
	struct ce_repeat *repeat,
	struct ce_rule *rule,
	const char *start,
	const char *text,
	const struct ce_zone *zone)
{
	int all_day;

	memset(repeat, 0, sizeof(*repeat));
	CHECK(ce_name_read(start, &repeat->start, &all_day) == 0);
	CHECK(ce_rule_read(text, &repeat->start, all_day, rule) == 0);
	repeat->all_day = all_day;
	repeat->zone = zone;
	repeat->rules = rule;
	repeat->rule_count = 1;
}

/* Daylight saving, UNTIL in its five forms and the limits. */
static void
test_edges(void)
{
	const struct ce_zone *newyork;
	const struct ce_zone *tokyo;
	struct ce_repeat repeat;
	struct ce_rule rule;
	struct ce_time more[1];
	clock_t began;
	unsigned partly;
	size_t n;

	newyork = ce_zone_named("America/New_York");
	tokyo = ce_zone_named("Asia/Tokyo");

	/* 02:30 does not exist on the March Sunday and is not counted. */
	series(&repeat, &rule, "20260307T023000", "FREQ=DAILY;COUNT=3", newyork);
	n = list_between(&repeat, 0, INT64_C(4000000000), newyork);
	CHECK(n == 3);
	CHECK(strcmp(got.turns[1].name, "20260309T023000") == 0);
	CHECK(strcmp(got.turns[2].name, "20260310T023000") == 0);

	/* 01:30 happens twice in November; the earlier is taken. */
	series(&repeat, &rule, "20261031T013000", "FREQ=DAILY;COUNT=2", newyork);
	n = list_between(&repeat, 0, INT64_C(4000000000), newyork);
	CHECK(n == 2 && got.turns[1].instant == INT64_C(1793511000));

	/* Tokyo has no change; an all-day turn starts at midnight where shown. */
	series(&repeat, &rule, "20260307T023000", "FREQ=DAILY;COUNT=2", tokyo);
	n = list_between(&repeat, 0, INT64_C(4000000000), tokyo);
	CHECK(n == 2 && got.turns[1].instant - got.turns[0].instant == 86400);
	series(&repeat, &rule, "20260101", "FREQ=DAILY;COUNT=2", NULL);
	n = list_between(&repeat, 0, INT64_C(4000000000), tokyo);
	CHECK(n == 2 && got.turns[0].instant == ce_days(2026, 1, 1) * 86400 - 9 * 3600);

	/* All day with a date: inclusive. */
	series(&repeat, &rule, "20260101", "FREQ=DAILY;UNTIL=20260103", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	/* All day with a time: only the date part counts. */
	series(&repeat, &rule, "20260101", "FREQ=DAILY;UNTIL=20260103T000000Z", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	/* Timed with a date: to the end of that day. */
	series(&repeat, &rule, "20260101T233000", "FREQ=DAILY;UNTIL=20260103", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	/* Timed with a local time: by the zone's clock. */
	series(&repeat, &rule, "20260101T100000", "FREQ=DAILY;UNTIL=20260103T100000", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	series(&repeat, &rule, "20260101T100000", "FREQ=DAILY;UNTIL=20260103T095959", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 2);
	/* Timed with Z: by the moment (10:00 Tokyo is 01:00Z). */
	series(&repeat, &rule, "20260101T100000", "FREQ=DAILY;UNTIL=20260103T010000Z", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	series(&repeat, &rule, "20260101T100000", "FREQ=DAILY;UNTIL=20260103T005959Z", tokyo);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 2);

	/* A NULL zone is the system zone. */
	setenv("TZ", "Asia/Tokyo", 1);
	ce_zone_system_again();
	series(&repeat, &rule, "20260101T100000", "FREQ=DAILY;UNTIL=20260103T010000Z", NULL);
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), NULL) == 3);
	setenv("TZ", "America/New_York", 1);
	ce_zone_system_again();
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), NULL) == 2);

	/* RDATE that repeats a rule turn is given once, and added dates come in order. */
	series(&repeat, &rule, "20260106T100000", "FREQ=WEEKLY;COUNT=3", tokyo);
	memset(more, 0, sizeof(more));
	more[0].year = 2026;
	more[0].month = 1;
	more[0].day = 13;
	more[0].hour = 10;
	repeat.more = more;
	repeat.more_count = 1;
	CHECK(list_between(&repeat, 0, INT64_C(4000000000), tokyo) == 3);
	more[0].day = 9;
	n = list_between(&repeat, 0, INT64_C(4000000000), tokyo);
	CHECK(n == 4 && strcmp(got.turns[1].name, "20260109T100000") == 0);

	/* A rule that never comes ends quickly. */
	series(&repeat, &rule, "20260101T100000", "FREQ=YEARLY;BYMONTH=2;BYMONTHDAY=30", tokyo);
	began = clock();
	CHECK(list_between(&repeat, 0, INT64_C(200000000000), tokyo) == 1);
	printf("never-coming rule: %ld ms\n", (long)((clock() - began) * 1000 / CLOCKS_PER_SEC));

	/* The turn limit is reported. */
	series(&repeat, &rule, "20000101T100000", "FREQ=DAILY", tokyo);
	got.count = 0;
	CHECK(ce_repeat_each(&repeat, 0, INT64_C(200000000000), tokyo, take_turn, &got, &partly) == 0);
	CHECK(partly == CE_PARTLY_LIMIT);

	/* A range far from the start skips to it and keeps the interval's phase. */
	series(&repeat, &rule, "20000103T100000", "FREQ=WEEKLY;INTERVAL=3", tokyo);
	n = list_between(&repeat, ce_days(2040, 1, 1) * 86400, ce_days(2040, 3, 1) * 86400, tokyo);
	CHECK(n >= 2 && n <= 3);
	CHECK((ce_days(2040, 1, 1) <= ce_days(2000, 1, 3) + (got.turns[0].instant / 86400 - ce_days(2000, 1, 3))));
	CHECK((got.turns[0].instant / 86400 - ce_days(2000, 1, 3)) % 21 == 0);
}

/* The turn before a turn and the count before it. */
static void
test_parting(void)
{
	static const char less[1][CE_NAME_ROOM] = { "20260113T100000" };
	const struct ce_zone *tokyo;
	struct ce_repeat repeat;
	struct ce_rule rules[2];
	struct ce_turn turn;
	struct ce_time more[1];
	unsigned count;

	tokyo = ce_zone_named("Asia/Tokyo");

	/* A changed or removed second turn is still the turn before the third. */
	series(&repeat, &rules[0], "20260106T100000", "FREQ=WEEKLY;COUNT=5", tokyo);
	repeat.less = less;
	repeat.less_count = 1;
	CHECK(ce_repeat_before(&repeat, "20260120T100000", &turn) == 0);
	CHECK(strcmp(turn.name, "20260113T100000") == 0);
	CHECK(ce_repeat_count_before(&repeat, "20260120T100000", &count) == 0 && count == 2);
	CHECK(ce_repeat_before(&repeat, "20260113T100000", &turn) == 0);
	CHECK(strcmp(turn.name, "20260106T100000") == 0);
	CHECK(ce_repeat_before(&repeat, "20260106T100000", &turn) == ENOENT);

	/* An added date is a turn to step back to, but is not counted. */
	memset(more, 0, sizeof(more));
	more[0].year = 2026;
	more[0].month = 1;
	more[0].day = 16;
	more[0].hour = 10;
	repeat.more = more;
	repeat.more_count = 1;
	CHECK(ce_repeat_before(&repeat, "20260120T100000", &turn) == 0);
	CHECK(strcmp(turn.name, "20260116T100000") == 0);
	CHECK(ce_repeat_count_before(&repeat, "20260120T100000", &count) == 0 && count == 2);

	rules[1] = rules[0];
	repeat.rule_count = 2;
	CHECK(ce_repeat_count_before(&repeat, "20260120T100000", &count) == ENOTSUP);

	CHECK(ce_name_of(&repeat.start, 0, turn.name) == 0 && strcmp(turn.name, "20260106T100000") == 0);
	CHECK(ce_name_of(&repeat.start, 1, turn.name) == 0 && strcmp(turn.name, "20260106") == 0);
}

/* Rule texts: broken ones, strange ones and ones that are written back. */
static void
test_texts(void)
{
	static const char *const not_rules[] = {
		"", ";", "FREQ", "FREQ=", "FREQ=NEVER", "COUNT=3", "=DAILY", "BYDAY=MO", "FREQ=DAILY;=3", "FREQ=DAILY;COUNT", "FREQ DAILY"
	};
	static const char *const strange[] = {
		"FREQ=DAILY;COUNT=0", "FREQ=DAILY;COUNT=3;UNTIL=20260101", "FREQ=DAILY;INTERVAL=0", "FREQ=DAILY;INTERVAL=10000",
		"FREQ=DAILY;BYMONTH=13", "FREQ=DAILY;BYMONTH=-1", "FREQ=WEEKLY;BYMONTHDAY=1", "FREQ=WEEKLY;BYDAY=1MO",
		"FREQ=DAILY;BYYEARDAY=1", "FREQ=MONTHLY;BYWEEKNO=2", "FREQ=YEARLY;BYWEEKNO=2;BYDAY=1MO", "FREQ=DAILY;BYSETPOS=1",
		"FREQ=DAILY;RSCALE=GREGORIAN", "FREQ=DAILY;FREQ=DAILY", "FREQ=DAILY;UNTIL=2026", "FREQ=DAILY;WKST=XX",
		"FREQ=DAILY;BYDAY=XX", "FREQ=DAILY;BYHOUR=10", "FREQ=DAILY;COUNT=99999999999", "FREQ=DAILY;BYMONTHDAY=1,,2"
	};
	static const char alphabet[] = "FREQ=DAILYWKMONTHUNTILCOUNTBYSETPOS;,-+0123456789TZ ";
	struct ce_rule rule;
	struct ce_time start;
	char text[256];
	char written[256];
	size_t i;
	size_t length;
	unsigned round;
	int error;

	memset(&start, 0, sizeof(start));
	start.year = 2026;
	start.month = 1;
	start.day = 1;
	start.hour = 9;
	for (i = 0; i < sizeof(not_rules) / sizeof(not_rules[0]); i++) {
		error = ce_rule_read(not_rules[i], &start, 0, &rule);
		if (error != EINVAL)
			printf("not refused: \"%s\"\n", not_rules[i]);
		CHECK(error == EINVAL);
	}
	for (i = 0; i < sizeof(strange) / sizeof(strange[0]); i++) {
		error = ce_rule_read(strange[i], &start, 0, &rule);
		if (error != 0 || rule.strange == 0)
			printf("not strange: \"%s\"\n", strange[i]);
		CHECK(error == 0 && rule.strange != 0);
		CHECK(ce_rule_write(&rule, written, sizeof(written)) == EINVAL);
	}

	CHECK(ce_rule_read("freq=daily;byhour=9;byminute=0;bysecond=0", &start, 0, &rule) == 0 && rule.strange == 0);
	CHECK(ce_rule_write(&rule, written, sizeof(written)) == 0 && strcmp(written, "FREQ=DAILY") == 0);
	CHECK(ce_rule_read("FREQ=MONTHLY;BYSETPOS=-1;BYDAY=MO,FR;INTERVAL=2;COUNT=4", &start, 0, &rule) == 0);
	CHECK(ce_rule_write(&rule, written, sizeof(written)) == 0);
	CHECK(strcmp(written, "FREQ=MONTHLY;COUNT=4;INTERVAL=2;BYDAY=MO,FR;BYSETPOS=-1") == 0);
	CHECK(ce_rule_write(&rule, written, 10) == EMSGSIZE);

	/* Random one-byte changes are read or refused without a fault. */
	snprintf(text, sizeof(text), "FREQ=YEARLY;INTERVAL=2;BYMONTH=1;BYDAY=-1SU,2MO;BYSETPOS=1;WKST=SU;UNTIL=20300101T000000Z");
	length = strlen(text);
	for (round = 0; round < 5000; round++) {
		char changed[256];

		memcpy(changed, text, length + 1);
		changed[random_below((unsigned)length)] = alphabet[random_below(sizeof(alphabet) - 1)];
		error = ce_rule_read(changed, &start, 0, &rule);
		if (error == 0 && rule.strange == 0)
			CHECK(ce_rule_write(&rule, written, sizeof(written)) == 0);
	}
}

int
main(void)
{
	test_rfc();
	test_random();
	test_edges();
	test_parting();
	test_texts();

	if (test_failures != 0) {
		printf("calendar-recur: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("calendar-recur: PASS\n");
	return 0;
}
