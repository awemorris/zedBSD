/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the waiting changes laid over an event (core/overlay.c).
 *
 * The changes are made with core/change.c, given the states the queue would
 * give them, and laid over the series; what is shown is compared with the
 * same operations run on the series itself.
 */

#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The key and etag every operation is run with. */
#define TEST_KEY "i/0123456789abcdef/m"
#define TEST_ETAG "etag-1"
#define TEST_STREAM "0123456789abcdef"

/* The most items a series takes, the range listed and the turns kept. */
#define TEST_ITEM_MAX 8
#define TEST_FROM 1798000000LL
#define TEST_TO 1809000000LL
#define TEST_HIT_MAX 32

/* A time of Tokyo as the record writes it. */
#define TOKYO(clock) "{\"t\":\"" clock "\",\"z\":\"Asia/Tokyo\"}"

/* The words that allow every change. */
#define CAN_ALL "[\"change\",\"when\",\"notes\",\"delete\",\"answer\",\"alarm\"]"

/* The record of the weekly series, on Tuesdays from 5 January 2027. */
#define SERIES_HEAD "{\"v\":1,\"kind\":\"series\",\"id\":\"m\",\"uid\":\"u1\",\"title\":\"Standup\",\"can\":" CAN_ALL "," \
	"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000")
#define WEEKLY_RULE "RRULE:FREQ=WEEKLY;BYDAY=TU;UNTIL=20270223T010000Z"

/* The series with 26 January left out, 12 January removed and 2 February changed. */
#define SERIES_S SERIES_HEAD ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270126T100000\"]}"
#define GONE_S "{\"v\":1,\"kind\":\"gone\",\"id\":\"g\",\"series\":\"" TEST_KEY "\",\"original\":\"20270112T100000\"}"
#define CHANGE_S "{\"v\":1,\"kind\":\"change\",\"id\":\"c\",\"series\":\"" TEST_KEY "\",\"original\":\"20270202T100000\",\"title\":\"Late\",\"can\":" CAN_ALL "," \
	"\"start\":" TOKYO("20270202T150000") ",\"end\":" TOKYO("20270202T160000") "}"

/* The series with two added days and two removed days. */
#define SERIES_D SERIES_HEAD ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270112T100000,20270202T100000\"," \
	"\"RDATE;TZID=Asia/Tokyo:20270114T100000,20270128T100000\"]}"

/* A creation of a weekly series from 19 January, with more members of its event. */
#define CREATE_D(rules, members) "{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Sync\",\"place\":\"\",\"notes\":\"\"," \
	"\"when\":{\"start\":" TOKYO("20270119T100000") ",\"end\":" TOKYO("20270119T110000") "},\"rules\":[" rules "],\"alarms\":[]," members "}}"

/* The rule of that series. */
#define RULE_D "\"" WEEKLY_RULE "\""

/* One spread turn of the series. */
#define TURN(id, original, end) "{\"v\":1,\"kind\":\"turn\",\"id\":\"" id "\",\"series\":\"" TEST_KEY "\",\"original\":\"" original "\"," \
	"\"start\":" TOKYO(original) ",\"end\":" TOKYO(end) "}"

/* The turns a group showed, in order. */
struct test_hits {
	size_t count;
	char name[TEST_HIT_MAX][CE_NAME_ROOM];
	char title[TEST_HIT_MAX][32];
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static struct ce_group *test_group(const char *const *texts, size_t count);
static struct ce_group *test_series_s(void);
static struct ce_group *test_series(const char *text);
static struct ce_target test_target(const struct ce_group *group);
static void test_time(struct ce_when *when, const char *name);
static struct ce_event *test_event(const struct ce_group *group, const char *start, const char *end);
static struct ce_group *test_lay(const struct ce_group *base, struct ol_change **changes, size_t count, unsigned *marks);
static void test_list(const struct ce_group *group, struct test_hits *hits);
static int test_hit(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_edit(const struct ce_group *group, unsigned reach, const char *name, struct ce_event *event, unsigned fields, const char *rule, struct ce_changes *changes);
static void test_kept(const struct ce_group *group, unsigned reach, const char *name, struct ce_event *event, unsigned fields, const char *rule, struct ce_group **kept);
static void test_none(void);
static void test_create(void);
static void test_move(void);
static void test_once(void);
static void test_split(void);
static void test_one(void);
static void test_hidden(void);
static void test_broken(void);
static void test_spread(void);
static void test_many(void);
static void test_split_days(void);
static void test_days_broken(void);
static void test_join_days(const struct test_hits *all, const struct test_hits *first, const struct test_hits *second);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_none();
	test_create();
	test_move();
	test_once();
	test_split();
	test_one();
	test_hidden();
	test_broken();
	test_spread();
	test_many();
	test_split_days();
	test_days_broken();

	if (failures != 0) {
		printf("calendar-overlay: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("calendar-overlay: PASS\n");
	return 0;
}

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
		printf("FAIL line %d: %s\n", line, text);
}

/* Reads the records and puts them together as a series. */
static struct ce_group *
test_group(
	const char *const *texts,
	size_t count)
{
	struct ce_item *items[TEST_ITEM_MAX];
	const struct ce_item *given[TEST_ITEM_MAX];
	struct ce_group *group;
	size_t at;
	int error;

	for (at = 0; at < count; at++) {
		items[at] = NULL;
		error = ce_item_read(texts[at], strlen(texts[at]), &items[at]);
		CHECK(error == 0);
		if (error != 0)
			exit(1);
		given[at] = items[at];
	}
	group = NULL;
	error = ce_items_group(given, count, &group);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	for (at = 0; at < count; at++)
		ce_item_free(items[at]);
	return group;
}

/* Makes the series S. */
static struct ce_group *
test_series_s(void)
{
	const char *texts[3];

	texts[0] = SERIES_S;
	texts[1] = GONE_S;
	texts[2] = CHANGE_S;
	return test_group(texts, 3);
}

/* Puts one record together. */
static struct ce_group *
test_series(
	const char *text)
{
	return test_group(&text, 1);
}

/* Describes the event an operation is run on. */
static struct ce_target
test_target(
	const struct ce_group *group)
{
	struct ce_target target;

	target.group = group;
	target.key = TEST_KEY;
	target.etag = TEST_ETAG;
	target.last = NULL;
	return target;
}

/* Sets one time to a clock of Tokyo. */
static void
test_time(
	struct ce_when *when,
	const char *name)
{
	int error;

	memset(when, 0, sizeof(*when));
	error = ce_name_read(name, &when->clock, &when->all_day);
	CHECK(error == 0);
	strcpy(when->zone_name, "Asia/Tokyo");
	when->zone = ce_zone_named("Asia/Tokyo");
	when->instant = CE_NO_INSTANT;
}

/* Copies the master as the editor holds it, at a turn's times. */
static struct ce_event *
test_event(
	const struct ce_group *group,
	const char *start,
	const char *end)
{
	struct ce_event *event;
	int error;

	event = NULL;
	error = ce_event_copy(group->master, &event);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	test_time(&event->start, start);
	test_time(&event->end, end);
	return event;
}

/* Lays changes over a series and checks that the base is left alone. */
static struct ce_group *
test_lay(
	const struct ce_group *base,
	struct ol_change **changes,
	size_t count,
	unsigned *marks)
{
	const struct ol_change *given[TEST_ITEM_MAX];
	struct ce_group *before;
	struct ce_group *shown;
	size_t at;
	int same;
	int error;

	for (at = 0; at < count; at++)
		given[at] = changes[at];
	before = NULL;
	if (base != NULL)
		CHECK(ce_group_copy(base, &before) == 0);
	shown = NULL;
	*marks = 99;
	error = ce_overlay(base, given, count, &shown, marks);
	CHECK(error == 0);
	if (base != NULL) {
		same = ce_group_same(base, before);
		CHECK(same == 1);
		CHECK(shown != base);
	}
	ce_group_free(before);
	return shown;
}

/* Lists the turns of a group over the range. */
static void
test_list(
	const struct ce_group *group,
	struct test_hits *hits)
{
	unsigned partly;
	int error;

	memset(hits, 0, sizeof(*hits));
	if (group == NULL)
		return;
	error = ce_group_each(group, TEST_FROM, TEST_TO, ce_zone_utc(), test_hit, hits, &partly);
	CHECK(error == 0);
}

/* Keeps one turn that the walk gave. */
static int
test_hit(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_hits *hits;

	(void)end;
	hits = context;
	if (hits->count >= TEST_HIT_MAX)
		return 1;
	strcpy(hits->name[hits->count], turn->name);
	snprintf(hits->title[hits->count], sizeof(hits->title[0]), "%s", event->title != NULL ? event->title : "");
	hits->count++;
	return 0;
}

/* Makes the changes of an edit, which must be made. */
static void
test_edit(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	struct ce_event *event,
	unsigned fields,
	const char *rule,
	struct ce_changes *changes)
{
	struct ce_target target;
	struct ce_edit edit;
	int error;

	target = test_target(group);
	edit.event = event;
	edit.fields = fields;
	edit.rule = rule;
	error = ce_change_edit(&target, reach, name, &edit, 0, changes);
	CHECK(error == 0);
	CHECK(changes->count != 0);
}

/* Runs the same edit on the series itself. */
static void
test_kept(
	const struct ce_group *group,
	unsigned reach,
	const char *name,
	struct ce_event *event,
	unsigned fields,
	const char *rule,
	struct ce_group **kept)
{
	struct ce_group *made;
	struct ce_edit edit;
	int error;

	edit.event = event;
	edit.fields = fields;
	edit.rule = rule;
	*kept = NULL;
	made = NULL;
	error = ce_group_change(group, reach, name, &edit, "kept", kept, &made);
	CHECK(error == 0);
	ce_group_free(made);
}

/* No change at all (C1). */
static void
test_none(void)
{
	struct ce_group *group;
	struct ce_group *shown;
	unsigned marks;

	group = test_series_s();
	shown = test_lay(group, NULL, 0, &marks);
	CHECK(shown != NULL && ce_group_same(shown, group) == 1);
	CHECK(marks == 0);
	ce_group_free(shown);

	shown = test_lay(NULL, NULL, 0, &marks);
	CHECK(shown == NULL);
	CHECK(marks == 0);
	ce_group_free(group);
}

/* A new event (C2). */
static void
test_create(void)
{
	static const char *const fields[] = { "title", "place", "notes", "when", "alarms" };
	const char *lines[1];
	struct ce_group *group;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ol_change *list[1];
	struct mj_value *wanted;
	struct mj_value *got;
	unsigned marks;
	unsigned can;
	size_t at;
	size_t pass;
	int same;
	int error;

	group = test_series_s();
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->place, "Room A") == 0);
	CHECK(ce_event_text(&event->notes, "bring it") == 0);
	event->alarms[0] = 15;
	event->alarm_count = 1;
	event->marks &= ~CE_ALARM_NONE;
	can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;

	/* Once, then weekly. */
	for (pass = 0; pass < 2; pass++) {
		if (pass == 0)
			error = ce_change_create(TEST_STREAM, event, NULL, NULL, &changes);
		else
			error = ce_change_create(TEST_STREAM, event, "FREQ=WEEKLY;BYDAY=TU", "copy", &changes);
		CHECK(error == 0);
		list[0] = &changes.change[0];
		shown = test_lay(NULL, list, 1, &marks);
		CHECK(shown != NULL);
		CHECK(marks == CE_WAITING);
		if (shown == NULL)
			continue;
		for (at = 0; at < sizeof(fields) / sizeof(fields[0]); at++) {
			wanted = NULL;
			got = NULL;
			same = 0;
			CHECK(ce_field_value(event, NULL, 0, fields[at], &wanted) == 0);
			CHECK(ce_field_value(shown->master, NULL, 0, fields[at], &got) == 0);
			CHECK(ce_field_same(fields[at], wanted, &event->start.clock, got, &shown->master->start.clock, &same) == 0);
			CHECK(same == 1);
			mj_free(wanted);
			mj_free(got);
		}
		CHECK(shown->master->can == can);
		CHECK(shown->rule_count == pass);
		if (pass == 1 && shown->rule_count == 1) {
			lines[0] = shown->rule_text[0];
			CHECK(strcmp(lines[0], "FREQ=WEEKLY;BYDAY=TU") == 0);
		}
		ce_group_free(shown);

		/* A creation the table has already is left alone. */
		shown = test_lay(group, list, 1, &marks);
		CHECK(shown != NULL && ce_group_same(shown, group) == 1);
		CHECK(marks == CE_WAITING);
		ce_group_free(shown);
		ce_changes_clear(&changes);
	}

	ce_event_free(event);
	ce_group_free(group);
}

/* A move of the whole series (C3). */
static void
test_move(void)
{
	struct ce_group *group;
	struct ce_group *kept;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ol_change *list[2];
	unsigned marks;
	size_t at;
	int found;

	group = test_series_s();
	event = test_event(group, "20270106T110000", "20270106T120000");
	test_edit(group, CE_REACH_ALL, "20270105T100000", event, CE_F_WHEN, NULL, &changes);
	test_kept(group, CE_REACH_ALL, "20270105T100000", event, CE_F_WHEN, NULL, &kept);
	list[0] = &changes.change[0];
	list[1] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, kept) == 1);
	CHECK(marks == CE_WAITING);
	if (shown != NULL) {
		found = 0;
		for (at = 0; at < shown->gone_count; at++) {
			if (strcmp(shown->gone[at], "20270113T110000") == 0 || strcmp(shown->gone[at], "20270127T110000") == 0)
				found++;
		}
		CHECK(found == 2);
		CHECK(shown->rule_count == 1 && strstr(shown->rule_text[0], "UNTIL=20270224T020000Z") != NULL);
	}
	ce_group_free(shown);

	/* The same change twice moves it once. */
	shown = test_lay(group, list, 2, &marks);
	CHECK(shown != NULL && ce_group_same(shown, kept) == 1);
	ce_group_free(shown);

	ce_changes_clear(&changes);
	ce_group_free(kept);
	ce_event_free(event);
	ce_group_free(group);
}

/* Stopping and starting to repeat (C4). */
static void
test_once(void)
{
	struct ce_group *group;
	struct ce_group *single;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ol_change *list[1];
	unsigned marks;

	group = test_series_s();
	event = test_event(group, "20270105T100000", "20270105T110000");
	test_edit(group, CE_REACH_ALL, NULL, event, CE_F_RULE, "", &changes);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL);
	if (shown != NULL) {
		CHECK(shown->rule_count == 0);
		CHECK(shown->gone_count == 0);
		CHECK(shown->change_count == 0);
		CHECK(shown->date_count == 0);
	}
	ce_group_free(shown);
	ce_changes_clear(&changes);

	single = test_series("{\"v\":1,\"kind\":\"one\",\"id\":\"m\",\"title\":\"Standup\",\"can\":" CAN_ALL ","
		"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") "}");
	test_edit(single, CE_REACH_ALL, NULL, event, CE_F_RULE, "FREQ=WEEKLY;BYDAY=TU", &changes);
	list[0] = &changes.change[0];
	shown = test_lay(single, list, 1, &marks);
	CHECK(shown != NULL && shown->rule_count == 1);
	ce_group_free(shown);
	ce_changes_clear(&changes);

	ce_event_free(event);
	ce_group_free(single);
	ce_group_free(group);
}

/* A series parted at a turn (C5). */
static void
test_split(void)
{
	struct ce_group *group;
	struct ce_group *old;
	struct ce_group *new;
	struct ce_event *event;
	struct ce_changes changes;
	struct ol_change *create[1];
	struct ol_change *cut[1];
	struct test_hits hits;
	unsigned marks;
	size_t at;

	group = test_series_s();
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(group, CE_REACH_LATER, "20270119T100000", event, CE_F_TITLE, NULL, &changes);
	CHECK(changes.count == 2);
	create[0] = &changes.change[0];
	cut[0] = &changes.change[1];

	/* Both wait: the old series has one turn, the new one the rest. */
	old = test_lay(group, cut, 1, &marks);
	CHECK(marks == CE_WAITING);
	test_list(old, &hits);
	CHECK(hits.count == 1 && strcmp(hits.name[0], "20270105T100000") == 0);
	ce_group_free(old);
	new = test_lay(NULL, create, 1, &marks);
	CHECK(marks == CE_WAITING);
	CHECK(new != NULL && new->gone_count == 1 && new->change_count == 0);
	CHECK(new != NULL && new->gone_count == 1 && strcmp(new->gone[0], "20270126T100000") == 0);
	test_list(new, &hits);
	CHECK(hits.count == 5);
	for (at = 0; at < hits.count; at++)
		CHECK(strcmp(hits.title[at], "Sync") == 0);
	CHECK(hits.count != 0 && strcmp(hits.name[0], "20270119T100000") == 0);
	ce_group_free(new);

	/* The creation was refused: the same shapes, one refused. */
	create[0]->state = OL_CHANGE_BLOCKED;
	new = test_lay(NULL, create, 1, &marks);
	CHECK(new != NULL);
	CHECK(marks == CE_REFUSED);
	ce_group_free(new);
	old = test_lay(group, cut, 1, &marks);
	CHECK(marks == CE_WAITING);
	ce_group_free(old);

	/* The creation was thrown away: the old series shows whole again. */
	cut[0]->state = OL_CHANGE_BLOCKED;
	strcpy(cut[0]->error, "needs");
	old = test_lay(group, cut, 1, &marks);
	CHECK(old != NULL && ce_group_same(old, group) == 1);
	CHECK(marks == CE_REFUSED);
	ce_group_free(old);

	/* A cut refused for another reason is still shown cut. */
	strcpy(cut[0]->error, "conflict");
	old = test_lay(group, cut, 1, &marks);
	test_list(old, &hits);
	CHECK(hits.count == 1);
	CHECK(marks == CE_REFUSED);
	ce_group_free(old);

	ce_changes_clear(&changes);
	ce_event_free(event);
	ce_group_free(group);
}

/* One turn (C6). */
static void
test_one(void)
{
	struct ce_group *group;
	struct ce_group *kept;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ce_target target;
	struct ol_change *list[1];
	struct ol_change missing;
	const char *text;
	struct test_hits before;
	struct test_hits after;
	unsigned marks;
	int error;

	group = test_series_s();

	/* An ordinary turn. */
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(group, CE_REACH_ONE, "20270119T100000", event, CE_F_TITLE, NULL, &changes);
	test_kept(group, CE_REACH_ONE, "20270119T100000", event, CE_F_TITLE, NULL, &kept);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, kept) == 1);
	ce_group_free(shown);
	ce_group_free(kept);
	ce_changes_clear(&changes);

	/* A turn changed before: only its title moves. */
	test_edit(group, CE_REACH_ONE, "20270202T100000", event, CE_F_TITLE, NULL, &changes);
	test_kept(group, CE_REACH_ONE, "20270202T100000", event, CE_F_TITLE, NULL, &kept);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, kept) == 1);
	ce_group_free(shown);
	ce_group_free(kept);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* One turn removed. */
	target = test_target(group);
	error = ce_change_remove(&target, CE_REACH_ONE, "20270119T100000", 0, &changes);
	CHECK(error == 0);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	test_list(group, &before);
	test_list(shown, &after);
	CHECK(after.count + 1 == before.count);
	ce_group_free(shown);

	/* A turn that is not there leaves the series as it is. */
	memset(&missing, 0, sizeof(missing));
	missing.op = CE_OP_CHANGE_ONE;
	text = "{\"v\":1,\"original\":\"20270120T100000\",\"set\":{\"title\":\"X\"},\"was\":{},\"tell\":0}";
	CHECK(ol_json_parse(text, strlen(text), &missing.patch) == 0);
	list[0] = &missing;
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, group) == 1);
	CHECK(marks == CE_WAITING);
	ce_group_free(shown);
	mj_free(missing.patch);

	ce_changes_clear(&changes);
	ce_group_free(group);
}

/* Removal and answers (C7). */
static void
test_hidden(void)
{
	struct ce_group *group;
	struct ce_group *meeting;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes removal;
	struct ce_changes turn;
	struct ce_changes answer;
	struct ce_changes turn_answer;
	struct ce_changes title;
	struct ce_target target;
	struct ol_change *list[2];
	unsigned marks;
	int error;

	group = test_series_s();
	target = test_target(group);
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &removal);
	CHECK(error == 0);
	list[0] = &removal.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown == NULL);
	CHECK(marks == CE_WAITING);

	/* What comes after a removal does not bring it back. */
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(group, CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &title);
	list[1] = &title.change[0];
	shown = test_lay(group, list, 2, &marks);
	CHECK(shown == NULL);
	CHECK(marks == CE_WAITING);

	removal.change[0].state = OL_CHANGE_BLOCKED;
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, group) == 1);
	CHECK(marks == CE_REFUSED);
	ce_group_free(shown);

	error = ce_change_remove(&target, CE_REACH_ONE, "20270119T100000", 0, &turn);
	CHECK(error == 0);
	turn.change[0].state = OL_CHANGE_BLOCKED;
	list[0] = &turn.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && ce_group_same(shown, group) == 1);
	CHECK(marks == CE_REFUSED);
	ce_group_free(shown);

	/* An answer of one's own, the others' stay. */
	meeting = test_series(SERIES_HEAD ",\"people\":[{\"mail\":\"me@example.org\",\"self\":1},{\"mail\":\"a@example.org\",\"answer\":\"no\"}],"
		"\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(meeting);
	error = ce_change_answer(&target, NULL, CE_ANSWER_YES, 1, &answer);
	CHECK(error == 0);
	list[0] = &answer.change[0];
	shown = test_lay(meeting, list, 1, &marks);
	CHECK(shown != NULL);
	if (shown != NULL) {
		CHECK(shown->master->answer == CE_ANSWER_YES);
		CHECK(shown->master->person_count == 2);
		CHECK(shown->master->people[0].answer == CE_ANSWER_YES);
		CHECK(shown->master->people[1].answer == CE_ANSWER_NO);
	}
	ce_group_free(shown);
	answer.change[0].state = OL_CHANGE_BLOCKED;
	shown = test_lay(meeting, list, 1, &marks);
	CHECK(shown != NULL && shown->master->answer == CE_ANSWER_NONE);
	CHECK(marks == CE_REFUSED);
	ce_group_free(shown);

	/* The answer of one turn leaves the series as it was. */
	error = ce_change_answer(&target, "20270119T100000", CE_ANSWER_MAYBE, 1, &turn_answer);
	CHECK(error == 0);
	list[0] = &turn_answer.change[0];
	shown = test_lay(meeting, list, 1, &marks);
	CHECK(shown != NULL && shown->change_count == 1);
	if (shown != NULL && shown->change_count == 1) {
		CHECK(shown->changes[0]->answer == CE_ANSWER_MAYBE);
		CHECK(shown->master->answer == CE_ANSWER_NONE);
	}
	ce_group_free(shown);

	ce_changes_clear(&removal);
	ce_changes_clear(&turn);
	ce_changes_clear(&answer);
	ce_changes_clear(&turn_answer);
	ce_changes_clear(&title);
	ce_event_free(event);
	ce_group_free(meeting);
	ce_group_free(group);
}

/* Patches that cannot be laid over (C8). */
static void
test_broken(void)
{
	static const char *const patches[] = {
		"{\"v\":1,\"tell\":0}",
		"{\"v\":1,\"set\":[],\"tell\":0}",
		"{\"v\":1,\"set\":{\"when\":{\"end\":{\"t\":\"20270105T110000\"}}},\"tell\":0}",
		"{\"v\":1,\"set\":{\"rules\":[\"RRULE:FREQ=DAILY\",\"RRULE:FREQ=WEEKLY\"]},\"tell\":0}",
		"{\"v\":1,\"set\":{\"color\":\"red\"},\"tell\":0}",
		"{\"v\":1,\"cut\":5,\"set\":{\"rules\":[]},\"tell\":0}"
	};
	struct ce_group *group;
	struct ce_group *shown;
	struct ol_change change;
	struct ol_change *list[1];
	unsigned marks;
	size_t at;

	group = test_series_s();
	list[0] = &change;
	for (at = 0; at < sizeof(patches) / sizeof(patches[0]); at++) {
		memset(&change, 0, sizeof(change));
		change.op = CE_OP_CHANGE;
		CHECK(ol_json_parse(patches[at], strlen(patches[at]), &change.patch) == 0);
		shown = test_lay(group, list, 1, &marks);
		CHECK(shown != NULL && ce_group_same(shown, group) == 1);
		CHECK(marks == CE_WAITING);
		ce_group_free(shown);
		mj_free(change.patch);
	}
	ce_group_free(group);
}

/* A series the service spread (C9). */
static void
test_spread(void)
{
	const char *texts[6];
	struct ce_group *group;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ol_change *list[1];
	struct test_hits hits;
	unsigned marks;
	size_t at;

	texts[0] = SERIES_HEAD ",\"turns\":1,\"rules\":[\"" WEEKLY_RULE "\"]}";
	texts[1] = TURN("t1", "20270105T100000", "20270105T110000");
	texts[2] = TURN("t2", "20270112T100000", "20270112T110000");
	texts[3] = TURN("t3", "20270119T100000", "20270119T110000");
	texts[4] = TURN("t4", "20270126T100000", "20270126T110000");
	texts[5] = TURN("t5", "20270202T100000", "20270202T110000");
	group = test_group(texts, 6);

	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(group, CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &changes);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && shown->spread == 1);
	test_list(shown, &hits);
	CHECK(hits.count == 5);
	for (at = 0; at < hits.count; at++)
		CHECK(strcmp(hits.title[at], "Sync") == 0);
	ce_group_free(shown);
	ce_changes_clear(&changes);
	ce_event_free(event);

	event = test_event(group, "20270106T100000", "20270106T110000");
	test_edit(group, CE_REACH_ALL, "20270105T100000", event, CE_F_WHEN, NULL, &changes);
	list[0] = &changes.change[0];
	shown = test_lay(group, list, 1, &marks);
	CHECK(shown != NULL && shown->spread == 0 && shown->turn_count == 0);
	test_list(shown, &hits);
	CHECK(hits.count == 8 && strcmp(hits.name[0], "20270106T100000") == 0);
	ce_group_free(shown);
	ce_changes_clear(&changes);
	ce_event_free(event);

	ce_group_free(group);
}

/* Five changes one after another (C10). */
static void
test_many(void)
{
	struct ce_group *steps[6];
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes[5];
	struct ce_target target;
	struct ol_change *list[5];
	unsigned marks;
	size_t at;
	int error;

	steps[0] = test_series_s();

	/* The title. */
	event = test_event(steps[0], "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(steps[0], CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &changes[0]);
	test_kept(steps[0], CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &steps[1]);
	ce_event_free(event);

	/* The times. */
	event = test_event(steps[1], "20270106T110000", "20270106T120000");
	test_edit(steps[1], CE_REACH_ALL, "20270105T100000", event, CE_F_WHEN, NULL, &changes[1]);
	test_kept(steps[1], CE_REACH_ALL, "20270105T100000", event, CE_F_WHEN, NULL, &steps[2]);
	ce_event_free(event);

	/* One turn. */
	event = test_event(steps[2], "20270120T140000", "20270120T150000");
	test_edit(steps[2], CE_REACH_ONE, "20270120T110000", event, CE_F_WHEN, NULL, &changes[2]);
	test_kept(steps[2], CE_REACH_ONE, "20270120T110000", event, CE_F_WHEN, NULL, &steps[3]);
	ce_event_free(event);

	/* That turn removed. */
	target = test_target(steps[3]);
	error = ce_change_remove(&target, CE_REACH_ONE, "20270120T110000", 0, &changes[3]);
	CHECK(error == 0);
	CHECK(ce_group_remove(steps[3], CE_REACH_ONE, "20270120T110000", &steps[4]) == 0);

	/* The title again. */
	event = test_event(steps[4], "20270106T110000", "20270106T120000");
	CHECK(ce_event_text(&event->title, "Weekly") == 0);
	test_edit(steps[4], CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &changes[4]);
	test_kept(steps[4], CE_REACH_ALL, NULL, event, CE_F_TITLE, NULL, &steps[5]);
	ce_event_free(event);

	for (at = 0; at < 5; at++)
		list[at] = &changes[at].change[0];
	shown = test_lay(steps[0], list, 5, &marks);
	CHECK(shown != NULL && ce_group_same(shown, steps[5]) == 1);
	CHECK(marks == CE_WAITING);
	ce_group_free(shown);

	for (at = 0; at < 5; at++)
		ce_changes_clear(&changes[at]);
	for (at = 0; at < 6; at++)
		ce_group_free(steps[at]);
}

/* Added and removed days are all shown while a series is parted. */
static void
test_split_days(void)
{
	static const char *const moved[] = {
		"20270119T110000",
		"20270126T110000",
		"20270128T110000",
		"20270209T110000",
		"20270216T110000",
		"20270223T110000"
	};
	struct ce_group *group;
	struct ce_group *old;
	struct ce_group *new;
	struct ce_group *shown;
	struct ce_event *event;
	struct ce_changes changes;
	struct ce_changes move;
	struct ol_change *create[1];
	struct ol_change *cut[1];
	struct ol_change *both[2];
	struct test_hits all;
	struct test_hits first;
	struct test_hits second;
	unsigned marks;
	size_t at;

	group = test_series(SERIES_D);
	test_list(group, &all);
	CHECK(all.count == 8);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	test_edit(group, CE_REACH_LATER, "20270119T100000", event, CE_F_TITLE, NULL, &changes);
	CHECK(changes.count == 2);
	create[0] = &changes.change[0];
	cut[0] = &changes.change[1];
	ce_event_free(event);

	/* Both wait: the two series together show the days shown before. */
	old = test_lay(group, cut, 1, &marks);
	new = test_lay(NULL, create, 1, &marks);
	CHECK(marks == CE_WAITING);
	test_list(old, &first);
	test_list(new, &second);
	CHECK(first.count == 2 && second.count == 6);
	test_join_days(&all, &first, &second);
	ce_group_free(new);

	/* A refused creation still shows its days. */
	create[0]->state = OL_CHANGE_BLOCKED;
	new = test_lay(NULL, create, 1, &marks);
	test_list(new, &second);
	test_join_days(&all, &first, &second);
	ce_group_free(new);
	ce_group_free(old);
	create[0]->state = OL_CHANGE_WAITING;

	/* With the cut thrown away the old series has every day. */
	cut[0]->state = OL_CHANGE_BLOCKED;
	strcpy(cut[0]->error, "needs");
	old = test_lay(group, cut, 1, &marks);
	test_list(old, &first);
	memset(&second, 0, sizeof(second));
	test_join_days(&all, &first, &second);
	ce_group_free(old);

	/* A time changed on the waiting series moves the carried days too. */
	shown = test_lay(NULL, create, 1, &marks);
	CHECK(shown != NULL);
	if (shown != NULL) {
		event = test_event(shown, "20270119T110000", "20270119T120000");
		test_edit(shown, CE_REACH_ALL, "20270119T100000", event, CE_F_WHEN, NULL, &move);
		both[0] = create[0];
		both[1] = &move.change[0];
		new = test_lay(NULL, both, 2, &marks);
		test_list(new, &second);
		CHECK(second.count == sizeof(moved) / sizeof(moved[0]));
		for (at = 0; at < second.count && at < sizeof(moved) / sizeof(moved[0]); at++)
			CHECK(strcmp(second.name[at], moved[at]) == 0);
		ce_group_free(new);
		ce_changes_clear(&move);
		ce_event_free(event);
		ce_group_free(shown);
	}

	ce_changes_clear(&changes);
	ce_group_free(group);
}

/* Checks that two lists of days together are the days of one. */
static void
test_join_days(
	const struct test_hits *all,
	const struct test_hits *first,
	const struct test_hits *second)
{
	size_t at;
	size_t i;
	unsigned wanted;
	unsigned found;

	CHECK(first->count + second->count == all->count);

	/* Each day appears as often in the two as in the one. */
	for (at = 0; at < all->count; at++) {
		wanted = 0;
		for (i = 0; i < all->count; i++) {
			if (strcmp(all->name[i], all->name[at]) == 0)
				wanted++;
		}
		found = 0;
		for (i = 0; i < first->count; i++) {
			if (strcmp(first->name[i], all->name[at]) == 0)
				found++;
		}
		for (i = 0; i < second->count; i++) {
			if (strcmp(second->name[i], all->name[at]) == 0)
				found++;
		}
		CHECK(found == wanted);
	}
}

/* A creation whose days cannot be read does not fit. */
static void
test_days_broken(void)
{
	static const char *const patches[] = {
		CREATE_D(RULE_D, "\"dates\":\"20270128T100000\""),
		CREATE_D(RULE_D, "\"dates\":[\"x\"]"),
		CREATE_D(RULE_D, "\"dates\":[5]"),
		CREATE_D(RULE_D, "\"dates\":[\"20270128\"]"),
		CREATE_D(RULE_D, "\"gone\":[\"20270202\"]"),
		CREATE_D("", "\"gone\":[\"20270202T100000\"]"),
		CREATE_D("", "\"dates\":[\"20270128T100000\"]")
	};
	struct ce_group *shown;
	struct ol_change change;
	struct ol_change *list[1];
	struct test_hits hits;
	char *many;
	size_t length;
	unsigned marks;
	size_t at;

	list[0] = &change;
	for (at = 0; at < sizeof(patches) / sizeof(patches[0]); at++) {
		memset(&change, 0, sizeof(change));
		change.op = CE_OP_CREATE;
		CHECK(ol_json_parse(patches[at], strlen(patches[at]), &change.patch) == 0);
		shown = test_lay(NULL, list, 1, &marks);
		CHECK(shown == NULL);
		CHECK(marks == CE_WAITING);
		ce_group_free(shown);
		mj_free(change.patch);
	}

	/* The same creation with days that can be read is shown with them. */
	memset(&change, 0, sizeof(change));
	change.op = CE_OP_CREATE;
	many = CREATE_D(RULE_D, "\"dates\":[\"20270128T100000\"],\"gone\":[\"20270202T100000\"]");
	CHECK(ol_json_parse(many, strlen(many), &change.patch) == 0);
	shown = test_lay(NULL, list, 1, &marks);
	test_list(shown, &hits);
	CHECK(hits.count == 6);
	ce_group_free(shown);
	mj_free(change.patch);

	/* More days than a series holds. */
	many = malloc(sizeof(CREATE_D(RULE_D, "\"dates\":[]")) + 5001 * 19);
	CHECK(many != NULL);
	if (many == NULL)
		return;
	strcpy(many, CREATE_D(RULE_D, "\"dates\":["));
	length = strlen(many) - 2;
	for (at = 0; at < 5001; at++) {
		memcpy(many + length, "\"20270128T100000\",", 18);
		length += 18;
	}
	strcpy(many + length - 1, "]}}");
	memset(&change, 0, sizeof(change));
	change.op = CE_OP_CREATE;
	CHECK(ol_json_parse(many, strlen(many), &change.patch) == 0);
	shown = test_lay(NULL, list, 1, &marks);
	CHECK(shown == NULL);
	ce_group_free(shown);
	mj_free(change.patch);
	free(many);
}
