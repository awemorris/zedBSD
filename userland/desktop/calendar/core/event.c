/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's events and series (event.h): copying and releasing them,
 * listing the turns of a group over a range, and the three reaches of a
 * change and a removal.
 *
 * A change never touches the group it is given: it works on a copy.  A change
 * to "all" moves every clock the series keeps (UNTIL, added and removed
 * dates, the names of changed turns) by the same distance as the start, and a
 * change to "this and later" cuts the series in two and then changes the
 * later part as a whole series.
 */

#include "event.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Seconds in a day, and the longest an event lasts. */
#define CE_DAY_SECONDS 86400
#define CE_LENGTH_DAYS 400

/* A name later than every turn, for asking which turn comes last. */
#define CE_NAME_AFTER_ALL "99991231T235959"
#define CE_NAME_AFTER_ALL_DAYS "99991231"

/* One turn that overlaps the range, waiting to be given in order. */
struct ce_hit {
	int64_t start;
	int64_t end;
	const struct ce_event *event;
	struct ce_turn turn;
};

/* The turns gathered for one listing. */
struct ce_hits {
	struct ce_hit *items;
	size_t count;
	size_t room;
	int64_t from;
	int64_t to;
	int64_t length;
	const struct ce_zone *shown;
	const struct ce_event *master;
	int error;
};

/* A search for one name among the turns of a series. */
struct ce_search {
	const char *name;
	int found;
};

/* How every clock of a series moves when its start moves. */
struct ce_shift {
	int64_t days;
	int64_t seconds;
	int old_all_day;
	int new_all_day;
	int new_hour;
	int new_minute;
	int new_second;
};

static int ce_texts_same(const char *a, const char *b);
static int ce_text_copy(char **to, const char *from);
static const char *ce_text_of(const char *text);
static int ce_group_series(const struct ce_group *group);
static int64_t ce_event_length(const struct ce_event *event);
static void ce_event_set_length(struct ce_event *event, int64_t length, const struct ce_when *end_like);
static void ce_group_repeat(const struct ce_group *group, const struct ce_zone *floating, struct ce_repeat *repeat);
static int ce_search_turn(void *context, const struct ce_turn *turn);
static int ce_series_has(const struct ce_group *group, const char *name, int with_dates);
static int ce_hit_add(struct ce_hits *hits, const struct ce_event *event, const struct ce_turn *turn, int64_t start, int64_t end);
static int ce_hit_event(struct ce_hits *hits, const struct ce_event *event);
static int ce_hit_turn(void *context, const struct ce_turn *turn);
static int ce_hit_compare(const void *left, const void *right);
static long ce_change_find(const struct ce_group *group, const char *name);
static void ce_change_drop(struct ce_group *group, size_t index);
static void ce_gone_drop(struct ce_group *group, size_t index);
static long ce_turn_find(const struct ce_group *group, const char *name);
static void ce_turn_drop(struct ce_group *group, size_t index);
static void ce_turns_clear(struct ce_group *group);
static int ce_change_turn(struct ce_group *group, const char *name);
static int ce_change_append(struct ce_group *group, struct ce_event *event);
static int ce_gone_append(struct ce_group *group, const char *name);
static int ce_event_edit(struct ce_event *event, const struct ce_edit *edit);
static void ce_shift_clock(const struct ce_shift *shift, struct ce_time *clock);
static int ce_shift_name(const struct ce_shift *shift, char name[CE_NAME_ROOM]);
static void ce_until_align(struct ce_rule *rule, const struct ce_event *master);
static int ce_rule_text_again(struct ce_group *group, size_t index);
static void ce_rule_follow(struct ce_rule *rule, const struct ce_time *start);
static int ce_until_shift(struct ce_group *group, const struct ce_group *old, size_t index, const struct ce_shift *shift);
static int ce_until_period(struct ce_group *group, const struct ce_group *old, size_t index);
static int ce_move_series(struct ce_group *group, const struct ce_group *old, const struct ce_edit *edit, const struct ce_shift *shift, int moved);
static int ce_rule_replace(struct ce_group *group, const char *text, unsigned *lost_changed, unsigned *lost_gone);
static void ce_drop_strays(struct ce_group *group, unsigned *lost_changed, unsigned *lost_gone);
static int ce_change_all(struct ce_group *group, const char *name, const struct ce_edit *edit, unsigned *lost_changed, unsigned *lost_gone);
static int ce_change_one(struct ce_group *group, const char *name, const struct ce_edit *edit);
static void ce_cut_names(struct ce_group *group, const char *name, int keep_before);
static int ce_change_later(const struct ce_group *group, const char *name, const struct ce_edit *edit, const char *new_uid, struct ce_group **kept, struct ce_group **made, unsigned *lost_changed, unsigned *lost_gone);
static int ce_change_group(const struct ce_group *group, unsigned reach, const char *name, const struct ce_edit *edit, const char *new_uid, struct ce_group **kept, struct ce_group **made, unsigned *lost_changed, unsigned *lost_gone);
static int ce_event_same(const struct ce_event *a, const struct ce_event *b);

/*
 * Makes an empty event.  Returns NULL when there is no memory.
 */
struct ce_event *
ce_event_new(void)
{
	struct ce_event *event;

	event = calloc(1, sizeof(*event));
	if (event == NULL)
		return NULL;
	event->start.instant = CE_NO_INSTANT;
	event->end.instant = CE_NO_INSTANT;

	/* Succeeded: the empty event. */
	return event;
}

/*
 * Copies an event with all its texts.
 */
int
ce_event_copy(
	const struct ce_event *from,
	struct ce_event **event)
{
	struct ce_event *copy;
	size_t i;
	int error;

	/* Refuses missing arguments. */
	if (event == NULL)
		return EINVAL;
	*event = NULL;
	if (from == NULL)
		return EINVAL;

	copy = malloc(sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	*copy = *from;
	copy->id = NULL;
	copy->etag = NULL;
	copy->uid = NULL;
	copy->copied_from = NULL;
	copy->title = NULL;
	copy->place = NULL;
	copy->notes = NULL;
	copy->link = NULL;
	copy->people = NULL;
	copy->person_count = 0;

	/* Copies every text; any failure releases the half made copy. */
	error = ce_text_copy(&copy->id, from->id);
	if (error == 0)
		error = ce_text_copy(&copy->etag, from->etag);
	if (error == 0)
		error = ce_text_copy(&copy->uid, from->uid);
	if (error == 0)
		error = ce_text_copy(&copy->copied_from, from->copied_from);
	if (error == 0)
		error = ce_text_copy(&copy->title, from->title);
	if (error == 0)
		error = ce_text_copy(&copy->place, from->place);
	if (error == 0)
		error = ce_text_copy(&copy->notes, from->notes);
	if (error == 0)
		error = ce_text_copy(&copy->link, from->link);
	if (error == 0 && from->person_count != 0) {
		copy->people = calloc(from->person_count, sizeof(*copy->people));
		if (copy->people == NULL)
			error = ENOMEM;
	}
	for (i = 0; error == 0 && i < from->person_count; i++) {
		copy->people[i] = from->people[i];
		copy->people[i].name = NULL;
		copy->people[i].mail = NULL;
		copy->person_count = i + 1;
		error = ce_text_copy(&copy->people[i].name, from->people[i].name);
		if (error == 0)
			error = ce_text_copy(&copy->people[i].mail, from->people[i].mail);
	}

	if (error != 0) {
		ce_event_free(copy);
		return error;
	}

	/* Succeeded: the copy is the caller's. */
	*event = copy;
	return 0;
}

/*
 * Releases an event and its texts.
 */
void
ce_event_free(
	struct ce_event *event)
{
	size_t i;

	if (event == NULL)
		return;

	for (i = 0; i < event->person_count; i++) {
		free(event->people[i].name);
		free(event->people[i].mail);
	}
	free(event->people);
	free(event->id);
	free(event->etag);
	free(event->uid);
	free(event->copied_from);
	free(event->title);
	free(event->place);
	free(event->notes);
	free(event->link);
	free(event);
}

/*
 * Replaces one text field of an event with a copy of another text.
 */
int
ce_event_text(
	char **field,
	const char *text)
{
	char *copy;
	int error;

	copy = NULL;
	error = ce_text_copy(&copy, text);
	if (error != 0)
		return error;

	free(*field);
	*field = copy;

	/* Succeeded: the field holds the copy. */
	return 0;
}

/*
 * Gives a turn the service spread what the master of its series says: the
 * title, the place, the link, the alarms and how the time shows.  The notes
 * and the people stay with the master, which is where to read them; the
 * turns of a series can be many.
 */
int
ce_event_follow(
	struct ce_event *turn,
	const struct ce_event *master)
{
	unsigned replaced;
	unsigned added;
	int error;

	/* Refuses missing arguments. */
	if (turn == NULL || master == NULL)
		return EINVAL;

	/* The texts every turn shares with the series. */
	error = ce_event_text(&turn->title, master->title);
	if (error != 0)
		return error;
	error = ce_event_text(&turn->place, master->place);
	if (error != 0)
		return error;
	error = ce_event_text(&turn->link, master->link);
	if (error != 0)
		return error;

	/* The alarms and how the time shows. */
	memcpy(turn->alarms, master->alarms, sizeof(turn->alarms));
	turn->alarm_count = master->alarm_count;
	turn->show = master->show;

	/* The series decides the alarm and privacy marks; what it tells is only added. */
	replaced = CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_ALARM_UNWRITTEN | CE_PRIVATE;
	added = CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM;
	turn->marks &= ~replaced;
	turn->marks |= master->marks & (replaced | added);
	turn->more |= master->more;

	/* A turn that says nothing of its own takes what the series says. */
	if (turn->can == 0U)
		turn->can = master->can;
	if (turn->answer == CE_ANSWER_NONE)
		turn->answer = master->answer;

	/* Succeeded: the turn follows the series. */
	return 0;
}

/*
 * Makes an empty group with an empty master.  Returns NULL when there is no
 * memory.
 */
struct ce_group *
ce_group_new(void)
{
	struct ce_group *group;

	group = calloc(1, sizeof(*group));
	if (group == NULL)
		return NULL;
	group->master = ce_event_new();
	if (group->master == NULL) {
		free(group);
		return NULL;
	}

	/* Succeeded: the empty group. */
	return group;
}

/*
 * Copies a group.  The zones of the file are shared and counted.
 */
int
ce_group_copy(
	const struct ce_group *from,
	struct ce_group **group)
{
	struct ce_group *copy;
	size_t i;
	int error;

	/* Refuses missing arguments. */
	if (group == NULL)
		return EINVAL;
	*group = NULL;
	if (from == NULL || from->master == NULL)
		return EINVAL;

	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	copy->spread = from->spread;
	copy->partly = from->partly;
	copy->memo = from->memo;
	copy->zones = from->zones;
	if (copy->zones != NULL)
		copy->zones->holders++;

	error = ce_event_copy(from->master, &copy->master);
	for (i = 0; error == 0 && i < from->rule_count; i++) {
		copy->rules[i] = from->rules[i];
		error = ce_text_copy(&copy->rule_text[i], from->rule_text[i]);
		copy->rule_count = i + 1;
	}
	if (error == 0 && from->date_count != 0) {
		copy->dates = malloc(from->date_count * sizeof(*copy->dates));
		if (copy->dates == NULL) {
			error = ENOMEM;
		} else {
			memcpy(copy->dates, from->dates, from->date_count * sizeof(*copy->dates));
			copy->date_count = from->date_count;
		}
	}
	if (error == 0 && from->gone_count != 0) {
		copy->gone = malloc(from->gone_count * sizeof(*copy->gone));
		copy->gone_source = calloc(from->gone_count, sizeof(*copy->gone_source));
		if (copy->gone == NULL || copy->gone_source == NULL) {
			error = ENOMEM;
		} else {
			memcpy(copy->gone, from->gone, from->gone_count * sizeof(*copy->gone));
			if (from->gone_source != NULL)
				memcpy(copy->gone_source, from->gone_source, from->gone_count * sizeof(*copy->gone_source));
			copy->gone_count = from->gone_count;
		}
	}
	if (error == 0 && from->change_count != 0) {
		copy->changes = calloc(from->change_count, sizeof(*copy->changes));
		if (copy->changes == NULL)
			error = ENOMEM;
	}
	for (i = 0; error == 0 && i < from->change_count; i++) {
		error = ce_event_copy(from->changes[i], &copy->changes[i]);
		if (error == 0)
			copy->change_count = i + 1;
	}
	if (error == 0 && from->turn_count != 0) {
		copy->turns = calloc(from->turn_count, sizeof(*copy->turns));
		if (copy->turns == NULL)
			error = ENOMEM;
	}
	for (i = 0; error == 0 && i < from->turn_count; i++) {
		error = ce_event_copy(from->turns[i], &copy->turns[i]);
		if (error == 0)
			copy->turn_count = i + 1;
	}

	if (error != 0) {
		ce_group_free(copy);
		return error;
	}

	/* Succeeded: the copy is the caller's. */
	*group = copy;
	return 0;
}

/*
 * Releases a group and everything it holds.
 */
void
ce_group_free(
	struct ce_group *group)
{
	size_t i;

	if (group == NULL)
		return;

	ce_event_free(group->master);
	for (i = 0; i < group->rule_count; i++)
		free(group->rule_text[i]);
	for (i = 0; i < group->change_count; i++)
		ce_event_free(group->changes[i]);
	for (i = 0; i < group->turn_count; i++)
		ce_event_free(group->turns[i]);
	free(group->dates);
	free(group->gone);
	free(group->gone_source);
	free(group->changes);
	free(group->turns);
	ce_zone_set_release(group->zones);
	free(group);
}

/*
 * Lets go of the zones of a file, releasing them with the last holder.
 */
void
ce_zone_set_release(
	struct ce_zone_set *set)
{
	size_t i;

	if (set == NULL)
		return;
	set->holders--;
	if (set->holders != 0)
		return;

	for (i = 0; i < set->count; i++)
		ce_zone_free(set->zones[i]);
	free(set->zones);
	free(set->names);
	free(set);
}

/*
 * Gives the moment of a start or end as it shows in a zone.
 */
int64_t
ce_when_instant(
	const struct ce_when *when,
	const struct ce_zone *shown)
{
	struct ce_time clock;

	if (shown == NULL)
		shown = ce_zone_system();

	/* A date begins at midnight where it is shown. */
	if (when->all_day != 0) {
		clock = when->clock;
		clock.hour = 0;
		clock.minute = 0;
		clock.second = 0;
		return ce_zone_instant(shown, &clock, NULL);
	}

	if (when->zone != NULL)
		return ce_zone_instant(when->zone, &when->clock, NULL);
	if (when->zone_name[0] != '\0' && when->instant != CE_NO_INSTANT)
		return when->instant;

	/* A floating time, and a zone nobody knows, read on the reader's clock. */
	return ce_zone_instant(shown, &when->clock, NULL);
}

/*
 * Moves a clock by days and seconds.
 */
void
ce_clock_add(
	struct ce_time *clock,
	int64_t days,
	int64_t seconds)
{
	int64_t total;
	int64_t day;
	int64_t left;

	total = (ce_days(clock->year, clock->month, clock->day) + days) * CE_DAY_SECONDS;
	total += clock->hour * 3600 + clock->minute * 60 + clock->second + seconds;

	day = total / CE_DAY_SECONDS;
	left = total % CE_DAY_SECONDS;
	if (left < 0) {
		left += CE_DAY_SECONDS;
		day--;
	}

	ce_days_date(day, &clock->year, &clock->month, &clock->day);
	clock->hour = (int)(left / 3600);
	clock->minute = (int)(left / 60 % 60);
	clock->second = (int)(left % 60);
}

/*
 * Gives the turns of a group that touch a range, in the order they start.
 *
 * An event that started before the range and still runs is given too.  A
 * changed turn shows at its own time.  The function stops when each answers
 * anything but 0 and returns that answer.
 */
int
ce_group_each(
	const struct ce_group *group,
	int64_t from,
	int64_t to,
	const struct ce_zone *shown,
	int (*each)(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end),
	void *context,
	unsigned *partly)
{
	struct ce_hits hits;
	struct ce_repeat repeat;
	char (*less)[CE_NAME_ROOM];
	unsigned flags;
	int64_t wide;
	size_t less_count;
	size_t i;
	int series;
	int result;
	int error;

	/* Refuses missing arguments. */
	if (partly != NULL)
		*partly = 0;
	if (group == NULL || group->master == NULL || each == NULL)
		return EINVAL;
	if (from >= to)
		return 0;
	if (shown == NULL)
		shown = ce_zone_system();

	memset(&hits, 0, sizeof(hits));
	hits.from = from;
	hits.to = to;
	hits.shown = shown;
	hits.master = group->master;
	flags = group->partly;
	error = 0;

	/* What a service spread itself is taken as it is; else the series is walked. */
	series = ce_group_series(group);
	if (group->spread != 0) {
		for (i = 0; error == 0 && i < group->turn_count; i++)
			error = ce_hit_event(&hits, group->turns[i]);
		for (i = 0; error == 0 && i < group->change_count; i++)
			error = ce_hit_event(&hits, group->changes[i]);
	} else if (series == 0) {
		error = ce_hit_event(&hits, group->master);
	} else {
		/* The names the changed and removed turns take are left out of the walk. */
		less_count = group->gone_count + group->change_count;
		less = NULL;
		if (less_count != 0) {
			less = malloc(less_count * sizeof(*less));
			if (less == NULL)
				return ENOMEM;
			for (i = 0; i < group->gone_count; i++)
				memcpy(less[i], group->gone[i], CE_NAME_ROOM);
			for (i = 0; i < group->change_count; i++)
				memcpy(less[group->gone_count + i], group->changes[i]->original, CE_NAME_ROOM);
		}

		ce_group_repeat(group, shown, &repeat);
		repeat.less = (const char (*)[CE_NAME_ROOM])less;
		repeat.less_count = less_count;
		hits.length = ce_event_length(group->master);

		/* A turn that began long ago may still touch the range. */
		wide = from;
		if (wide > INT64_MIN + (CE_LENGTH_DAYS + 2) * (int64_t)CE_DAY_SECONDS)
			wide -= (CE_LENGTH_DAYS + 2) * (int64_t)CE_DAY_SECONDS;
		error = ce_repeat_each(&repeat, wide, to, shown, ce_hit_turn, &hits, &flags);
		flags |= group->partly;
		if (error == 0)
			error = hits.error;
		free(less);

		for (i = 0; error == 0 && i < group->change_count; i++)
			error = ce_hit_event(&hits, group->changes[i]);
	}

	/* Gives the hits in the order they start. */
	result = 0;
	if (error == 0) {
		if (hits.count != 0)
			qsort(hits.items, hits.count, sizeof(*hits.items), ce_hit_compare);
		for (i = 0; i < hits.count; i++) {
			result = each(context, hits.items[i].event, &hits.items[i].turn, hits.items[i].end);
			if (result != 0)
				break;
		}
	}
	free(hits.items);
	if (partly != NULL)
		*partly = flags;
	if (error != 0)
		return error;

	/* Reports the answer that stopped the walk, or 0. */
	return result;
}

/*
 * Changes a group at one of the three reaches.
 *
 * kept is the changed copy of the old series; made is the new series of the
 * later part, or NULL when the series was not parted.
 */
int
ce_group_change(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	const struct ce_edit *edit,
	const char *new_uid,
	struct ce_group **kept,
	struct ce_group **made)
{
	unsigned lost_changed;
	unsigned lost_gone;
	int error;

	lost_changed = 0;
	lost_gone = 0;
	error = ce_change_group(group, reach, name, edit, new_uid, kept, made, &lost_changed, &lost_gone);
	if (error != 0)
		return error;

	/* Succeeded: the new groups are the caller's. */
	return 0;
}

/*
 * Removes turns from a group at one of the three reaches.  kept is NULL when
 * nothing is left.
 */
int
ce_group_remove(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	struct ce_group **kept)
{
	struct ce_group *copy;
	struct ce_repeat repeat;
	struct ce_turn before;
	long found;
	long turn;
	size_t i;
	int series;
	int has;
	int error;

	/* Refuses missing arguments. */
	if (kept == NULL)
		return EINVAL;
	*kept = NULL;
	if (group == NULL || group->master == NULL)
		return EINVAL;
	if (reach != CE_REACH_ONE && reach != CE_REACH_LATER && reach != CE_REACH_ALL)
		return EINVAL;

	/* The whole event, or a single one, leaves nothing. */
	series = ce_group_series(group);
	if (reach == CE_REACH_ALL || series == 0)
		return 0;
	if (name == NULL || name[0] == '\0')
		return EINVAL;

	if (reach == CE_REACH_LATER) {
		/* A spread series with no rule has no end that can be written. */
		if (group->spread != 0 && group->rule_count == 0)
			return ENOTSUP;
		ce_group_repeat(group, ce_zone_utc(), &repeat);
		error = ce_repeat_before(&repeat, name, &before);
		if (error == ENOENT)
			return 0;
		if (error != 0)
			return error;
		if (group->rule_count >= 2 || (group->partly & CE_PARTLY_STRANGE) != 0)
			return ENOTSUP;
	}

	error = ce_group_copy(group, &copy);
	if (error != 0)
		return error;

	if (reach == CE_REACH_ONE) {
		/* The turn must be one the series has, or one that was changed. */
		found = ce_change_find(copy, name);
		turn = ce_turn_find(copy, name);
		if (copy->spread != 0) {
			has = turn >= 0;
		} else {
			has = ce_series_has(copy, name, 1);
		}
		if (found < 0 && has == 0) {
			ce_group_free(copy);
			return ENOENT;
		}
		for (i = 0; i < copy->gone_count; i++) {
			if (strcmp(copy->gone[i], name) == 0) {
				ce_group_free(copy);
				return ENOENT;
			}
		}
		if (found >= 0)
			ce_change_drop(copy, (size_t)found);
		if (turn >= 0)
			ce_turn_drop(copy, (size_t)turn);
		error = ce_gone_append(copy, name);
	} else {
		/* The series ends at the turn before; what came after goes. */
		if (copy->rule_count != 0) {
			error = ce_until_for(copy->master, &before, &copy->rules[0]);
			if (error == 0)
				error = ce_rule_text_again(copy, 0);
		}
		if (error == 0)
			ce_cut_names(copy, name, 1);
	}

	if (error != 0) {
		ce_group_free(copy);
		return error;
	}

	/* Succeeded: what is left is the caller's. */
	*kept = copy;
	return 0;
}

/*
 * Counts the changed and removed turns that would have no place in the new
 * series, without changing anything.
 */
int
ce_group_lost(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	const struct ce_edit *edit,
	unsigned *changed,
	unsigned *gone)
{
	struct ce_group *kept;
	struct ce_group *made;
	int error;

	/* Refuses missing arguments. */
	if (changed == NULL || gone == NULL)
		return EINVAL;
	*changed = 0;
	*gone = 0;

	kept = NULL;
	made = NULL;
	error = ce_change_group(group, reach, name, edit, "lost", &kept, &made, changed, gone);
	ce_group_free(kept);
	ce_group_free(made);
	if (error != 0)
		return error;

	/* Succeeded: the numbers are given. */
	return 0;
}

/*
 * Tells whether others are in the series: somebody else is in it, it is
 * somebody else's, or it has an online meeting.
 */
int
ce_group_others(
	const struct ce_group *group)
{
	const struct ce_event *event;
	size_t total;
	size_t i;
	size_t p;

	if (group == NULL || group->master == NULL)
		return 0;

	/* Looks in the master, the changed turns and the spread turns. */
	total = 1 + group->change_count + group->turn_count;
	for (i = 0; i < total; i++) {
		if (i == 0) {
			event = group->master;
		} else if (i <= group->change_count) {
			event = group->changes[i - 1];
		} else {
			event = group->turns[i - 1 - group->change_count];
		}

		if ((event->more & CE_MORE_ONLINE) != 0)
			return 1;
		for (p = 0; p < event->person_count; p++) {
			if (event->people[p].self == 0 || event->people[p].host == 0)
				return 1;
		}
	}

	/* Nobody else is in it. */
	return 0;
}

/*
 * Gives the CE_TELLS_ marks of every part of the series together.
 */
unsigned
ce_group_tells(
	const struct ce_group *group)
{
	unsigned marks;
	size_t i;

	if (group == NULL || group->master == NULL)
		return 0;

	marks = group->master->marks;
	for (i = 0; i < group->change_count; i++)
		marks |= group->changes[i]->marks;
	for (i = 0; i < group->turn_count; i++)
		marks |= group->turns[i]->marks;

	/* Succeeded: only the marks about telling others. */
	return marks & (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM);
}

/*
 * Counts the others in any part of the series, each address once.
 */
size_t
ce_group_people(
	const struct ce_group *group)
{
	const struct ce_event *event;
	const char **seen;
	const char *mail;
	size_t room;
	size_t count;
	size_t total;
	size_t i;
	size_t p;
	size_t k;
	size_t j;
	char left;
	char right;

	if (group == NULL || group->master == NULL)
		return 0;

	total = 1 + group->change_count + group->turn_count;
	room = 0;
	for (i = 0; i < total; i++) {
		if (i == 0) {
			event = group->master;
		} else if (i <= group->change_count) {
			event = group->changes[i - 1];
		} else {
			event = group->turns[i - 1 - group->change_count];
		}
		room += event->person_count;
	}
	if (room == 0)
		return 0;
	seen = calloc(room, sizeof(*seen));
	if (seen == NULL)
		return 0;

	/* Adds each address that is not yet seen, ignoring ASCII case. */
	count = 0;
	for (i = 0; i < total; i++) {
		if (i == 0) {
			event = group->master;
		} else if (i <= group->change_count) {
			event = group->changes[i - 1];
		} else {
			event = group->turns[i - 1 - group->change_count];
		}

		for (p = 0; p < event->person_count; p++) {
			if (event->people[p].self != 0)
				continue;
			mail = ce_text_of(event->people[p].mail);
			for (k = 0; k < count; k++) {
				for (j = 0;; j++) {
					left = mail[j];
					right = seen[k][j];
					if (left >= 'A' && left <= 'Z')
						left = (char)(left - 'A' + 'a');
					if (right >= 'A' && right <= 'Z')
						right = (char)(right - 'A' + 'a');
					if (left != right || left == '\0')
						break;
				}
				if (left == right)
					break;
			}
			if (k == count) {
				seen[count] = mail;
				count++;
			}
		}
	}
	free(seen);

	/* Succeeded: the number of distinct others. */
	return count;
}

/*
 * Sets a rule's UNTIL to a turn, in the form of the master's start: a date
 * for all-day, the local clock for a floating time, else UTC.
 */
int
ce_until_for(
	const struct ce_event *master,
	const struct ce_turn *last,
	struct ce_rule *rule)
{
	int64_t instant;
	int east;

	if (master == NULL || last == NULL || rule == NULL)
		return EINVAL;

	rule->has_until = 1;
	rule->count = 0;
	rule->until_day = 0;
	rule->until_utc = 0;
	rule->until = last->clock;
	if (master->start.all_day != 0) {
		rule->until_day = 1;
		rule->until.hour = 0;
		rule->until.minute = 0;
		rule->until.second = 0;
		return 0;
	}
	if (master->start.zone == NULL && master->start.zone_name[0] == '\0')
		return 0;

	if (master->start.zone != NULL) {
		instant = ce_zone_instant(master->start.zone, &last->clock, NULL);
	} else {
		instant = ce_zone_instant(ce_zone_utc(), &last->clock, NULL);
	}
	ce_zone_clock(ce_zone_utc(), instant, &rule->until, &east);
	rule->until_utc = 1;

	/* Succeeded: the UNTIL is set. */
	return 0;
}

/*
 * Tells whether two groups hold the same events.
 */
int
ce_group_same(
	const struct ce_group *a,
	const struct ce_group *b)
{
	size_t i;
	size_t j;
	long found;
	int same;

	if (a == NULL || b == NULL || a->master == NULL || b->master == NULL)
		return 0;
	if (a->rule_count != b->rule_count || a->date_count != b->date_count)
		return 0;
	if (a->gone_count != b->gone_count || a->change_count != b->change_count)
		return 0;
	if (a->turn_count != b->turn_count || a->spread != b->spread || a->memo != b->memo)
		return 0;

	same = ce_event_same(a->master, b->master);
	if (same == 0)
		return 0;
	for (i = 0; i < a->rule_count; i++) {
		if (ce_texts_same(a->rule_text[i], b->rule_text[i]) == 0)
			return 0;
	}

	/* The added dates and removed names are compared as sets. */
	for (i = 0; i < a->date_count; i++) {
		for (j = 0; j < b->date_count; j++) {
			if (memcmp(&a->dates[i], &b->dates[j], sizeof(a->dates[i])) == 0)
				break;
		}
		if (j == b->date_count)
			return 0;
	}
	for (i = 0; i < a->gone_count; i++) {
		for (j = 0; j < b->gone_count; j++) {
			if (strcmp(a->gone[i], b->gone[j]) == 0)
				break;
		}
		if (j == b->gone_count)
			return 0;
	}

	for (i = 0; i < a->change_count; i++) {
		found = ce_change_find(b, a->changes[i]->original);
		if (found < 0)
			return 0;
		same = ce_event_same(a->changes[i], b->changes[found]);
		if (same == 0)
			return 0;
	}
	for (i = 0; i < a->turn_count; i++) {
		same = ce_event_same(a->turns[i], b->turns[i]);
		if (same == 0)
			return 0;
	}

	/* Succeeded: the two hold the same. */
	return 1;
}

/* Compares two texts, with a missing text the same as an empty one. */
static int
ce_texts_same(
	const char *a,
	const char *b)
{
	return strcmp(ce_text_of(a), ce_text_of(b)) == 0;
}

/* Copies a text; a missing one stays missing. */
static int
ce_text_copy(
	char **to,
	const char *from)
{
	size_t length;

	if (from == NULL) {
		*to = NULL;
		return 0;
	}

	length = strlen(from);
	*to = malloc(length + 1);
	if (*to == NULL)
		return ENOMEM;
	memcpy(*to, from, length + 1);

	/* Succeeded: the copy is made. */
	return 0;
}

/* Gives a text, empty when there is none. */
static const char *
ce_text_of(
	const char *text)
{
	if (text == NULL)
		return "";

	/* Succeeded: the text as it is. */
	return text;
}

/* Tells whether a group repeats. */
static int
ce_group_series(
	const struct ce_group *group)
{
	if (group->rule_count != 0 || group->date_count != 0 || group->spread != 0)
		return 1;

	/* A single event. */
	return 0;
}

/* Gives how long an event lasts: days for a date, else seconds. */
static int64_t
ce_event_length(
	const struct ce_event *event)
{
	int64_t length;
	int64_t most;

	if (event->start.all_day != 0) {
		length = ce_days(event->end.clock.year, event->end.clock.month, event->end.clock.day) -
			 ce_days(event->start.clock.year, event->start.clock.month, event->start.clock.day);
		most = CE_LENGTH_DAYS;
	} else {
		length = ce_when_instant(&event->end, ce_zone_utc()) - ce_when_instant(&event->start, ce_zone_utc());
		most = CE_LENGTH_DAYS * (int64_t)CE_DAY_SECONDS;
	}
	if (length < 0)
		length = 0;
	if (length > most)
		length = most;

	/* Succeeded: the length. */
	return length;
}

/* Puts an event's end a length after its start, in the zone of end_like. */
static void
ce_event_set_length(
	struct ce_event *event,
	int64_t length,
	const struct ce_when *end_like)
{
	const struct ce_zone *zone;
	char name[CE_ZONE_NAME_ROOM];
	int64_t instant;
	int east;

	zone = end_like->zone;
	memcpy(name, end_like->zone_name, sizeof(name));
	event->end = event->start;
	event->end.instant = CE_NO_INSTANT;

	if (event->start.all_day != 0) {
		ce_clock_add(&event->end.clock, length, 0);
		return;
	}

	event->end.zone = zone;
	memcpy(event->end.zone_name, name, sizeof(name));
	if (zone == event->start.zone && strcmp(name, event->start.zone_name) == 0 && zone == NULL) {
		ce_clock_add(&event->end.clock, 0, length);
		return;
	}

	instant = ce_when_instant(&event->start, ce_zone_utc()) + length;
	if (zone == NULL) {
		ce_zone_clock(ce_zone_utc(), instant, &event->end.clock, &east);
	} else {
		ce_zone_clock(zone, instant, &event->end.clock, &east);
	}
}

/* Describes a group's series to the lister, without the excluded names. */
static void
ce_group_repeat(
	const struct ce_group *group,
	const struct ce_zone *floating,
	struct ce_repeat *repeat)
{
	memset(repeat, 0, sizeof(*repeat));
	repeat->start = group->master->start.clock;
	repeat->all_day = group->master->start.all_day;
	repeat->zone = group->master->start.zone;
	if (repeat->zone == NULL)
		repeat->zone = floating;
	repeat->rules = group->rules;
	repeat->rule_count = group->rule_count;
	repeat->more = group->dates;
	repeat->more_count = group->date_count;
}

/* Marks the search found when a turn has the wanted name. */
static int
ce_search_turn(
	void *context,
	const struct ce_turn *turn)
{
	struct ce_search *search;

	search = context;
	if (strcmp(turn->name, search->name) != 0)
		return 0;
	search->found = 1;

	/* Stops the walk. */
	return 1;
}

/* Tells whether a series has a turn of a name. */
static int
ce_series_has(
	const struct ce_group *group,
	const char *name,
	int with_dates)
{
	struct ce_repeat repeat;
	struct ce_search search;
	struct ce_time clock;
	int64_t day;
	int all_day;
	int error;

	error = ce_name_read(name, &clock, &all_day);
	if (error != 0 || all_day != (group->master->start.all_day != 0))
		return 0;

	ce_group_repeat(group, ce_zone_utc(), &repeat);
	if (with_dates == 0)
		repeat.more_count = 0;
	search.name = name;
	search.found = 0;
	day = ce_days(clock.year, clock.month, clock.day);
	ce_repeat_each(&repeat, (day - 2) * CE_DAY_SECONDS, (day + 3) * CE_DAY_SECONDS, ce_zone_utc(), ce_search_turn, &search, NULL);

	/* Succeeded: whether the turn is there. */
	return search.found;
}

/* Keeps a turn that touches the range. */
static int
ce_hit_add(
	struct ce_hits *hits,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t start,
	int64_t end)
{
	struct ce_hit *grown;
	size_t room;
	int overlaps;

	/* A turn of no length counts by where it starts. */
	overlaps = 0;
	if (end > start) {
		if (end > hits->from && start < hits->to)
			overlaps = 1;
	} else if (start >= hits->from && start < hits->to) {
		overlaps = 1;
	}
	if (overlaps == 0)
		return 0;

	if (hits->count == hits->room) {
		room = hits->room * 2 + 16;
		grown = realloc(hits->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		hits->items = grown;
		hits->room = room;
	}
	hits->items[hits->count].start = start;
	hits->items[hits->count].end = end;
	hits->items[hits->count].event = event;
	hits->items[hits->count].turn = *turn;
	hits->count++;

	/* Succeeded: the turn is kept. */
	return 0;
}

/* Keeps an event that is shown at its own time. */
static int
ce_hit_event(
	struct ce_hits *hits,
	const struct ce_event *event)
{
	struct ce_turn turn;
	int64_t start;
	int64_t end;
	int error;

	start = ce_when_instant(&event->start, hits->shown);
	end = ce_when_instant(&event->end, hits->shown);
	if (end < start)
		end = start;

	memset(&turn, 0, sizeof(turn));
	turn.clock = event->start.clock;
	turn.instant = start;
	if (event->original[0] != '\0') {
		memcpy(turn.name, event->original, CE_NAME_ROOM);
	} else {
		error = ce_name_of(&event->start.clock, event->start.all_day, turn.name);
		if (error != 0)
			return 0;
	}

	error = ce_hit_add(hits, event, &turn, start, end);
	if (error != 0)
		return error;

	/* Succeeded: the event is taken. */
	return 0;
}

/* Keeps a turn of the master's series. */
static int
ce_hit_turn(
	void *context,
	const struct ce_turn *turn)
{
	struct ce_hits *hits;
	struct ce_time clock;
	int64_t end;
	int error;

	hits = context;
	if (hits->master->start.all_day != 0) {
		clock = turn->clock;
		ce_clock_add(&clock, hits->length, 0);
		end = ce_zone_instant(hits->shown, &clock, NULL);
	} else {
		end = turn->instant + hits->length;
	}

	error = ce_hit_add(hits, hits->master, turn, turn->instant, end);
	if (error != 0) {
		hits->error = error;
		return 1;
	}

	return 0;
}

/* Orders hits by start and then by name. */
static int
ce_hit_compare(
	const void *left,
	const void *right)
{
	const struct ce_hit *one;
	const struct ce_hit *other;

	one = left;
	other = right;
	if (one->start < other->start)
		return -1;
	if (one->start > other->start)
		return 1;

	return strcmp(one->turn.name, other->turn.name);
}

/* Finds the changed turn of a name; -1 when there is none. */
static long
ce_change_find(
	const struct ce_group *group,
	const char *name)
{
	size_t i;

	for (i = 0; i < group->change_count; i++) {
		if (strcmp(group->changes[i]->original, name) == 0)
			return (long)i;
	}

	return -1;
}

/* Takes one changed turn out of a group. */
static void
ce_change_drop(
	struct ce_group *group,
	size_t index)
{
	ce_event_free(group->changes[index]);
	memmove(&group->changes[index], &group->changes[index + 1], (group->change_count - index - 1) * sizeof(*group->changes));
	group->change_count--;
}

/* Takes one removed name out of a group. */
static void
ce_gone_drop(
	struct ce_group *group,
	size_t index)
{
	memmove(&group->gone[index], &group->gone[index + 1], (group->gone_count - index - 1) * sizeof(*group->gone));
	if (group->gone_source != NULL)
		memmove(&group->gone_source[index], &group->gone_source[index + 1], (group->gone_count - index - 1) * sizeof(*group->gone_source));
	group->gone_count--;
}

/* Gives the index of the spread turn of a name, or -1. */
static long
ce_turn_find(
	const struct ce_group *group,
	const char *name)
{
	size_t i;

	for (i = 0; i < group->turn_count; i++) {
		if (strcmp(group->turns[i]->original, name) == 0)
			return (long)i;
	}

	return -1;
}

/* Takes one spread turn out of a group. */
static void
ce_turn_drop(
	struct ce_group *group,
	size_t index)
{
	ce_event_free(group->turns[index]);
	memmove(&group->turns[index], &group->turns[index + 1], (group->turn_count - index - 1) * sizeof(*group->turns));
	group->turn_count--;
}

/* Lets the spread turns go; the series is counted by its rules again. */
static void
ce_turns_clear(
	struct ce_group *group)
{
	size_t i;

	for (i = 0; i < group->turn_count; i++)
		ce_event_free(group->turns[i]);
	group->turn_count = 0;
	group->spread = 0;
}

/* Adds a changed turn, taking the event; it is released on failure. */
static int
ce_change_append(
	struct ce_group *group,
	struct ce_event *event)
{
	struct ce_event **grown;

	if (group->change_count >= CE_CHANGE_MAX) {
		ce_event_free(event);
		return EMSGSIZE;
	}
	grown = realloc(group->changes, (group->change_count + 1) * sizeof(*grown));
	if (grown == NULL) {
		ce_event_free(event);
		return ENOMEM;
	}
	group->changes = grown;
	group->changes[group->change_count] = event;
	group->change_count++;

	/* Succeeded: the change is added. */
	return 0;
}

/* Adds a removed name. */
static int
ce_gone_append(
	struct ce_group *group,
	const char *name)
{
	char (*grown)[CE_NAME_ROOM];
	unsigned *sources;

	if (group->gone_count >= CE_DATE_MAX)
		return EMSGSIZE;
	grown = realloc(group->gone, (group->gone_count + 1) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	group->gone = grown;
	sources = realloc(group->gone_source, (group->gone_count + 1) * sizeof(*sources));
	if (sources == NULL)
		return ENOMEM;
	group->gone_source = sources;
	memset(group->gone[group->gone_count], 0, CE_NAME_ROOM);
	memcpy(group->gone[group->gone_count], name, strlen(name) < CE_NAME_ROOM ? strlen(name) : CE_NAME_ROOM - 1);
	group->gone_source[group->gone_count] = 0;
	group->gone_count++;

	/* Succeeded: the name is added. */
	return 0;
}

/* Puts an edit's title, place, notes and alarms into an event. */
static int
ce_event_edit(
	struct ce_event *event,
	const struct ce_edit *edit)
{
	const struct ce_event *values;
	int error;

	values = edit->event;
	error = 0;
	if ((edit->fields & CE_F_TITLE) != 0)
		error = ce_event_text(&event->title, values->title);
	if (error == 0 && (edit->fields & CE_F_PLACE) != 0)
		error = ce_event_text(&event->place, values->place);
	if (error == 0 && (edit->fields & CE_F_NOTES) != 0) {
		error = ce_event_text(&event->notes, values->notes);
		event->marks &= ~(CE_NOTES_RICH | CE_NOTES_CUT);
	}
	if (error == 0 && (edit->fields & CE_F_ALARMS) != 0) {
		memcpy(event->alarms, values->alarms, sizeof(event->alarms));
		event->alarm_count = values->alarm_count;
		event->marks &= ~(CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_ALARM_UNWRITTEN);
		event->marks |= values->marks & (CE_ALARM_DEFAULT | CE_ALARM_NONE);
		if (values->alarm_count == 0 && (values->marks & CE_ALARM_DEFAULT) == 0)
			event->marks |= CE_ALARM_NONE;
	}
	if (error != 0)
		return error;

	/* Succeeded: the values are in. */
	return 0;
}

/* Moves a clock of a series the way its start moved. */
static void
ce_shift_clock(
	const struct ce_shift *shift,
	struct ce_time *clock)
{
	ce_clock_add(clock, shift->days, 0);
	if (shift->new_all_day != 0) {
		clock->hour = 0;
		clock->minute = 0;
		clock->second = 0;
	} else if (shift->old_all_day != 0) {
		clock->hour = shift->new_hour;
		clock->minute = shift->new_minute;
		clock->second = shift->new_second;
	} else {
		ce_clock_add(clock, 0, shift->seconds);
	}
}

/* Moves a turn's name the way the series' start moved. */
static int
ce_shift_name(
	const struct ce_shift *shift,
	char name[CE_NAME_ROOM])
{
	struct ce_time clock;
	int all_day;
	int error;

	error = ce_name_read(name, &clock, &all_day);
	if (error != 0)
		return error;
	ce_shift_clock(shift, &clock);
	error = ce_name_of(&clock, shift->new_all_day, name);
	if (error != 0)
		return error;

	/* Succeeded: the name is moved. */
	return 0;
}

/* Puts a rule's UNTIL into the form its series' start has. */
static void
ce_until_align(
	struct ce_rule *rule,
	const struct ce_event *master)
{
	const struct ce_zone *zone;
	struct ce_time clock;
	int64_t instant;
	int local;
	int east;

	if (rule->has_until == 0)
		return;

	zone = master->start.zone;
	local = zone == NULL && master->start.zone_name[0] == '\0';
	clock = rule->until;

	/* A moment is read on the series' clock first. */
	if (rule->until_utc != 0) {
		instant = ce_zone_instant(ce_zone_utc(), &rule->until, NULL);
		ce_zone_clock(zone != NULL ? zone : ce_zone_system(), instant, &clock, &east);
	}

	if (master->start.all_day != 0) {
		rule->until = clock;
		rule->until.hour = 0;
		rule->until.minute = 0;
		rule->until.second = 0;
		rule->until_day = 1;
		rule->until_utc = 0;
		return;
	}

	if (rule->until_day != 0) {
		clock.hour = 23;
		clock.minute = 59;
		clock.second = 59;
	}
	rule->until_day = 0;
	if (local != 0) {
		rule->until = clock;
		rule->until_utc = 0;
		return;
	}

	if (rule->until_utc == 0 || zone == NULL) {
		instant = ce_zone_instant(zone != NULL ? zone : ce_zone_utc(), &clock, NULL);
		ce_zone_clock(ce_zone_utc(), instant, &rule->until, &east);
		rule->until_utc = 1;
	}
}

/*
 * Gives a rule's one weekday, month day and month the values of the moved
 * start.  A place counted from the end stays counted from the end.
 */
static void
ce_rule_follow(
	struct ce_rule *rule,
	const struct ce_time *start)
{
	struct ce_time next;
	int64_t day;
	int64_t first;
	int place;
	int length;

	day = ce_days(start->year, start->month, start->day);
	next = *start;
	next.day = 1;
	ce_clock_add(&next, 31, 0);
	next.day = 1;
	length = (int)(ce_days(next.year, next.month, 1) - ce_days(start->year, start->month, 1));

	if (rule->day_count == 1) {
		rule->days[0].weekday = (int)(((day + 4) % 7 + 7) % 7);

		/* A place in the year counts over the year, else over the month. */
		place = start->day;
		if (rule->freq == CE_FREQ_YEARLY && rule->months == 0) {
			first = ce_days(start->year, 1, 1);
			place = (int)(day - first) + 1;
			length = (int)(ce_days(start->year + 1, 1, 1) - first);
		}
		if (rule->days[0].nth > 0)
			rule->days[0].nth = (place - 1) / 7 + 1;
		if (rule->days[0].nth < 0)
			rule->days[0].nth = -((length - place) / 7 + 1);
	}
	if (rule->month_day_count == 1) {
		length = (int)(ce_days(next.year, next.month, 1) - ce_days(start->year, start->month, 1));
		if (rule->month_days[0] > 0) {
			rule->month_days[0] = (int8_t)start->day;
		} else {
			rule->month_days[0] = (int8_t)(start->day - length - 1);
		}
	}
	if (rule->months != 0)
		rule->months = 1U << start->month;
}

/* Writes a rule's text again after the rule changed. */
static int
ce_rule_text_again(
	struct ce_group *group,
	size_t index)
{
	char text[1024];
	int error;

	error = ce_rule_write(&group->rules[index], text, sizeof(text));
	if (error != 0)
		return error;
	error = ce_event_text(&group->rule_text[index], text);
	if (error != 0)
		return error;

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Moves an UNTIL of a monthly or yearly rule whose days moved: to the last
 * turn of the new rule within the period the old last turn was in, so that no
 * turn is lost or gained by the weekday's place in the month.
 */
static int
ce_until_period(
	struct ce_group *group,
	const struct ce_group *old,
	size_t index)
{
	struct ce_repeat repeat;
	struct ce_rule rule;
	struct ce_turn old_last;
	struct ce_turn new_last;
	struct ce_time end;
	const struct ce_time *was;
	const char *after;
	int64_t target;
	int64_t reached;
	int yearly;
	int error;

	after = group->master->start.all_day != 0 ? CE_NAME_AFTER_ALL_DAYS : CE_NAME_AFTER_ALL;
	yearly = old->rules[index].freq == CE_FREQ_YEARLY;

	/* The last turn of the old rule, or its start when it has no other. */
	ce_group_repeat(old, ce_zone_utc(), &repeat);
	repeat.rules = &old->rules[index];
	repeat.rule_count = 1;
	repeat.more_count = 0;
	error = ce_repeat_before(&repeat, old->master->start.all_day != 0 ? CE_NAME_AFTER_ALL_DAYS : CE_NAME_AFTER_ALL, &old_last);
	if (error == ENOENT) {
		old_last.clock = old->master->start.clock;
	} else if (error != 0) {
		return error;
	}

	/* The same period, moved as far as the start moved between periods. */
	was = &old->master->start.clock;
	if (yearly != 0) {
		target = old_last.clock.year + group->master->start.clock.year - was->year;
	} else {
		target = old_last.clock.year * 12 + old_last.clock.month - 1;
		target += (group->master->start.clock.year * 12 + group->master->start.clock.month) - (was->year * 12 + was->month);
	}

	/* The new rule with its bound at the end of that period. */
	memset(&end, 0, sizeof(end));
	if (yearly != 0) {
		end.year = (int)target;
		end.month = 12;
		end.day = 31;
	} else {
		end.year = (int)(target / 12);
		end.month = (int)(target % 12) + 1;
		end.day = 28;
		while (end.day < 31) {
			end.day++;
			if (ce_time_valid(&end) == 0) {
				end.day--;
				break;
			}
		}
	}
	if (ce_time_valid(&end) == 0)
		return EINVAL;
	rule = group->rules[index];
	rule.count = 0;
	rule.until = end;
	rule.until_day = 1;
	rule.until_utc = 0;

	ce_group_repeat(group, ce_zone_utc(), &repeat);
	repeat.rules = &rule;
	repeat.rule_count = 1;
	repeat.more_count = 0;
	error = ce_repeat_before(&repeat, after, &new_last);
	if (error != 0 && error != ENOENT)
		return error;
	reached = target - 1;
	if (error == 0)
		reached = yearly != 0 ? new_last.clock.year : new_last.clock.year * 12 + new_last.clock.month - 1;

	if (reached == target) {
		error = ce_until_for(group->master, &new_last, &group->rules[index]);
		if (error != 0)
			return error;
	} else {
		group->rules[index].until = end;
		group->rules[index].until_day = 1;
		group->rules[index].until_utc = 0;
		ce_until_align(&group->rules[index], group->master);
	}

	/* Succeeded: the bound is moved. */
	return 0;
}

/* Moves one UNTIL with the start of the series. */
static int
ce_until_shift(
	struct ce_group *group,
	const struct ce_group *old,
	size_t index,
	const struct ce_shift *shift)
{
	struct ce_rule *rule;
	struct ce_time clock;
	int64_t instant;
	int east;
	int error;

	rule = &group->rules[index];
	if (rule->has_until == 0 || rule->strange != 0)
		return 0;

	if (shift->days != 0 && (rule->freq == CE_FREQ_MONTHLY || rule->freq == CE_FREQ_YEARLY)) {
		error = ce_until_period(group, old, index);
	} else {
		clock = rule->until;
		if (rule->until_utc != 0 && old->master->start.zone != NULL) {
			instant = ce_zone_instant(ce_zone_utc(), &rule->until, NULL);
			ce_zone_clock(old->master->start.zone, instant, &clock, &east);
		}

		if (rule->until_day != 0 || shift->old_all_day != 0) {
			ce_clock_add(&clock, shift->days, 0);
			if (shift->old_all_day != 0 && shift->new_all_day == 0) {
				clock.hour = shift->new_hour;
				clock.minute = shift->new_minute;
				clock.second = shift->new_second;
				rule->until_day = 0;
			}
		} else {
			ce_shift_clock(shift, &clock);
		}
		rule->until = clock;
		rule->until_utc = 0;
		ce_until_align(rule, group->master);
		error = 0;
	}
	if (error != 0)
		return error;

	error = ce_rule_text_again(group, index);
	if (error != 0)
		return error;

	/* Succeeded: the bound follows the series. */
	return 0;
}

/* Moves the added and removed dates and the changed turns with the start. */
static int
ce_move_series(
	struct ce_group *group,
	const struct ce_group *old,
	const struct ce_edit *edit,
	const struct ce_shift *shift,
	int moved)
{
	struct ce_event *change;
	struct ce_time original;
	int64_t length;
	int64_t master_length;
	int64_t new_length;
	int all_day;
	size_t i;
	int same_time;
	int error;

	if ((edit->fields & CE_F_RULE) == 0 && moved != 0) {
		for (i = 0; i < group->rule_count; i++) {
			error = ce_until_shift(group, old, i, shift);
			if (error != 0)
				return error;
		}
	}
	for (i = 0; i < group->date_count; i++)
		ce_shift_clock(shift, &group->dates[i]);
	for (i = 0; i < group->gone_count; i++) {
		error = ce_shift_name(shift, group->gone[i]);
		if (error != 0)
			return error;
	}

	master_length = ce_event_length(old->master);
	new_length = ce_event_length(group->master);
	for (i = 0; i < group->change_count; i++) {
		change = group->changes[i];
		error = ce_name_read(change->original, &original, &all_day);
		if (error != 0)
			return error;

		/* A turn left at its own time moves with the series. */
		same_time = change->start.all_day == old->master->start.all_day &&
			    strcmp(change->start.zone_name, old->master->start.zone_name) == 0 &&
			    memcmp(&change->start.clock, &original, sizeof(original)) == 0;
		error = ce_shift_name(shift, change->original);
		if (error != 0)
			return error;
		if (same_time == 0)
			continue;

		length = ce_event_length(change);
		if (length == master_length && change->start.all_day == old->master->start.all_day)
			length = new_length;
		ce_shift_clock(shift, &change->start.clock);
		change->start.all_day = group->master->start.all_day;
		change->start.zone = group->master->start.zone;
		memcpy(change->start.zone_name, group->master->start.zone_name, sizeof(change->start.zone_name));
		change->start.instant = CE_NO_INSTANT;
		ce_event_set_length(change, length, &group->master->end);
	}

	/* Succeeded: the series moved. */
	return 0;
}

/* Gives the series the rule of an edit, or none. */
static int
ce_rule_replace(
	struct ce_group *group,
	const char *text,
	unsigned *lost_changed,
	unsigned *lost_gone)
{
	struct ce_rule rule;
	size_t i;
	int error;

	/* Once only: nothing of the repetition is left. */
	if (text == NULL || text[0] == '\0') {
		*lost_changed += (unsigned)group->change_count;
		*lost_gone += (unsigned)group->gone_count;
		while (group->change_count != 0)
			ce_change_drop(group, group->change_count - 1);
		group->gone_count = 0;
		group->date_count = 0;
		for (i = 0; i < group->rule_count; i++) {
			free(group->rule_text[i]);
			group->rule_text[i] = NULL;
		}
		group->rule_count = 0;
		group->partly &= ~CE_PARTLY_STRANGE;
		return 0;
	}

	error = ce_rule_read(text, &group->master->start.clock, group->master->start.all_day, &rule);
	if (error != 0)
		return error;
	if (rule.strange != 0)
		return EINVAL;
	ce_until_align(&rule, group->master);

	for (i = 0; i < group->rule_count; i++) {
		free(group->rule_text[i]);
		group->rule_text[i] = NULL;
	}
	group->rules[0] = rule;
	group->rule_count = 1;
	error = ce_rule_text_again(group, 0);
	if (error != 0)
		return error;

	/* Succeeded: the series has the new rule. */
	return 0;
}

/* Drops the changed and removed turns the series no longer has. */
static void
ce_drop_strays(
	struct ce_group *group,
	unsigned *lost_changed,
	unsigned *lost_gone)
{
	size_t i;
	int has;

	i = 0;
	while (i < group->change_count) {
		has = ce_series_has(group, group->changes[i]->original, 1);
		if (has != 0) {
			i++;
			continue;
		}
		ce_change_drop(group, i);
		*lost_changed += 1;
	}
	i = 0;
	while (i < group->gone_count) {
		has = ce_series_has(group, group->gone[i], 1);
		if (has != 0) {
			i++;
			continue;
		}
		ce_gone_drop(group, i);
		*lost_gone += 1;
	}
}

/* Changes the whole group in place, as opened at the named turn. */
static int
ce_change_all(
	struct ce_group *group,
	const char *name,
	const struct ce_edit *edit,
	unsigned *lost_changed,
	unsigned *lost_gone)
{
	struct ce_group *old;
	struct ce_event *master;
	struct ce_event *change;
	struct ce_when opened;
	struct ce_when wanted;
	struct ce_shift shift;
	struct ce_time clock;
	long found;
	size_t i;
	int series;
	int moved;
	int all_day;
	int error;

	master = group->master;
	series = ce_group_series(group);
	if ((edit->fields & (CE_F_WHEN | CE_F_RULE)) != 0) {
		if ((master->marks & CE_END_UNREAD) != 0)
			return ENOTSUP;
		if (series != 0 && (group->partly & CE_PARTLY_STRANGE) != 0)
			return ENOTSUP;
		if (series != 0 && master->start.zone == NULL && master->start.zone_name[0] != '\0')
			return ENOTSUP;
		if (group->spread != 0 && group->rule_count == 0)
			return ENOTSUP;
	}

	/* The series as it was, to move against. */
	error = ce_group_copy(group, &old);
	if (error != 0)
		return error;

	moved = 0;
	memset(&shift, 0, sizeof(shift));
	if ((edit->fields & CE_F_WHEN) != 0 && series == 0) {
		master->start = edit->event->start;
		master->end = edit->event->end;
	} else if ((edit->fields & CE_F_WHEN) != 0) {
		/* The turn the user opened says how far the start moved. */
		opened = master->start;
		if (name != NULL && name[0] != '\0') {
			found = ce_change_find(group, name);
			if (found >= 0) {
				opened = group->changes[found]->start;
			} else {
				error = ce_name_read(name, &clock, &all_day);
				if (error != 0 || all_day != master->start.all_day) {
					ce_group_free(old);
					return EINVAL;
				}
				opened.clock = clock;
			}
		}
		wanted = edit->event->start;
		shift.days = ce_days(wanted.clock.year, wanted.clock.month, wanted.clock.day) -
			     ce_days(opened.clock.year, opened.clock.month, opened.clock.day);
		shift.old_all_day = opened.all_day;
		shift.new_all_day = wanted.all_day;
		shift.new_hour = wanted.clock.hour;
		shift.new_minute = wanted.clock.minute;
		shift.new_second = wanted.clock.second;
		if (wanted.all_day == 0 && opened.all_day == 0) {
			shift.seconds = (wanted.clock.hour - opened.clock.hour) * 3600 +
					(wanted.clock.minute - opened.clock.minute) * 60 +
					wanted.clock.second - opened.clock.second;
		}
		moved = shift.days != 0 || shift.seconds != 0 || wanted.all_day != opened.all_day ||
			strcmp(wanted.zone_name, opened.zone_name) != 0;

		shift.old_all_day = master->start.all_day;
		ce_shift_clock(&shift, &master->start.clock);
		master->start.all_day = wanted.all_day;
		master->start.zone = wanted.zone;
		memcpy(master->start.zone_name, wanted.zone_name, sizeof(master->start.zone_name));
		master->start.instant = CE_NO_INSTANT;
		ce_event_set_length(master, ce_event_length(edit->event), &edit->event->end);
	}

	if ((edit->fields & CE_F_RULE) != 0) {
		/* A weekday or month day the rule names follows a moved day. */
		error = ce_rule_replace(group, edit->rule, lost_changed, lost_gone);
		if (error != 0) {
			ce_group_free(old);
			return error;
		}
	} else if (moved != 0 && shift.days != 0) {
		for (i = 0; i < group->rule_count; i++) {
			struct ce_rule *rule;

			rule = &group->rules[i];
			if (rule->day_count > 1 || rule->month_day_count > 1 || rule->year_day_count > 0 ||
			    rule->week_count > 0 || (rule->months & (rule->months - 1)) != 0) {
				ce_group_free(old);
				return EDOM;
			}
			ce_rule_follow(rule, &master->start.clock);
			error = ce_rule_text_again(group, i);
			if (error != 0) {
				ce_group_free(old);
				return error;
			}
		}
	}

	if ((edit->fields & CE_F_WHEN) != 0 && group->rule_count + group->date_count != 0) {
		error = ce_move_series(group, old, edit, &shift, moved);
		if (error != 0) {
			ce_group_free(old);
			return error;
		}
	}

	/* A value a changed turn had not made its own follows the master's. */
	for (i = 0; i < group->change_count; i++) {
		struct ce_edit own;

		change = group->changes[i];
		own = *edit;
		own.fields = 0;
		if ((edit->fields & CE_F_TITLE) != 0 && ce_texts_same(change->title, old->master->title) != 0)
			own.fields |= CE_F_TITLE;
		if ((edit->fields & CE_F_PLACE) != 0 && ce_texts_same(change->place, old->master->place) != 0)
			own.fields |= CE_F_PLACE;
		if ((edit->fields & CE_F_NOTES) != 0 && ce_texts_same(change->notes, old->master->notes) != 0)
			own.fields |= CE_F_NOTES;
		if ((edit->fields & CE_F_ALARMS) != 0 && change->alarm_count == old->master->alarm_count &&
		    memcmp(change->alarms, old->master->alarms, change->alarm_count * sizeof(change->alarms[0])) == 0)
			own.fields |= CE_F_ALARMS;
		error = ce_event_edit(change, &own);
		if (error != 0) {
			ce_group_free(old);
			return error;
		}
	}
	error = ce_event_edit(master, edit);
	ce_group_free(old);
	if (error != 0)
		return error;

	/* The spread turns follow the series, or go when its times or rule change. */
	if (group->spread != 0 && (edit->fields & (CE_F_WHEN | CE_F_RULE)) != 0) {
		ce_turns_clear(group);
	} else if (group->spread != 0) {
		for (i = 0; i < group->turn_count; i++) {
			error = ce_event_follow(group->turns[i], master);
			if (error != 0)
				return error;
		}
	}

	/* Turns the new series does not have go. */
	if ((moved != 0 || (edit->fields & CE_F_RULE) != 0) && group->rule_count + group->date_count != 0)
		ce_drop_strays(group, lost_changed, lost_gone);

	/* Succeeded: the whole group is changed. */
	return 0;
}

/* Changes one turn of a group in place, making a changed turn when needed. */
static int
ce_change_one(
	struct ce_group *group,
	const char *name,
	const struct ce_edit *edit)
{
	struct ce_event *change;
	struct ce_time clock;
	long found;
	size_t i;
	int series;
	int has;
	int all_day;
	int error;

	if ((edit->fields & CE_F_RULE) != 0)
		return EINVAL;
	if ((edit->fields & CE_F_WHEN) != 0 && (group->master->marks & CE_END_UNREAD) != 0)
		return ENOTSUP;

	series = ce_group_series(group);
	if (series == 0) {
		error = ce_event_edit(group->master, edit);
		if (error != 0)
			return error;
		if ((edit->fields & CE_F_WHEN) != 0) {
			group->master->start = edit->event->start;
			group->master->end = edit->event->end;
		}
		return 0;
	}

	if (name == NULL || name[0] == '\0')
		return EINVAL;
	found = ce_change_find(group, name);
	if (found < 0) {
		for (i = 0; i < group->gone_count; i++) {
			if (strcmp(group->gone[i], name) == 0)
				return ENOENT;
		}
	}
	if (found < 0 && group->spread != 0) {
		/* The turn the service spread becomes a changed turn. */
		error = ce_change_turn(group, name);
		if (error != 0)
			return error;
		found = (long)group->change_count - 1;
	} else if (found < 0) {
		has = ce_series_has(group, name, 1);
		if (has == 0)
			return ENOENT;
		error = ce_name_read(name, &clock, &all_day);
		if (error != 0)
			return error;

		/* A copy of the master standing at this turn. */
		error = ce_event_copy(group->master, &change);
		if (error != 0)
			return error;
		change->source = 0;
		memcpy(change->original, name, strlen(name) + 1);
		change->start.clock = clock;
		change->start.instant = CE_NO_INSTANT;
		ce_event_set_length(change, ce_event_length(group->master), &group->master->end);
		error = ce_change_append(group, change);
		if (error != 0)
			return error;
		found = (long)group->change_count - 1;
	}

	change = group->changes[found];
	error = ce_event_edit(change, edit);
	if (error != 0)
		return error;
	if ((edit->fields & CE_F_WHEN) != 0) {
		change->start = edit->event->start;
		change->end = edit->event->end;
	}

	/* Succeeded: the turn is changed. */
	return 0;
}

/* Makes a changed turn of a spread turn, which leaves the turns. */
static int
ce_change_turn(
	struct ce_group *group,
	const char *name)
{
	struct ce_event *change;
	long turn;
	int error;

	turn = ce_turn_find(group, name);
	if (turn < 0)
		return ENOENT;

	/* A copy of the turn, with the notes the master holds for it. */
	error = ce_event_copy(group->turns[turn], &change);
	if (error != 0)
		return error;
	error = ce_event_text(&change->notes, group->master->notes);
	if (error != 0) {
		ce_event_free(change);
		return error;
	}
	change->marks |= group->master->marks & (CE_NOTES_RICH | CE_NOTES_CUT);
	change->source = 0;

	/* The change takes the place of the turn. */
	error = ce_change_append(group, change);
	if (error != 0)
		return error;
	ce_turn_drop(group, (size_t)turn);

	/* Succeeded: the changed turn is the last change. */
	return 0;
}

/* Keeps the turns before a name, or from the name on. */
static void
ce_cut_names(
	struct ce_group *group,
	const char *name,
	int keep_before)
{
	char date_name[CE_NAME_ROOM];
	size_t i;
	int earlier;

	i = 0;
	while (i < group->change_count) {
		earlier = strcmp(group->changes[i]->original, name) < 0;
		if (earlier == keep_before) {
			i++;
		} else {
			ce_change_drop(group, i);
		}
	}
	i = 0;
	while (i < group->turn_count) {
		earlier = strcmp(group->turns[i]->original, name) < 0;
		if (earlier == keep_before) {
			i++;
		} else {
			ce_turn_drop(group, i);
		}
	}
	i = 0;
	while (i < group->gone_count) {
		earlier = strcmp(group->gone[i], name) < 0;
		if (earlier == keep_before) {
			i++;
		} else {
			ce_gone_drop(group, i);
		}
	}
	i = 0;
	while (i < group->date_count) {
		if (ce_name_of(&group->dates[i], group->master->start.all_day, date_name) != 0) {
			i++;
			continue;
		}
		earlier = strcmp(date_name, name) < 0;
		if (earlier == keep_before && !(keep_before == 0 && strcmp(date_name, name) == 0)) {
			i++;
		} else {
			memmove(&group->dates[i], &group->dates[i + 1], (group->date_count - i - 1) * sizeof(*group->dates));
			group->date_count--;
		}
	}
}

/* Parts a series at a named turn and changes the later part. */
static int
ce_change_later(
	const struct ce_group *group,
	const char *name,
	const struct ce_edit *edit,
	const char *new_uid,
	struct ce_group **kept,
	struct ce_group **made,
	unsigned *lost_changed,
	unsigned *lost_gone)
{
	struct ce_group *head;
	struct ce_group *tail;
	struct ce_repeat repeat;
	struct ce_turn before;
	struct ce_time clock;
	int64_t length;
	unsigned count;
	size_t i;
	int all_day;
	int rule_turn;
	int error;

	/* A spread series with no rule has no end that can be written. */
	if (group->spread != 0 && group->rule_count == 0)
		return ENOTSUP;

	ce_group_repeat(group, ce_zone_utc(), &repeat);
	error = ce_repeat_before(&repeat, name, &before);
	if (error != 0 && error != ENOENT)
		return error;

	/* From the first turn on is the whole series. */
	if (error == ENOENT) {
		error = ce_group_copy(group, &head);
		if (error != 0)
			return error;
		error = ce_change_all(head, name, edit, lost_changed, lost_gone);
		if (error != 0) {
			ce_group_free(head);
			return error;
		}
		*kept = head;
		return 0;
	}

	if (new_uid == NULL)
		return EINVAL;
	if (ce_group_others(group) != 0 || group->rule_count >= 2 || (group->partly & CE_PARTLY_STRANGE) != 0)
		return ENOTSUP;
	if (group->master->start.zone == NULL && group->master->start.zone_name[0] != '\0')
		return ENOTSUP;
	rule_turn = ce_series_has(group, name, 0);
	if (rule_turn == 0)
		return ENOTSUP;
	error = ce_name_read(name, &clock, &all_day);
	if (error != 0 || all_day != group->master->start.all_day)
		return EINVAL;

	count = 0;
	if (group->rule_count == 1 && group->rules[0].count != 0) {
		error = ce_repeat_count_before(&repeat, name, &count);
		if (error != 0)
			return error;
	}

	/* The head ends at the turn before. */
	error = ce_group_copy(group, &head);
	if (error != 0)
		return error;
	if (head->rule_count != 0) {
		error = ce_until_for(head->master, &before, &head->rules[0]);
		if (error == 0)
			error = ce_rule_text_again(head, 0);
		if (error != 0) {
			ce_group_free(head);
			return error;
		}
	}
	ce_cut_names(head, name, 1);

	/* The tail starts at the named turn under a new identity. */
	error = ce_group_copy(group, &tail);
	if (error != 0) {
		ce_group_free(head);
		return error;
	}
	ce_cut_names(tail, name, 0);
	ce_turns_clear(tail);
	length = ce_event_length(tail->master);
	tail->master->start.clock = clock;
	tail->master->start.instant = CE_NO_INSTANT;
	ce_event_set_length(tail->master, length, &group->master->end);
	if (tail->rule_count == 1 && tail->rules[0].count != 0) {
		tail->rules[0].count -= count;
		error = ce_rule_text_again(tail, 0);
	}
	if (error == 0)
		error = ce_event_text(&tail->master->uid, new_uid);
	for (i = 0; error == 0 && i < tail->change_count; i++)
		error = ce_event_text(&tail->changes[i]->uid, new_uid);
	if (error == 0)
		error = ce_change_all(tail, name, edit, lost_changed, lost_gone);
	if (error != 0) {
		ce_group_free(head);
		ce_group_free(tail);
		return error;
	}

	/* Succeeded: the two series. */
	*kept = head;
	*made = tail;
	return 0;
}

/* Does a change at any reach, counting the turns it cannot keep. */
static int
ce_change_group(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	const struct ce_edit *edit,
	const char *new_uid,
	struct ce_group **kept,
	struct ce_group **made,
	unsigned *lost_changed,
	unsigned *lost_gone)
{
	struct ce_group *copy;
	int series;
	int error;

	/* Refuses missing arguments. */
	if (kept == NULL || made == NULL)
		return EINVAL;
	*kept = NULL;
	*made = NULL;
	if (group == NULL || group->master == NULL || edit == NULL || edit->event == NULL)
		return EINVAL;
	if (reach != CE_REACH_ONE && reach != CE_REACH_LATER && reach != CE_REACH_ALL)
		return EINVAL;

	series = ce_group_series(group);
	if (reach == CE_REACH_LATER && series != 0) {
		if (name == NULL || name[0] == '\0')
			return EINVAL;
		error = ce_change_later(group, name, edit, new_uid, kept, made, lost_changed, lost_gone);
		if (error != 0)
			return error;
		return 0;
	}

	error = ce_group_copy(group, &copy);
	if (error != 0)
		return error;
	if (reach == CE_REACH_ONE) {
		error = ce_change_one(copy, name, edit);
	} else {
		error = ce_change_all(copy, name, edit, lost_changed, lost_gone);
	}
	if (error != 0) {
		ce_group_free(copy);
		return error;
	}

	/* Succeeded: the changed group. */
	*kept = copy;
	return 0;
}

/* Tells whether two events hold the same values. */
static int
ce_event_same(
	const struct ce_event *a,
	const struct ce_event *b)
{
	unsigned marks;
	size_t i;

	if (ce_texts_same(a->uid, b->uid) == 0 || ce_texts_same(a->title, b->title) == 0)
		return 0;
	if (ce_texts_same(a->place, b->place) == 0 || ce_texts_same(a->notes, b->notes) == 0)
		return 0;
	if (ce_texts_same(a->link, b->link) == 0 || strcmp(a->original, b->original) != 0)
		return 0;
	marks = CE_NOTES_RICH | CE_NOTES_CUT | CE_PRIVATE | CE_ALARM_NONE | CE_END_UNREAD;
	if ((a->marks & marks) != (b->marks & marks))
		return 0;
	if (a->start.all_day != b->start.all_day || a->end.all_day != b->end.all_day)
		return 0;
	if (strcmp(a->start.zone_name, b->start.zone_name) != 0 || strcmp(a->end.zone_name, b->end.zone_name) != 0)
		return 0;
	if (memcmp(&a->start.clock, &b->start.clock, sizeof(a->start.clock)) != 0 ||
	    memcmp(&a->end.clock, &b->end.clock, sizeof(a->end.clock)) != 0)
		return 0;
	if (a->alarm_count != b->alarm_count)
		return 0;
	for (i = 0; i < a->alarm_count; i++) {
		if (a->alarms[i] != b->alarms[i])
			return 0;
	}
	if (a->person_count != b->person_count)
		return 0;

	/* Succeeded: the two are the same. */
	return 1;
}
