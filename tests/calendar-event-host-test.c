/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's events and series (core/event.c, core/event-ics.c).
 *
 * A file is read into groups, a group is changed or removed at each of the
 * three reaches, the change is written back into the file, and the file is
 * read again.  The turns are compared with a plain list that is edited
 * directly, the groups read back with the groups that were wanted, and the
 * lines nobody touched with their old bytes.
 */

#include "userland/desktop/calendar/core/event.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most turns a list holds. */
#define TEST_TURN_MAX 256

/* One turn of the plain list. */
struct test_turn {
	char name[CE_NAME_ROOM];
	char title[64];
	char place[64];
	long long start;
	unsigned alarms;
};

/* A list of turns. */
struct test_list {
	struct test_turn turns[TEST_TURN_MAX];
	size_t count;
};

static int failures;
static unsigned rows;
static const char *current_case = "";

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;
	failures++;
	if (failures <= 40)
		printf("FAIL line %d [%s]: %s\n", line, current_case, text);
}

/* Reads one file, which must be readable. */
static struct ce_ics *
test_ics(
	const char *text)
{
	struct ce_ics *ics;
	int error;

	ics = NULL;
	error = ce_ics_read(text, strlen(text), &ics);
	CHECK(error == 0);
	return ics;
}

/* Gives the bytes of a file, to be freed. */
static char *
test_text(
	struct ce_ics *ics)
{
	char *text;
	char *copy;
	size_t length;
	int error;

	error = ce_ics_write(ics, &text, &length);
	CHECK(error == 0);
	if (error != 0)
		return strdup("");
	copy = malloc(length + 1);
	memcpy(copy, text, length);
	copy[length] = '\0';
	free(text);
	return copy;
}

/* Reads the groups of a file, which must be count of them. */
static struct ce_group **
test_groups(
	struct ce_ics *ics,
	size_t wanted)
{
	struct ce_group **groups;
	size_t count;
	int error;

	groups = NULL;
	count = 0;
	error = ce_ics_groups(ics, &groups, &count);
	CHECK(error == 0);
	CHECK(count == wanted);
	if (count != wanted) {
		printf("     groups: %zu, wanted %zu\n", count, wanted);
		exit(1);
	}
	return groups;
}

/* Adds one turn of a listing to a list. */
static int
test_turn_add(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_list *list;
	struct test_turn *made;

	(void)end;
	list = context;
	if (list->count >= TEST_TURN_MAX)
		return 1;
	made = &list->turns[list->count++];
	memset(made, 0, sizeof(*made));
	memcpy(made->name, turn->name, CE_NAME_ROOM);
	snprintf(made->title, sizeof(made->title), "%s", event->title != NULL ? event->title : "");
	snprintf(made->place, sizeof(made->place), "%s", event->place != NULL ? event->place : "");
	made->start = (long long)turn->instant;
	made->alarms = event->alarm_count;
	return 0;
}

/* Lists every turn of a group over five years. */
static void
test_list_of(
	const struct ce_group *group,
	struct test_list *list)
{
	struct ce_time clock;
	int64_t from;
	int64_t to;
	unsigned partly;
	int error;

	memset(&clock, 0, sizeof(clock));
	clock.year = 2025;
	clock.month = 1;
	clock.day = 1;
	from = ce_zone_instant(ce_zone_utc(), &clock, NULL);
	clock.year = 2030;
	to = ce_zone_instant(ce_zone_utc(), &clock, NULL);
	error = ce_group_each(group, from, to, ce_zone_utc(), test_turn_add, list, &partly);
	CHECK(error == 0);
}

/* Orders turns by start, then title. */
static int
test_turn_order(
	const void *a,
	const void *b)
{
	const struct test_turn *first;
	const struct test_turn *second;

	first = a;
	second = b;
	if (first->start != second->start)
		return first->start < second->start ? -1 : 1;
	return strcmp(first->title, second->title);
}

/* Compares two lists by what a user sees: start, title, place, alarms. */
static void
test_lists_same(
	struct test_list *wanted,
	struct test_list *got)
{
	size_t i;
	int same;

	qsort(wanted->turns, wanted->count, sizeof(wanted->turns[0]), test_turn_order);
	qsort(got->turns, got->count, sizeof(got->turns[0]), test_turn_order);
	CHECK(wanted->count == got->count);
	same = wanted->count == got->count;
	for (i = 0; same && i < wanted->count; i++) {
		same = wanted->turns[i].start == got->turns[i].start &&
		       strcmp(wanted->turns[i].title, got->turns[i].title) == 0 &&
		       strcmp(wanted->turns[i].place, got->turns[i].place) == 0 &&
		       wanted->turns[i].alarms == got->turns[i].alarms;
	}
	CHECK(same);
	if (!same) {
		for (i = 0; i < wanted->count || i < got->count; i++) {
			if (i < wanted->count)
				printf("     wanted %s %lld %s/%s %u", wanted->turns[i].name, wanted->turns[i].start,
				       wanted->turns[i].title, wanted->turns[i].place, wanted->turns[i].alarms);
			if (i < got->count)
				printf("   got %s %lld %s/%s %u", got->turns[i].name, got->turns[i].start,
				       got->turns[i].title, got->turns[i].place, got->turns[i].alarms);
			printf("\n");
		}
	}
}

/* A series' file with lines nothing here reads. */
static void
test_series_text(
	char *text,
	size_t room,
	const char *rule,
	unsigned extras)
{
	snprintf(text, room,
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\nX-WR-CALNAME:Mine\r\n"
		"BEGIN:VEVENT\r\nUID:series\r\nDTSTAMP:20260101T000000Z\r\nDTSTART;TZID=Asia/Tokyo:20260302T090000\r\n"
		"DTEND;TZID=Asia/Tokyo:20260302T100000\r\nRRULE:%s\r\nSUMMARY:Meet\r\nLOCATION:Room\r\n"
		"ATTACH:https://example.com/a\r\nX-CUSTOM;X-P=1:kept as it is\r\nSEQUENCE:3\r\n%s%s"
		"END:VEVENT\r\n%sEND:VCALENDAR\r\n",
		rule,
		(extras & 1U) != 0 ? "EXDATE;TZID=Asia/Tokyo:20260316T090000\r\n" : "",
		(extras & 4U) != 0 ? "RDATE;TZID=Asia/Tokyo:20260312T130000\r\n" : "",
		(extras & 2U) != 0 ?
		"BEGIN:VEVENT\r\nUID:series\r\nRECURRENCE-ID;TZID=Asia/Tokyo:20260323T090000\r\n"
		"DTSTART;TZID=Asia/Tokyo:20260324T110000\r\nDTEND;TZID=Asia/Tokyo:20260324T120000\r\n"
		"SUMMARY:Own title\r\nLOCATION:Room\r\nX-OF-CHANGE:kept\r\nEND:VEVENT\r\n" : "");
}

/* The edits of the table. */
enum test_edit_kind {
	TEST_TITLE,
	TEST_PLACE,
	TEST_HOUR,
	TEST_DAY,
	TEST_ALARM,
	TEST_REMOVE,
	TEST_EDIT_COUNT
};

/* Makes the values of one edit of the turn that was opened. */
static void
test_edit_make(
	const struct ce_group *group,
	const char *name,
	enum test_edit_kind kind,
	struct ce_edit *edit,
	struct ce_event **values)
{
	struct ce_event *event;
	struct ce_time clock;
	const struct ce_event *opened;
	size_t i;
	int all_day;
	int changed;

	opened = group->master;
	changed = 0;
	for (i = 0; i < group->change_count; i++) {
		if (strcmp(group->changes[i]->original, name) == 0) {
			opened = group->changes[i];
			changed = 1;
		}
	}
	CHECK(ce_event_copy(opened, &event) == 0);
	if (changed == 0) {
		CHECK(ce_name_read(name, &clock, &all_day) == 0);
		event->start.clock = clock;
		event->end.clock = clock;
		ce_clock_add(&event->end.clock, 0, 3600);
	}

	memset(edit, 0, sizeof(*edit));
	edit->event = event;
	switch (kind) {
	case TEST_TITLE:
		edit->fields = CE_F_TITLE;
		ce_event_text(&event->title, "Renamed");
		break;
	case TEST_PLACE:
		edit->fields = CE_F_PLACE;
		ce_event_text(&event->place, "Hall");
		break;
	case TEST_HOUR:
		edit->fields = CE_F_WHEN;
		ce_clock_add(&event->start.clock, 0, 3600);
		ce_clock_add(&event->end.clock, 0, 3600);
		break;
	case TEST_DAY:
		edit->fields = CE_F_WHEN;
		ce_clock_add(&event->start.clock, 1, 0);
		ce_clock_add(&event->end.clock, 1, 0);
		break;
	case TEST_ALARM:
		edit->fields = CE_F_ALARMS;
		event->alarms[0] = 30;
		event->alarm_count = 1;
		event->marks &= ~(CE_ALARM_UNWRITTEN | CE_ALARM_NONE);
		break;
	default:
		break;
	}
	*values = event;
}

/* Edits the plain list the way the reach says. */
static void
test_model(
	struct test_list *list,
	unsigned reach,
	const char *name,
	enum test_edit_kind kind)
{
	struct test_turn *turn;
	size_t i;
	size_t kept;
	int hit;
	int own;

	kept = 0;
	for (i = 0; i < list->count; i++) {
		turn = &list->turns[i];
		if (reach == CE_REACH_ONE)
			hit = strcmp(turn->name, name) == 0;
		else if (reach == CE_REACH_LATER)
			hit = strcmp(turn->name, name) >= 0;
		else
			hit = 1;

		if (hit && kind == TEST_REMOVE)
			continue;
		if (hit) {
			/* A changed turn keeps what it made its own. */
			own = strcmp(turn->title, "Own title") == 0 && reach != CE_REACH_ONE;
			if (kind == TEST_TITLE && !own)
				snprintf(turn->title, sizeof(turn->title), "Renamed");
			if (kind == TEST_PLACE)
				snprintf(turn->place, sizeof(turn->place), "Hall");
			if (kind == TEST_HOUR && !own)
				turn->start += 3600;
			if (kind == TEST_DAY && !own)
				turn->start += 86400;
			if (kind == TEST_ALARM)
				turn->alarms = 1;
		}
		list->turns[kept++] = *turn;
	}
	list->count = kept;
}

/* Checks that the lines nothing was asked to touch are still there. */
static void
test_kept_lines(
	const char *text,
	unsigned extras)
{
	CHECK(strstr(text, "X-WR-CALNAME:Mine\r\n") != NULL);
	CHECK(strstr(text, "ATTACH:https://example.com/a\r\n") != NULL);
	CHECK(strstr(text, "X-CUSTOM;X-P=1:kept as it is\r\n") != NULL);
	CHECK(strstr(text, "DTSTART;TZID=Asia/Tokyo:") != NULL);
	(void)extras;
}

/* One row of the table: change, write, read back, compare. */
static void
test_row(
	const char *rule,
	unsigned extras,
	unsigned reach,
	size_t turn,
	enum test_edit_kind kind)
{
	static struct test_list wanted;
	static struct test_list got;
	static char label[256];
	static char text[4096];
	struct ce_ics *ics;
	struct ce_ics *fresh;
	struct ce_group **groups;
	struct ce_group **again;
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_event *values;
	struct ce_edit edit;
	struct test_list before_list;
	char name[CE_NAME_ROOM];
	char *written;
	char *second;
	size_t count;
	int error;

	rows++;
	test_series_text(text, sizeof(text), rule, extras);
	ics = test_ics(text);
	groups = test_groups(ics, 1);

	before_list.count = 0;
	test_list_of(groups[0], &before_list);
	CHECK(turn < before_list.count);
	memcpy(name, before_list.turns[turn].name, CE_NAME_ROOM);
	snprintf(label, sizeof(label), "%s extras %u reach %u turn %s edit %d", rule, extras, reach, name, (int)kind);
	current_case = label;

	wanted = before_list;
	test_model(&wanted, reach, name, kind);

	values = NULL;
	kept = NULL;
	made = NULL;
	if (kind == TEST_REMOVE) {
		error = ce_group_remove(groups[0], reach, name, &kept);
	} else {
		test_edit_make(groups[0], name, kind, &edit, &values);
		error = ce_group_change(groups[0], reach, name, &edit, "later-part", &kept, &made);
	}

	/* A turn that is not the rule's own cannot part a series. */
	if (error == ENOTSUP && reach == CE_REACH_LATER && (extras & 4U) != 0) {
		ce_event_free(values);
		ce_groups_free(groups, 1);
		ce_ics_free(ics);
		return;
	}
	CHECK(error == 0);
	if (error != 0) {
		printf("     error %d\n", error);
		ce_event_free(values);
		ce_groups_free(groups, 1);
		ce_ics_free(ics);
		return;
	}

	got.count = 0;
	if (kept != NULL)
		test_list_of(kept, &got);
	if (made != NULL)
		test_list_of(made, &got);
	test_lists_same(&wanted, &got);

	/* The later part gets its own file first, then the old file changes. */
	fresh = NULL;
	if (made != NULL) {
		error = ce_ics_split(ics, groups[0], made, 1800000000, &fresh);
		CHECK(error == 0);
	}
	error = ce_ics_apply(ics, groups[0], kept, 1800000000);
	CHECK(error == 0);
	written = test_text(ics);

	got.count = 0;
	if (kept != NULL) {
		test_kept_lines(written, extras);
		count = 0;
		again = NULL;
		CHECK(ce_ics_groups(ics, &again, &count) == 0);
		CHECK(count == 1);
		if (count == 1) {
			CHECK(ce_group_same(again[0], kept) == 1);
			test_list_of(again[0], &got);
		}
		ce_groups_free(again, count);

		/* The same group again changes no byte. */
		if (count == 1) {
			CHECK(ce_ics_groups(ics, &again, &count) == 0);
			CHECK(ce_ics_apply(ics, again[0], again[0], 1900000000) == 0);
			second = test_text(ics);
			CHECK(strcmp(written, second) == 0);
			free(second);
			ce_groups_free(again, count);
		}
	} else {
		CHECK(strstr(written, "BEGIN:VEVENT") == NULL);
	}
	if (fresh != NULL) {
		free(written);
		written = test_text(fresh);
		test_kept_lines(written, extras);
		CHECK(strstr(written, "UID:series\r\n") == NULL);
		count = 0;
		again = NULL;
		CHECK(ce_ics_groups(fresh, &again, &count) == 0);
		CHECK(count == 1);
		if (count == 1) {
			CHECK(ce_group_same(again[0], made) == 1);
			test_list_of(again[0], &got);
		}
		ce_groups_free(again, count);
		ce_ics_free(fresh);
	}
	test_lists_same(&wanted, &got);

	free(written);
	ce_event_free(values);
	ce_group_free(kept);
	ce_group_free(made);
	ce_groups_free(groups, 1);
	ce_ics_free(ics);
}

/* Every rule, extra, reach, turn and edit of the table. */
static void
test_table(void)
{
	static const char *const rules[] = {
		"FREQ=WEEKLY;COUNT=8",
		"FREQ=WEEKLY;UNTIL=20260427T000000Z",
		"FREQ=WEEKLY;BYDAY=MO;COUNT=8",
		"FREQ=WEEKLY;BYDAY=MO;UNTIL=20260427T000000Z"
	};
	size_t r;
	unsigned extras;
	unsigned reach;
	size_t turn;
	int kind;

	for (r = 0; r < sizeof(rules) / sizeof(rules[0]); r++) {
		for (extras = 0; extras < 8; extras++) {
			for (reach = CE_REACH_ONE; reach <= CE_REACH_ALL; reach++) {
				for (turn = 0; turn <= 4; turn += 4) {
					for (kind = 0; kind < TEST_EDIT_COUNT; kind++)
						test_row(rules[r], extras, reach, turn, (enum test_edit_kind)kind);
				}
			}
		}
	}
}

/* The forms other programs write are read. */
static void
test_reading(void)
{
	static const char text[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Office Time\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\n"
		"TZOFFSETFROM:+0900\r\nTZOFFSETTO:+0900\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:a\r\nDTSTART;TZID=Office Time:20270108T140000\r\nDURATION:PT1H30M\r\nSUMMARY:A\\, b\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nSUMMARY:Alarm title\r\nEND:VALARM\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:b\r\nDTSTART;VALUE=DATE:20270108\r\nSUMMARY:Day\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:c\r\nDTSTART:20270108T140060\r\nDTEND:broken\r\nSUMMARY:Broken end\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:d\r\nRECURRENCE-ID:20270108T1400\r\nDTSTART:20270108T1500\r\nSUMMARY:Orphan\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:e\r\nDTSTART:20270104T100000Z\r\nRRULE:FREQ=DAILY;COUNT=5\r\nEXDATE:20270105T100000Z\r\nSUMMARY:E\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:e\r\nRECURRENCE-ID:20270106T100000Z\r\nSTATUS:CANCELLED\r\nDTSTART:20270106T100000Z\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:f\r\nSTATUS:CANCELLED\r\nDTSTART:20270106T100000Z\r\nSUMMARY:Gone\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nDTSTART;TZID=Tokyo Standard Time:20270110T090000\r\nSUMMARY:No uid\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct ce_ics *ics;
	struct ce_group **groups;
	struct ce_group **again;
	struct ce_group *copy;
	struct test_list list;
	char *written;
	size_t count;

	current_case = "reading";
	ics = test_ics(text);
	groups = test_groups(ics, 6);

	CHECK(strcmp(groups[0]->master->title, "A, b") == 0);
	CHECK(groups[0]->master->start.zone != NULL);
	CHECK(groups[0]->master->start.clock.hour == 14);
	CHECK(groups[0]->master->end.clock.hour == 15 && groups[0]->master->end.clock.minute == 30);
	CHECK(groups[0]->master->alarm_count == 1 && groups[0]->master->alarms[0] == 15);
	CHECK(groups[1]->master->start.all_day == 1 && groups[1]->master->end.clock.day == 9);
	CHECK(groups[2]->master->start.clock.second == 59);
	CHECK((groups[2]->master->marks & CE_END_UNREAD) != 0);
	CHECK((groups[2]->master->can & CE_CAN_WHEN) == 0);
	CHECK(strcmp(groups[3]->master->original, "20270108T140000") == 0);
	CHECK(groups[4]->gone_count == 2);
	list.count = 0;
	test_list_of(groups[4], &list);
	CHECK(list.count == 3);
	CHECK(strcmp(groups[5]->master->title, "No uid") == 0);
	CHECK(groups[5]->master->start.zone != NULL);

	/* A change to one event leaves every other one's bytes alone. */
	CHECK(ce_group_copy(groups[5], &copy) == 0);
	CHECK(ce_event_text(&copy->master->title, "Renamed") == 0);
	CHECK(ce_ics_apply(ics, groups[5], copy, 1800000000) == 0);
	written = test_text(ics);
	CHECK(strstr(written, "BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nSUMMARY:Alarm title\r\n") != NULL);
	CHECK(strstr(written, "SUMMARY:A\\, b\r\n") != NULL);
	CHECK(strstr(written, "DURATION:PT1H30M\r\n") != NULL);
	CHECK(strstr(written, "DTSTART;TZID=Tokyo Standard Time:20270110T090000\r\nSUMMARY:Renamed\r\n") != NULL);
	free(written);

	/* What the file no longer holds cannot be changed. */
	CHECK(ce_ics_apply(ics, groups[5], copy, 1800000000) == ESTALE);
	ce_group_free(copy);
	ce_groups_free(groups, 6);

	/* An event is removed with every component it has. */
	groups = test_groups(ics, 6);
	CHECK(ce_ics_apply(ics, groups[4], NULL, 1800000000) == 0);
	count = 0;
	again = NULL;
	CHECK(ce_ics_groups(ics, &again, &count) == 0);
	CHECK(count == 5);
	ce_groups_free(again, count);
	written = test_text(ics);
	CHECK(strstr(written, "UID:e") == NULL);
	free(written);
	ce_groups_free(groups, 6);
	ce_ics_free(ics);
}

/* A new file holds the group it was made of. */
static void
test_new(void)
{
	static char text[4096];
	struct ce_ics *ics;
	struct ce_ics *fresh;
	struct ce_group **groups;
	struct ce_group **again;
	char *written;
	size_t count;

	current_case = "new";
	test_series_text(text, sizeof(text), "FREQ=WEEKLY;COUNT=8", 7);
	ics = test_ics(text);
	groups = test_groups(ics, 1);
	fresh = NULL;
	CHECK(ce_ics_new(groups[0], 1800000000, &fresh) == 0);
	if (fresh != NULL) {
		written = test_text(fresh);
		CHECK(strstr(written, "BEGIN:VTIMEZONE") != NULL);
		CHECK(strstr(written, "PRODID:-//Keiland//Calendar//EN") != NULL);
		count = 0;
		again = NULL;
		CHECK(ce_ics_groups(fresh, &again, &count) == 0);
		CHECK(count == 1);
		if (count == 1) {
			CHECK(strcmp(again[0]->master->title, "Meet") == 0);
			CHECK(again[0]->change_count == 1 && again[0]->gone_count == 1 && again[0]->date_count == 1);
			CHECK(strcmp(again[0]->changes[0]->title, "Own title") == 0);
		}
		ce_groups_free(again, count);
		free(written);
		ce_ics_free(fresh);
	}
	ce_groups_free(groups, 1);
	ce_ics_free(ics);
}

/* Changes all of a one-event file and gives the turns that come of it. */
static void
test_move(
	const char *rule,
	const char *start,
	int64_t seconds,
	struct test_list *list)
{
	static char text[1024];
	struct ce_ics *ics;
	struct ce_group **groups;
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_event *values;
	struct ce_edit edit;

	snprintf(text, sizeof(text),
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:m\r\nDTSTART:%s\r\nRRULE:%s\r\nSUMMARY:M\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		start, rule);
	ics = test_ics(text);
	groups = test_groups(ics, 1);
	CHECK(ce_event_copy(groups[0]->master, &values) == 0);
	ce_clock_add(&values->start.clock, 0, seconds);
	ce_clock_add(&values->end.clock, 0, seconds);
	memset(&edit, 0, sizeof(edit));
	edit.event = values;
	edit.fields = CE_F_WHEN;
	kept = NULL;
	made = NULL;
	CHECK(ce_group_change(groups[0], CE_REACH_ALL, NULL, &edit, NULL, &kept, &made) == 0);
	CHECK(ce_ics_apply(ics, groups[0], kept, 1800000000) == 0);
	ce_groups_free(groups, 1);
	groups = test_groups(ics, 1);
	list->count = 0;
	test_list_of(groups[0], list);
	ce_group_free(kept);
	ce_event_free(values);
	ce_groups_free(groups, 1);
	ce_ics_free(ics);
}

/* The bound of a series moves with it. */
static void
test_until(void)
{
	static struct test_list list;

	current_case = "until";

	/* UNTIL at the last turn's start: an hour or a day later keeps the count. */
	test_move("FREQ=WEEKLY;UNTIL=20260316T090000", "20260302T090000", 3600, &list);
	CHECK(list.count == 3);
	test_move("FREQ=WEEKLY;UNTIL=20260316T090000", "20260302T090000", 86400, &list);
	CHECK(list.count == 3);

	/* The second Tuesday moved to the second Monday ends on 14 September. */
	test_move("FREQ=MONTHLY;BYDAY=2TU;UNTIL=20260908T090000", "20260113T090000", -86400, &list);
	CHECK(list.count == 9);
	CHECK(list.count == 9 && strcmp(list.turns[8].name, "20260914T090000") == 0);
}

int
main(void)
{
	test_reading();
	test_new();
	test_until();
	test_table();
	printf("table: %u rows\n", rows);

	if (failures != 0) {
		printf("calendar-event: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendar-event: PASS\n");
	return 0;
}
