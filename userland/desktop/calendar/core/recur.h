/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's recurrence rules (recur.c).
 *
 * Reads and writes an RFC 5545 RRULE value, and lists the turns of one series
 * (DTSTART, the rules, RDATE, minus the names not to give) over a range of
 * time.  Depends only on zone.h and the C library.
 */

#ifndef CALENDAR_CORE_RECUR_H
#define CALENDAR_CORE_RECUR_H

#include "zone.h"

#include <stddef.h>
#include <stdint.h>

/* How often a rule repeats.  Hours and finer are not understood. */
#define CE_FREQ_DAILY 1U
#define CE_FREQ_WEEKLY 2U
#define CE_FREQ_MONTHLY 3U
#define CE_FREQ_YEARLY 4U

/* Room of a turn's name, with its end. */
#define CE_NAME_ROOM 20

/* Why a series was not listed in full. */
#define CE_PARTLY_STRANGE 1U
#define CE_PARTLY_LIMIT 2U

/* The most turns ce_repeat_each gives, and the most days it examines. */
#define CE_TURN_MAX 10000U
#define CE_CANDIDATE_MAX 200000U

/* One day of BYDAY: nth 0 means every such weekday; weekday 0 is Sunday. */
struct ce_by_day {
	int nth;
	int weekday;
};

/*
 * One RRULE value, taken apart.
 *
 * A strange rule holds something that is not understood; only the first turn
 * of its series is shown, and it is never written back from this form.
 */
struct ce_rule {
	unsigned freq;
	unsigned interval;
	unsigned count;
	int has_until;
	struct ce_time until;
	int until_utc;
	int until_day;
	int week_start;
	unsigned months;
	int8_t weeks[106];
	unsigned week_count;
	int16_t year_days[64];
	unsigned year_day_count;
	int8_t month_days[62];
	unsigned month_day_count;
	struct ce_by_day days[64];
	unsigned day_count;
	int16_t positions[64];
	unsigned position_count;
	unsigned strange;
};

/*
 * One series as the lister needs it.  The arrays are borrowed for the call;
 * a NULL zone means the system zone.
 */
struct ce_repeat {
	struct ce_time start;
	int all_day;
	const struct ce_zone *zone;
	const struct ce_rule *rules;
	size_t rule_count;
	const struct ce_time *more;
	size_t more_count;
	const char (*less)[CE_NAME_ROOM];
	size_t less_count;
};

/* One turn of a series: its name, its clock and its moment. */
struct ce_turn {
	char name[CE_NAME_ROOM];
	struct ce_time clock;
	int64_t instant;
};

int ce_rule_read(const char *value, const struct ce_time *start, int all_day, struct ce_rule *rule);
int ce_rule_write(const struct ce_rule *rule, char *text, size_t room);
int ce_repeat_each(const struct ce_repeat *repeat, int64_t from, int64_t to, const struct ce_zone *shown, int (*each)(void *context, const struct ce_turn *turn), void *context, unsigned *partly);
int ce_repeat_before(const struct ce_repeat *repeat, const char *name, struct ce_turn *turn);
int ce_repeat_count_before(const struct ce_repeat *repeat, const char *name, unsigned *count);
int ce_name_of(const struct ce_time *clock, int all_day, char name[CE_NAME_ROOM]);
int ce_name_read(const char *name, struct ce_time *clock, int *all_day);

#endif
