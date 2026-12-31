/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of a change that could not be made (trouble.h).
 *
 * What the user may do with it depends on why it was refused and what it did:
 * a conflict shows the fields it changed that still differ, side by side, or
 * says that others joined when none do; a gone event may be made anew; what
 * may or may not have been sent is sent again only with that said.  The
 * values are worded as the editor words them, in this computer's clock.
 */

#include "trouble.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/editor.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of the service's details as lines. */
#define TROUBLE_DETAIL		2048U

/* The rows of the two sides, in the order shown: the field of the comparison, its label and its mark. */
static const struct {
	const char *field;
	const char *label;
	unsigned mark;
} trouble_fields[] = {
	{ "title", "Title", CE_F_TITLE },
	{ "when", "When", CE_F_WHEN },
	{ "rules", "Repeat", CE_F_RULE },
	{ "alarms", "Alert", CE_F_ALARMS },
	{ "place", "Location", CE_F_PLACE },
	{ "notes", "Details", CE_F_NOTES }
};

static unsigned trouble_kind(const struct ca_refused *refused);
static int trouble_rows(const struct ca_refused *refused, struct cal_trouble *trouble);
static int trouble_row(size_t at, const struct ce_group *mine_group, const struct ce_event *mine, const struct ce_group *theirs_group, const struct ce_event *theirs, struct cal_trouble *trouble);
static int trouble_same_moments(const struct ce_event *a, const struct ce_event *b);
static int trouble_side(const struct ce_group *group, const char *name, const struct ce_event **event, struct ce_group **made);
static const struct ce_event *trouble_turn(const struct ce_group *group, const char *name);
static int trouble_value(const struct ce_group *group, const struct ce_event *event, const char *field, struct mj_value **value);
static void trouble_words(const struct ce_group *group, const struct ce_event *event, unsigned mark, char *text, size_t room);
static void trouble_when(const struct ce_event *event, char *text, size_t room);
static void trouble_asks(const struct ca_refused *refused, struct cal_trouble *trouble);
static int trouble_detail(const struct ca_refused *refused, struct cal_trouble *trouble);

/*
 * Fills an item from a refused change of an account, in the calendar of a
 * name ("" for none).  Returns ENOMEM with the item empty, else 0.
 */
int
cal_trouble_make(
	const struct ca_refused *refused,
	const char *account,
	const char *calendar,
	struct cal_trouble *trouble)
{
	const struct ol_word *word;
	const char *title;
	int error;

	/* What it is, and the words of its reason. */
	memset(trouble, 0, sizeof(*trouble));
	(void)snprintf(trouble->account, sizeof(trouble->account), "%s", account);
	(void)snprintf(trouble->calendar, sizeof(trouble->calendar), "%s", calendar);
	(void)snprintf(trouble->word, sizeof(trouble->word), "%s", refused->error);
	trouble->seq = refused->seq;
	title = refused->title;
	if (title == NULL || title[0] == '\0')
		title = kl_tr("(No title)");
	(void)snprintf(trouble->title, sizeof(trouble->title), "%s", title);
	word = ol_word_find(refused->error);
	(void)snprintf(trouble->reason, sizeof(trouble->reason), "%s", kl_tr(word->reason));
	if (word->next[0] != '\0')
		(void)snprintf(trouble->next, sizeof(trouble->next), "%s", kl_tr(word->next));

	/* What may be done with it. */
	trouble->kind = trouble_kind(refused);
	trouble->creates = refused->op == CE_OP_CREATE;
	if (refused->mine != NULL && refused->mine->master != NULL) {
		trouble->keeps = 1;
		trouble->series = refused->mine->rule_count != 0U || refused->mine->date_count != 0U || refused->mine->spread != 0;
	}
	error = 0;
	if (trouble->kind == CAL_TROUBLE_CHANGED)
		error = trouble_rows(refused, trouble);
	if (error == 0 && trouble->kind == CAL_TROUBLE_CHANGED && trouble->row_count == 0U)
		trouble->kind = CAL_TROUBLE_JOINED;

	/* A gone event is made anew only where it is known and there is a calendar for it. */
	if (trouble->kind == CAL_TROUBLE_DELETED && refused->mine != NULL && refused->calendar != SIZE_MAX &&
	    refused->op != CE_OP_DELETE && refused->op != CE_OP_DELETE_ONE) {
		trouble->remakes = 1;
		trouble->lost = refused->mine->change_count;
	}

	/* Whom using this computer's tells, and the service's details. */
	if (error == 0) {
		trouble_asks(refused, trouble);
		error = trouble_detail(refused, trouble);
	}
	if (error != 0) {
		cal_trouble_clear(trouble);
		return error;
	}

	/* Succeeded: the item holds copies of what it shows. */
	return 0;
}

/* The row of the table of choices a refused change falls in. */
static unsigned
trouble_kind(
	const struct ca_refused *refused)
{
	int order;

	/* Whether it was sent is not known. */
	order = strcmp(refused->error, "unknown");
	if (order == 0)
		return CAL_TROUBLE_UNKNOWN;

	/* Kept back while the account was removed. */
	order = strcmp(refused->error, "returned");
	if (order == 0)
		return CAL_TROUBLE_SEND;

	/* An earlier change it waited for was discarded. */
	order = strcmp(refused->error, "needs");
	if (order == 0 && refused->part)
		return CAL_TROUBLE_SPLIT;
	if (order == 0 && (refused->op == CE_OP_CREATE || refused->op == CE_OP_CHANGE || refused->op == CE_OP_CHANGE_ONE))
		return CAL_TROUBLE_SEND;

	/* What cannot be read can only go. */
	order = strcmp(refused->error, "unreadable");
	if (order == 0)
		return CAL_TROUBLE_DISCARD;
	order = strcmp(refused->error, "damaged");
	if (order == 0)
		return CAL_TROUBLE_DISCARD;

	/*
	 * A conflict of a change or removal: the answers and creations have no
	 * other side to choose, so they are started over like the rest.
	 */
	order = strcmp(refused->error, "conflict");
	if (order != 0 || refused->op == CE_OP_ANSWER || refused->op == CE_OP_CREATE)
		return CAL_TROUBLE_OTHER;
	if (refused->gone)
		return CAL_TROUBLE_DELETED;
	if (refused->theirs == NULL || refused->theirs->master == NULL)
		return CAL_TROUBLE_OTHER;
	if (refused->op == CE_OP_DELETE || refused->op == CE_OP_DELETE_ONE)
		return CAL_TROUBLE_REMOVAL;
	if (refused->mine == NULL || refused->mine->master == NULL)
		return CAL_TROUBLE_OTHER;

	return CAL_TROUBLE_CHANGED;
}

/* The fields the change gives that differ between the two sides, as rows. */
static int
trouble_rows(
	const struct ca_refused *refused,
	struct cal_trouble *trouble)
{
	const struct ce_event *mine;
	const struct ce_event *theirs;
	struct ce_group *mine_made;
	struct ce_group *theirs_made;
	const struct ce_group *mine_group;
	const struct ce_group *theirs_group;
	size_t at;
	int error;

	/* The event, or the turn, on each side. */
	mine_made = NULL;
	theirs_made = NULL;
	theirs = NULL;
	error = trouble_side(refused->mine, refused->name, &mine, &mine_made);
	if (error == 0)
		error = trouble_side(refused->theirs, refused->name, &theirs, &theirs_made);
	mine_group = refused->mine;
	if (mine_made != NULL)
		mine_group = mine_made;
	theirs_group = refused->theirs;
	if (theirs_made != NULL)
		theirs_group = theirs_made;

	/* A row for each changed field that differs; a turn has no repeat of its own. */
	for (at = 0U; error == 0 && at < sizeof(trouble_fields) / sizeof(trouble_fields[0]); at++) {
		if ((refused->fields & trouble_fields[at].mark) == 0U)
			continue;
		if (trouble_fields[at].mark == CE_F_RULE && refused->name[0] != '\0')
			continue;
		error = trouble_row(at, mine_group, mine, theirs_group, theirs, trouble);
	}
	ce_group_free(mine_made);
	ce_group_free(theirs_made);
	if (error != 0)
		return error;

	/* Succeeded: the rows that differ. */
	return 0;
}

/* Adds one field's row where the two sides differ; a turn a side has not is left without rows. */
static int
trouble_row(
	size_t at,
	const struct ce_group *mine_group,
	const struct ce_event *mine,
	const struct ce_group *theirs_group,
	const struct ce_event *theirs,
	struct cal_trouble *trouble)
{
	struct cal_trouble_row *row;
	struct mj_value *mine_value;
	struct mj_value *theirs_value;
	int same;
	int error;

	if (mine == NULL || theirs == NULL || trouble->row_count >= CAL_TROUBLE_ROWS)
		return 0;

	/*
	 * Whether the two mean the same.  Times are compared as moments: the
	 * same moment in another zone reads the same on this computer.
	 */
	mine_value = NULL;
	theirs_value = NULL;
	same = 0;
	error = 0;
	if (trouble_fields[at].mark == CE_F_WHEN) {
		same = trouble_same_moments(mine, theirs);
	} else {
		error = trouble_value(mine_group, mine, trouble_fields[at].field, &mine_value);
		if (error == 0)
			error = trouble_value(theirs_group, theirs, trouble_fields[at].field, &theirs_value);
		if (error == 0)
			error = ce_field_same(trouble_fields[at].field, mine_value, &mine->start.clock, theirs_value, &theirs->start.clock, &same);
	}
	mj_free(mine_value);
	mj_free(theirs_value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || same)
		return 0;

	/* The words of each side. */
	row = &trouble->rows[trouble->row_count];
	row->label = trouble_fields[at].label;
	trouble_words(mine_group, mine, trouble_fields[at].mark, row->mine, sizeof(row->mine));
	trouble_words(theirs_group, theirs, trouble_fields[at].mark, row->theirs, sizeof(row->theirs));
	trouble->row_count++;

	/* Succeeded: the row is there. */
	return 0;
}

/* Tells whether two events start and end at the same moments, or on the same days. */
static int
trouble_same_moments(
	const struct ce_event *a,
	const struct ce_event *b)
{
	int64_t a_start;
	int64_t b_start;
	int64_t a_end;
	int64_t b_end;

	if (a->start.all_day != b->start.all_day)
		return 0;
	a_start = ce_when_instant(&a->start, NULL);
	b_start = ce_when_instant(&b->start, NULL);
	a_end = ce_when_instant(&a->end, NULL);
	b_end = ce_when_instant(&b->end, NULL);

	return a_start == b_start && a_end == b_end;
}

/*
 * The event a side shows for the change: the master, or the turn of the
 * name, made out of the series where the side has not changed it on its own.
 * NULL where the side has no such turn.
 */
static int
trouble_side(
	const struct ce_group *group,
	const char *name,
	const struct ce_event **event,
	struct ce_group **made)
{
	struct ce_group *kept;
	struct ce_group *part;
	struct ce_edit edit;
	int error;

	/* The event or the series; a turn of its own, or an event that happens once. */
	*made = NULL;
	*event = NULL;
	if (group == NULL || group->master == NULL)
		return 0;
	if (name[0] == '\0') {
		*event = group->master;
		return 0;
	}
	*event = trouble_turn(group, name);
	if (*event != NULL)
		return 0;
	if (group->rule_count == 0U && group->date_count == 0U && group->turn_count == 0U && group->change_count == 0U) {
		*event = group->master;
		return 0;
	}

	/* An edit of no field makes the turn without changing any value. */
	edit.event = group->master;
	edit.fields = 0U;
	edit.rule = NULL;
	kept = NULL;
	part = NULL;
	error = ce_group_change(group, CE_REACH_ONE, name, &edit, NULL, &kept, &part);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	ce_group_free(part);
	*made = kept;
	*event = trouble_turn(kept, name);

	/* Succeeded: the turn, or none. */
	return 0;
}

/* A turn of a series that was changed or spread on its own, by name; NULL for none. */
static const struct ce_event *
trouble_turn(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	for (at = 0U; at < group->change_count; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			return group->changes[at];
	}
	for (at = 0U; at < group->turn_count; at++) {
		order = strcmp(group->turns[at]->original, name);
		if (order == 0)
			return group->turns[at];
	}

	return NULL;
}

/* A side's value of a field as a change carries it; the rules are given as lines. */
static int
trouble_value(
	const struct ce_group *group,
	const struct ce_event *event,
	const char *field,
	struct mj_value **value)
{
	const char *lines[4];
	char text[4][512];
	size_t at;
	int error;

	/* The rules as the lines of a file. */
	for (at = 0U; at < group->rule_count && at < 4U; at++) {
		(void)snprintf(text[at], sizeof(text[at]), "RRULE:%s", group->rule_text[at]);
		lines[at] = text[at];
	}
	error = ce_field_value(event, lines, at, field, value);
	if (error != 0)
		return error;

	/* Succeeded: the value is the caller's. */
	return 0;
}

/* The words of a side's field. */
static void
trouble_words(
	const struct ce_group *group,
	const struct ce_event *event,
	unsigned mark,
	char *text,
	size_t room)
{
	struct cal_repeat_form form;
	struct cal_date date;
	struct cal_date anchor;
	const char *value;
	char special[48];
	int minute;
	int alarm;

	value = "";
	switch (mark) {
	case CE_F_TITLE:
		value = event->title;
		break;
	case CE_F_PLACE:
		value = event->place;
		break;
	case CE_F_NOTES:
		value = event->notes;
		break;
	case CE_F_WHEN:
		trouble_when(event, text, room);
		return;
	case CE_F_RULE:
		editor_shown(&event->start, &date, &minute);
		editor_rule_form(group, &date, &form, &anchor, special, sizeof(special));
		editor_repeat_words(form.kind, &anchor, form.last, special, text, room);
		return;
	default:
		alarm = CAL_ALARM_KEEP;
		if ((event->marks & CE_ALARM_DEFAULT) == 0U && event->alarm_count == 0U)
			alarm = CAL_ALARM_NONE;
		else if ((event->marks & CE_ALARM_DEFAULT) == 0U && event->alarm_count == 1U)
			alarm = event->alarms[0];
		editor_alarm_words(event, event->start.all_day, alarm, text, room);
		return;
	}
	if (value == NULL)
		value = "";
	(void)snprintf(text, room, "%s", value);
}

/* The day and times of a side, the day on its own line. */
static void
trouble_when(
	const struct ce_event *event,
	char *text,
	size_t room)
{
	struct cal_date start;
	struct cal_date end;
	char first[96];
	char last[96];
	char from[16];
	char to[16];
	int minute;
	int end_minute;
	int same;

	/* The start and end as shown. */
	editor_shown(&event->start, &start, &minute);
	editor_values_end(event, &end, &end_minute);
	same = cal_same_day(&start, &end);
	editor_long_date(first, sizeof(first), &start);
	editor_long_date(last, sizeof(last), &end);
	(void)snprintf(from, sizeof(from), "%02d:%02d", minute / 60, minute % 60);
	(void)snprintf(to, sizeof(to), "%02d:%02d", end_minute / 60, end_minute % 60);

	/* Whole days, one day's times, or times over days. */
	if (event->start.all_day && same) {
		(void)snprintf(text, room, "%s", first);
	} else if (event->start.all_day) {
		(void)kl_tr_format(text, room, kl_tr("{1} to {2}"), first, last, NULL);
	} else if (same) {
		(void)snprintf(text, room, "%s\n", first);
		(void)kl_tr_format(text + strlen(text), room - strlen(text), kl_tr("{1} to {2}"), from, to, NULL);
	} else {
		(void)kl_tr_format(text, room, kl_tr("{1} {2} to {3} {4}"), first, from, last, to, NULL);
	}
}

/* What using this computer's side tells the others, asked as before a change or removal. */
static void
trouble_asks(
	const struct ca_refused *refused,
	struct cal_trouble *trouble)
{
	struct cal_tell tell;
	unsigned reach;
	int remove;

	if (trouble->kind != CAL_TROUBLE_CHANGED && trouble->kind != CAL_TROUBLE_JOINED && trouble->kind != CAL_TROUBLE_REMOVAL)
		return;

	/* The turn alone or the series, and a removal or a change of the fields. */
	reach = CE_REACH_ALL;
	if (refused->name[0] != '\0')
		reach = CE_REACH_ONE;
	remove = refused->op == CE_OP_DELETE || refused->op == CE_OP_DELETE_ONE;
	cal_tell_of(refused->theirs, reach, refused->name, remove, refused->fields, &tell);
	trouble->asks_tell = (int)tell.what;
	trouble->people = tell.people;
	trouble->quiet = tell.quiet;
}

/* The service's details as lines, where the change kept them and they can be read. */
static int
trouble_detail(
	const struct ca_refused *refused,
	struct cal_trouble *trouble)
{
	struct ol_detail detail;
	char *lines;
	int error;

	if (refused->detail == NULL)
		return 0;
	error = ol_detail_read(refused->detail, &detail);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	lines = calloc(1U, TROUBLE_DETAIL);
	if (lines == NULL)
		return ENOMEM;
	(void)ol_detail_lines(&detail, lines, TROUBLE_DETAIL);
	if (lines[0] == '\0') {
		free(lines);
		return 0;
	}
	trouble->detail = lines;

	/* Succeeded: the lines are the item's. */
	return 0;
}
