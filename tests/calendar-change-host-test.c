/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the changes made from the user's operations (core/change.c).
 *
 * Series are read from their records, the operations are run on them, and
 * each change is compared with the patch worked out by hand.  The weekly
 * series starts on Tuesday 5 January 2027 at 10:00 in Tokyo.
 */

#include "userland/desktop/calendar/core/change.h"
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

/* The most items a series of a case takes. */
#define TEST_ITEM_MAX 4

/* A time of Tokyo as the record writes it. */
#define TOKYO(clock) "{\"t\":\"" clock "\",\"z\":\"Asia/Tokyo\"}"

/* A time of Tokyo as a change writes it, with the moment. */
#define TOKYO_U(clock, moment) "{\"t\":\"" clock "\",\"z\":\"Asia/Tokyo\",\"u\":" moment "}"

/* The words that allow every change. */
#define CAN_ALL "[\"change\",\"when\",\"notes\",\"delete\",\"answer\",\"alarm\"]"

/* The beginning of a record of the weekly series. */
#define SERIES_HEAD(can) "{\"v\":1,\"kind\":\"series\",\"id\":\"m\",\"uid\":\"u1\",\"title\":\"Standup\",\"can\":" can "," \
	"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000")

/* The record of an event that happens once. */
#define ONE(can) "{\"v\":1,\"kind\":\"one\",\"id\":\"m\",\"uid\":\"u1\",\"title\":\"Standup\",\"can\":" can "," \
	"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") "}"

/* The rule of the weekly series, as the record writes it and as it is. */
#define WEEKLY_RULE "RRULE:FREQ=WEEKLY;BYDAY=TU;UNTIL=20270223T010000Z"

/* The record of the weekly series. */
#define SERIES SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\"]}"

/* The weekly series renamed by another. */
#define SERIES_RENAMED "{\"v\":1,\"kind\":\"series\",\"id\":\"m\",\"uid\":\"u1\",\"title\":\"Renamed\",\"can\":" CAN_ALL "," \
	"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") ",\"rules\":[\"" WEEKLY_RULE "\"]}"

/* The head of the series after a cut at 19 January. */
#define CUT_RULE "RRULE:FREQ=WEEKLY;UNTIL=20270112T010000Z;BYDAY=TU"

/* The times of the turns of 5 and 19 January, as a change writes them. */
#define WHEN_05 "{\"start\":" TOKYO_U("20270105T100000", "1799110800") ",\"end\":" TOKYO_U("20270105T110000", "1799114400") "}"
#define WHEN_06 "{\"start\":" TOKYO_U("20270106T110000", "1799200800") ",\"end\":" TOKYO_U("20270106T120000", "1799204400") "}"
#define WHEN_19_LATE "{\"start\":" TOKYO_U("20270119T110000", "1800324000") ",\"end\":" TOKYO_U("20270119T120000", "1800327600") "}"
#define WHEN_19 "{\"start\":" TOKYO_U("20270119T100000", "1800320400") ",\"end\":" TOKYO_U("20270119T110000", "1800324000") "}"

/* The weekly series with two added days and two removed days. */
#define DAY_SERIES SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270112T100000,20270202T100000\"," \
	"\"RDATE;TZID=Asia/Tokyo:20270128T100000,20270114T100000\"]}"

/* The weekly series with two removed days and one added day, listed out of time order. */
#define MADE_SERIES SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270209T100000,20270112T100000\"," \
	"\"RDATE;TZID=Asia/Tokyo:20270128T100000\"]}"

/* A series of added days alone, without a rule. */
#define ADDED_ONLY SERIES_HEAD(CAN_ALL) ",\"rules\":[\"RDATE;TZID=Asia/Tokyo:20270128T100000\"]}"

/* The same series of whole days. */
#define DAY_SERIES_WHOLE "{\"v\":1,\"kind\":\"series\",\"id\":\"m\",\"uid\":\"u1\",\"title\":\"Standup\",\"can\":" CAN_ALL "," \
	"\"start\":{\"t\":\"20270105\"},\"end\":{\"t\":\"20270106\"},\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;UNTIL=20270223\"," \
	"\"EXDATE;VALUE=DATE:20270216,20270112,20270202\",\"RDATE;VALUE=DATE:20270211,20270128,20270114\"]}"

/* A turn of the series changed on its own, at 15:00 of its day. */
#define TURN_CHANGED(id, day) "{\"v\":1,\"kind\":\"change\",\"id\":\"" id "\",\"series\":\"" TEST_KEY "\",\"original\":\"" day "T100000\"," \
	"\"title\":\"Late\",\"can\":" CAN_ALL ",\"start\":" TOKYO(day "T150000") ",\"end\":" TOKYO(day "T160000") "}"

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static struct mj_value *test_json(const char *text);
static void test_patch(const struct ol_change *change, const char *expected, int line);
static struct ce_group *test_group(const char *const *texts, size_t count);
static struct ce_group *test_series(const char *text);
static struct ce_target test_target(const struct ce_group *group);
static void test_time(struct ce_when *when, const char *name);
static struct ce_event *test_event(const struct ce_group *group, const char *start, const char *end);
static void test_refused(int error, int expected, const struct ce_changes *changes, int line);
static void test_create(void);
static void test_create_series(void);
static void test_same_create(const struct ce_group *group, int line);
static void test_remove(void);
static void test_answer(void);
static void test_all(void);
static void test_one(void);
static void test_later(void);
static void test_denied(void);
static void test_dates(void);
static void test_split_days(void);
static void test_member(const struct ol_change *change, const char *name, const char *expected, int line);
static void test_large(void);
static void test_again(void);
static void test_again_refused(void);
static void test_free(struct ce_changes *changes, const char *record, int line);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_create();
	test_create_series();
	test_remove();
	test_answer();
	test_all();
	test_one();
	test_later();
	test_denied();
	test_dates();
	test_split_days();
	test_large();
	test_again();
	test_again_refused();

	if (failures != 0) {
		printf("calendar-change: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("calendar-change: PASS\n");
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

/* Parses a JSON text that must be good. */
static struct mj_value *
test_json(
	const char *text)
{
	struct mj_value *value;
	int error;

	value = NULL;
	error = ol_json_parse(text, strlen(text), &value);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	return value;
}

/* Checks that a change's patch is written as the expected JSON. */
static void
test_patch(
	const struct ol_change *change,
	const char *expected,
	int line)
{
	struct mj_value *wanted;
	char *got_text;
	char *wanted_text;
	size_t length;
	int same;

	if (change->patch == NULL) {
		test_check(0, line, "no patch");
		return;
	}

	/* Both texts come from the same writer, so only the values differ. */
	wanted = test_json(expected);
	got_text = NULL;
	wanted_text = NULL;
	CHECK(ol_json_write(change->patch, &got_text, &length) == 0);
	CHECK(ol_json_write(wanted, &wanted_text, &length) == 0);
	same = got_text != NULL && wanted_text != NULL && strcmp(got_text, wanted_text) == 0;
	test_check(same, line, expected);
	free(got_text);
	free(wanted_text);
	mj_free(wanted);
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

/* Copies the master as the user sees it in the editor, at a turn's times. */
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

/* Checks that an operation was refused and left no change. */
static void
test_refused(
	int error,
	int expected,
	const struct ce_changes *changes,
	int line)
{
	test_check(error == expected, line, "the wrong error");
	test_check(changes->count == 0, line, "a change is left");
}

/* New events (C1). */
static void
test_create(void)
{
	struct ce_group *group;
	struct ce_event *event;
	struct ce_changes changes;
	char expected[1024];
	char object[96];
	int error;

	group = test_series(SERIES);
	event = test_event(group, "20270105T100000", "20270105T110000");

	error = ce_change_create(TEST_STREAM, event, NULL, NULL, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CREATE);
	CHECK(changes.change[0].base == NULL);
	CHECK(strlen(changes.change[0].uuid) == 36);
	CHECK(changes.change[0].after[0][0] == '\0');
	snprintf(object, sizeof(object), "i/" TEST_STREAM "/new-%s", changes.change[0].uuid);
	CHECK(changes.change[0].object != NULL && strcmp(changes.change[0].object, object) == 0);
	snprintf(expected, sizeof(expected),
		"{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Standup\",\"place\":\"\",\"notes\":\"\","
		"\"when\":" WHEN_05 ",\"rules\":[],\"alarms\":[]}}");
	test_patch(&changes.change[0], expected, __LINE__);
	ce_changes_clear(&changes);
	CHECK(changes.count == 0);

	/* A copied event says so, and a weekly one holds its rule. */
	error = ce_change_create(TEST_STREAM, event, "FREQ=WEEKLY;BYDAY=TU", "copy", &changes);
	CHECK(error == 0);
	snprintf(expected, sizeof(expected),
		"{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Standup\",\"place\":\"\",\"notes\":\"\","
		"\"when\":" WHEN_05 ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"alarms\":[]},\"from\":\"copy\"}");
	test_patch(&changes.change[0], expected, __LINE__);
	ce_changes_clear(&changes);

	/* Bad arguments. */
	error = ce_change_create("0123456789abcde", event, NULL, NULL, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_create(NULL, event, NULL, NULL, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_create(TEST_STREAM, NULL, NULL, NULL, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_create(TEST_STREAM, event, NULL, "split", &changes);
	test_refused(error, EINVAL, &changes, __LINE__);

	ce_event_free(event);
	ce_group_free(group);
}

/* A whole series made as a new event keeps its added and removed days. */
static void
test_create_series(void)
{
	struct ce_group *group;
	struct ce_changes changes;
	char expected[1024];
	int error;

	/* The series carries its two removed days and one added day, in time order. */
	group = test_series(MADE_SERIES);
	error = ce_change_create_series(TEST_STREAM, group, NULL, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CREATE);
	snprintf(expected, sizeof(expected),
		"{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Standup\",\"place\":\"\",\"notes\":\"\","
		"\"when\":" WHEN_05 ",\"rules\":[\"" WEEKLY_RULE "\"],\"alarms\":[],"
		"\"dates\":[\"20270128T100000\"],\"gone\":[\"20270112T100000\",\"20270209T100000\"]}}");
	test_patch(&changes.change[0], expected, __LINE__);
	ce_changes_clear(&changes);

	/* Bad arguments leave no change. */
	error = ce_change_create_series(TEST_STREAM, NULL, NULL, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_create_series(NULL, group, NULL, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_create_series(TEST_STREAM, group, "split", &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	ce_group_free(group);

	/* A series without removed days, an event that happens once and added days without a rule are made as before. */
	group = test_series(SERIES);
	test_same_create(group, __LINE__);
	ce_group_free(group);
	group = test_series(ONE(CAN_ALL));
	test_same_create(group, __LINE__);
	ce_group_free(group);
	group = test_series(ADDED_ONLY);
	CHECK(group->rule_count == 0 && group->date_count == 1);
	test_same_create(group, __LINE__);
	ce_group_free(group);
}

/* Checks that a series made as a new event is, byte for byte, the event made of its master and first rule. */
static void
test_same_create(
	const struct ce_group *group,
	int line)
{
	struct ce_changes whole;
	struct ce_changes plain;
	const char *rule;
	char *whole_text;
	char *plain_text;
	size_t length;
	int error;
	int same;

	/* The series as the whole and the master with its first rule. */
	rule = NULL;
	if (group->rule_count != 0)
		rule = group->rule_text[0];
	error = ce_change_create_series(TEST_STREAM, group, "copy", &whole);
	CHECK(error == 0);
	error = ce_change_create(TEST_STREAM, group->master, rule, "copy", &plain);
	CHECK(error == 0);
	if (whole.count != 1 || plain.count != 1) {
		test_check(0, line, "no change to compare");
		ce_changes_clear(&whole);
		ce_changes_clear(&plain);
		return;
	}

	/* The patches are written out and compared. */
	whole_text = NULL;
	plain_text = NULL;
	CHECK(ol_json_write(whole.change[0].patch, &whole_text, &length) == 0);
	CHECK(ol_json_write(plain.change[0].patch, &plain_text, &length) == 0);
	same = whole_text != NULL && plain_text != NULL && strcmp(whole_text, plain_text) == 0;
	test_check(same, line, "the two patches differ");
	free(whole_text);
	free(plain_text);
	ce_changes_clear(&whole);
	ce_changes_clear(&plain);
}

/* Removing an event (C2). */
static void
test_remove(void)
{
	struct ce_group *group;
	struct ce_group *no_delete;
	struct ce_group *no_when;
	struct ce_group *single;
	struct ce_target target;
	struct ce_changes changes;
	int error;

	group = test_series(SERIES);
	target = test_target(group);

	/* All of the series. */
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_DELETE);
	CHECK(changes.change[0].object != NULL && strcmp(changes.change[0].object, TEST_KEY) == 0);
	CHECK(changes.change[0].base != NULL && strcmp(changes.change[0].base, TEST_ETAG) == 0);
	test_patch(&changes.change[0], "{\"v\":1,\"was\":{\"title\":\"Standup\",\"start\":" TOKYO_U("20270105T100000", "1799110800") "},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);

	/* One turn. */
	error = ce_change_remove(&target, CE_REACH_ONE, "20270119T100000", 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_DELETE_ONE);
	test_patch(&changes.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);

	/* From a turn on. */
	error = ce_change_remove(&target, CE_REACH_LATER, "20270119T100000", 1, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CHANGE);
	test_patch(&changes.change[0], "{\"v\":1,\"cut\":\"20270119T100000\",\"set\":{\"rules\":[\"" CUT_RULE "\"]},"
		"\"was\":{\"rules\":[\"" WEEKLY_RULE "\"]},\"tell\":1}", __LINE__);
	ce_changes_clear(&changes);

	/* From the first turn on is the whole series. */
	error = ce_change_remove(&target, CE_REACH_LATER, "20270105T100000", 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_DELETE);
	ce_changes_clear(&changes);

	/* A turn that is not there. */
	error = ce_change_remove(&target, CE_REACH_ONE, "20270120T100000", 0, &changes);
	test_refused(error, ENOENT, &changes, __LINE__);

	/* A single event goes at any reach. */
	single = test_series(ONE(CAN_ALL));
	target = test_target(single);
	error = ce_change_remove(&target, CE_REACH_ONE, NULL, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1 && changes.change[0].op == CE_OP_DELETE);
	ce_changes_clear(&changes);

	/* What may not be done. */
	no_delete = test_series(SERIES_HEAD("[\"change\",\"when\"]") ",\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(no_delete);
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	error = ce_change_remove(&target, CE_REACH_ONE, "20270119T100000", 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	no_when = test_series(SERIES_HEAD("[\"change\",\"delete\"]") ",\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(no_when);
	error = ce_change_remove(&target, CE_REACH_LATER, "20270119T100000", 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);

	ce_group_free(single);
	ce_group_free(no_delete);
	ce_group_free(no_when);
	ce_group_free(group);
}

/* Answering an invitation (C3). */
static void
test_answer(void)
{
	struct ce_group *group;
	struct ce_group *no_answer;
	struct ce_target target;
	struct ce_changes changes;
	int error;

	group = test_series(SERIES);
	target = test_target(group);

	error = ce_change_answer(&target, NULL, CE_ANSWER_YES, 1, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_ANSWER);
	test_patch(&changes.change[0], "{\"v\":1,\"answer\":\"yes\",\"tell\":1}", __LINE__);
	ce_changes_clear(&changes);

	error = ce_change_answer(&target, "20270119T100000", CE_ANSWER_MAYBE, 1, &changes);
	CHECK(error == 0);
	test_patch(&changes.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"answer\":\"maybe\",\"tell\":1}", __LINE__);
	ce_changes_clear(&changes);

	error = ce_change_answer(&target, NULL, CE_ANSWER_HOST, 1, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_answer(&target, "20270120T100000", CE_ANSWER_NO, 1, &changes);
	test_refused(error, ENOENT, &changes, __LINE__);

	no_answer = test_series(ONE("[\"change\"]"));
	target = test_target(no_answer);
	error = ce_change_answer(&target, NULL, CE_ANSWER_YES, 1, &changes);
	test_refused(error, EACCES, &changes, __LINE__);

	ce_group_free(no_answer);
	ce_group_free(group);
}

/* Changes of the whole series (C4). */
static void
test_all(void)
{
	struct ce_group *group;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	const char *moved;
	int error;

	group = test_series(SERIES);
	target = test_target(group);

	/* The title. */
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CHANGE);
	CHECK(changes.change[0].object != NULL && strcmp(changes.change[0].object, TEST_KEY) == 0);
	CHECK(changes.change[0].base != NULL && strcmp(changes.change[0].base, TEST_ETAG) == 0);
	test_patch(&changes.change[0], "{\"v\":1,\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Standup\"},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* One day and one hour later. */
	moved = "{\"v\":1,\"set\":{\"when\":" WHEN_06 ",\"rules\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270224T020000Z;BYDAY=WE\"]},"
		"\"was\":{\"when\":" WHEN_05 ",\"rules\":[\"" WEEKLY_RULE "\"]},\"tell\":0}";
	event = test_event(group, "20270106T110000", "20270106T120000");
	edit.event = event;
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_ALL, "20270105T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	test_patch(&changes.change[0], moved, __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* The same from the third turn. */
	event = test_event(group, "20270120T110000", "20270120T120000");
	edit.event = event;
	error = ce_change_edit(&target, CE_REACH_ALL, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	test_patch(&changes.change[0], moved, __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* From the first turn on is the whole series. */
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270105T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CHANGE);
	test_patch(&changes.change[0], "{\"v\":1,\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Standup\"},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* Nothing differs. */
	event = test_event(group, "20270105T100000", "20270105T110000");
	edit.event = event;
	edit.fields = CE_F_TITLE | CE_F_PLACE | CE_F_NOTES | CE_F_WHEN | CE_F_ALARMS;
	error = ce_change_edit(&target, CE_REACH_ALL, "20270105T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 0);
	error = ce_change_edit(&target, CE_REACH_ONE, "20270105T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 0);
	ce_event_free(event);
	event = test_event(group, "20270119T100000", "20270119T110000");
	edit.event = event;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 0);
	ce_event_free(event);

	ce_group_free(group);
}

/* Changes of one turn (C5). */
static void
test_one(void)
{
	const char *texts[2];
	struct ce_group *group;
	struct ce_group *changed;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	int error;

	group = test_series(SERIES);
	target = test_target(group);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_ONE, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	CHECK(changes.change[0].op == CE_OP_CHANGE_ONE);
	CHECK(changes.change[0].object != NULL && strcmp(changes.change[0].object, TEST_KEY) == 0);
	test_patch(&changes.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Standup\"},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);

	/* A turn that was changed already. */
	texts[0] = SERIES;
	texts[1] = "{\"v\":1,\"kind\":\"change\",\"id\":\"c\",\"series\":\"" TEST_KEY "\",\"original\":\"20270119T100000\",\"title\":\"Late\",\"can\":" CAN_ALL ","
		"\"start\":" TOKYO("20270119T150000") ",\"end\":" TOKYO("20270119T160000") "}";
	changed = test_group(texts, 2);
	target = test_target(changed);
	error = ce_change_edit(&target, CE_REACH_ONE, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	/* The editor hands over the turn's own times too. */
	test_patch(&changes.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Late\"},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);

	test_time(&event->start, "20270119T170000");
	test_time(&event->end, "20270119T180000");
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_ONE, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	test_patch(&changes.change[0],
		"{\"v\":1,\"original\":\"20270119T100000\","
		"\"set\":{\"when\":{\"start\":" TOKYO_U("20270119T170000", "1800345600") ",\"end\":" TOKYO_U("20270119T180000", "1800349200") "}},"
		"\"was\":{\"when\":{\"start\":" TOKYO_U("20270119T150000", "1800338400") ",\"end\":" TOKYO_U("20270119T160000", "1800342000") "}},\"tell\":0}",
		__LINE__);
	ce_changes_clear(&changes);

	ce_event_free(event);
	ce_group_free(changed);
	ce_group_free(group);
}

/* Changes from a turn on (C6). */
static void
test_later(void)
{
	struct ce_group *group;
	struct ce_group *counted;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	char expected[2048];
	char object[96];
	char *written;
	size_t length;
	int error;

	group = test_series(SERIES);
	target = test_target(group);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	CHECK(changes.lost == 0);
	CHECK(changes.change[0].op == CE_OP_CREATE);
	CHECK(changes.change[0].base == NULL);
	CHECK(changes.change[0].after[0][0] == '\0');
	snprintf(object, sizeof(object), "i/" TEST_STREAM "/new-%s", changes.change[0].uuid);
	CHECK(changes.change[0].object != NULL && strcmp(changes.change[0].object, object) == 0);
	snprintf(expected, sizeof(expected),
		"{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Sync\",\"place\":\"\",\"notes\":\"\","
		"\"when\":" WHEN_19 ",\"rules\":[\"" WEEKLY_RULE "\"],\"alarms\":[]},"
		"\"from\":\"split\",\"of\":{\"key\":\"" TEST_KEY "\",\"original\":\"20270119T100000\"}}");
	test_patch(&changes.change[0], expected, __LINE__);
	CHECK(changes.change[1].op == CE_OP_CHANGE);
	CHECK(changes.change[1].object != NULL && strcmp(changes.change[1].object, TEST_KEY) == 0);
	CHECK(changes.change[1].base != NULL && strcmp(changes.change[1].base, TEST_ETAG) == 0);
	CHECK(strcmp(changes.change[1].after[0], changes.change[0].uuid) == 0);
	CHECK(strcmp(changes.change[1].uuid, changes.change[0].uuid) != 0);
	test_patch(&changes.change[1], "{\"v\":1,\"part\":1,\"cut\":\"20270119T100000\",\"set\":{\"rules\":[\"" CUT_RULE "\"]},"
		"\"was\":{\"rules\":[\"" WEEKLY_RULE "\"]},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);

	/* The new series waits for the last change of the old one. */
	target.last = "11111111-2222-4333-8444-555555555555";
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(strcmp(changes.change[0].after[0], target.last) == 0);
	CHECK(strcmp(changes.change[1].after[0], changes.change[0].uuid) == 0);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* The turns that are left are counted. */
	counted = test_series(SERIES_HEAD(CAN_ALL) ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=8\"]}");
	target = test_target(counted);
	event = test_event(counted, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	written = NULL;
	CHECK(ol_json_write(changes.change[0].patch, &written, &length) == 0);
	CHECK(written != NULL && strstr(written, "COUNT=6") != NULL);
	free(written);
	ce_changes_clear(&changes);
	ce_event_free(event);

	ce_group_free(counted);
	ce_group_free(group);
}

/* What is refused (C7). */
static void
test_denied(void)
{
	const char *texts[2];
	struct ce_group *group;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	int error;

	/* Words that are missing. */
	group = test_series(SERIES_HEAD("[\"delete\"]") ",\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(group);
	event = test_event(group, "20270106T110000", "20270106T120000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	CHECK(ce_event_text(&event->notes, "new") == 0);
	event->alarms[0] = 10;
	event->alarm_count = 1;
	edit.event = event;
	edit.rule = "FREQ=DAILY";
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	edit.fields = CE_F_PLACE;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	edit.fields = CE_F_NOTES;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	edit.fields = CE_F_RULE;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	edit.fields = CE_F_ALARMS;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	ce_group_free(group);

	/* Cutting a series needs the times. */
	group = test_series(SERIES_HEAD("[\"change\"]") ",\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(group);
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, EACCES, &changes, __LINE__);
	ce_group_free(group);

	/* Others are in the series. */
	group = test_series(SERIES_HEAD(CAN_ALL) ",\"people\":[{\"mail\":\"a@example.org\"}],\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(group);
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	ce_group_free(group);

	/* Somebody is in one turn only. */
	texts[0] = SERIES;
	texts[1] = "{\"v\":1,\"kind\":\"change\",\"id\":\"c\",\"series\":\"" TEST_KEY "\",\"original\":\"20270112T100000\",\"title\":\"Standup\",\"can\":" CAN_ALL ","
		"\"people\":[{\"mail\":\"a@example.org\"}],\"start\":" TOKYO("20270112T100000") ",\"end\":" TOKYO("20270112T110000") "}";
	group = test_group(texts, 2);
	target = test_target(group);
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	ce_group_free(group);

	/* The notes are cut. */
	group = test_series(SERIES_HEAD(CAN_ALL) ",\"notes\":\"x\",\"notes_cut\":1,\"rules\":[\"" WEEKLY_RULE "\"]}");
	target = test_target(group);
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	ce_group_free(group);

	/* Two rules, and a change of the rule. */
	group = test_series(SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\",\"RRULE:FREQ=MONTHLY;BYMONTHDAY=1;COUNT=2\"]}");
	target = test_target(group);
	edit.fields = CE_F_RULE;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	ce_changes_clear(&changes);
	ce_group_free(group);

	/* Added days alone cannot stop repeating. */
	group = test_series(SERIES_HEAD(CAN_ALL) ",\"rules\":[\"RDATE;TZID=Asia/Tokyo:20270112T100000\"]}");
	target = test_target(group);
	edit.fields = CE_F_RULE;
	edit.rule = "";
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, ENOTSUP, &changes, __LINE__);
	ce_group_free(group);

	/* What the series itself refuses is passed on. */
	group = test_series(SERIES_HEAD(CAN_ALL) ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU,TH;UNTIL=20270223T010000Z\"]}");
	target = test_target(group);
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_ALL, "20270105T100000", &edit, 0, &changes);
	test_refused(error, EDOM, &changes, __LINE__);
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_ONE, "20270106T100000", &edit, 0, &changes);
	test_refused(error, ENOENT, &changes, __LINE__);

	/* Arguments that are missing or keys of another form. */
	target.key = "i/short/m";
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	target.key = "x/0123456789abcdef/m";
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	target.key = "i/0123456789abcdef/";
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	target.key = TEST_KEY;
	error = ce_change_edit(&target, 9, NULL, &edit, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, NULL, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);
	error = ce_change_edit(NULL, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EINVAL, &changes, __LINE__);

	ce_event_free(event);
	ce_group_free(group);
}

/* Added and removed days stay with the series (C8). */
static void
test_dates(void)
{
	const char *texts[2];
	const char *series;
	struct ce_group *group;
	struct ce_item *item;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	struct mj_value *left;
	struct mj_value *fields;
	unsigned answer;
	int error;

	series = SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270126T100000\",\"RDATE;TZID=Asia/Tokyo:20270130T100000\"]}";
	texts[0] = series;
	texts[1] = "{\"v\":1,\"kind\":\"gone\",\"id\":\"g\",\"series\":\"" TEST_KEY "\",\"original\":\"20270112T100000\"}";
	group = test_group(texts, 2);
	target = test_target(group);

	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	test_patch(&changes.change[0], "{\"v\":1,\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Standup\"},\"tell\":0}", __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* A move of the series compares free against the same record. */
	event = test_event(group, "20270106T110000", "20270106T120000");
	edit.event = event;
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_ALL, "20270105T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 1);
	item = NULL;
	CHECK(ce_item_read(series, strlen(series), &item) == 0);
	left = NULL;
	fields = NULL;
	answer = CE_CLASH;
	CHECK(changes.count == 1 && ce_compare(item, changes.change[0].patch, &answer, &left, &fields) == 0);
	CHECK(answer == CE_FREE);
	mj_free(left);
	mj_free(fields);
	ce_item_free(item);
	ce_changes_clear(&changes);
	ce_event_free(event);

	ce_group_free(group);
}

/* Added and removed days after the cut go with the new series. */
static void
test_split_days(void)
{
	const char *texts[4];
	struct ce_group *group;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	char expected[2048];
	int error;

	/* The days from 19 January on are carried; those before stay. */
	group = test_series(DAY_SERIES);
	target = test_target(group);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	CHECK(changes.lost == 0);
	snprintf(expected, sizeof(expected),
		"{\"v\":1,\"stream\":\"" TEST_STREAM "\",\"event\":{\"title\":\"Sync\",\"place\":\"\",\"notes\":\"\","
		"\"when\":" WHEN_19 ",\"rules\":[\"" WEEKLY_RULE "\"],\"alarms\":[],"
		"\"dates\":[\"20270128T100000\"],\"gone\":[\"20270202T100000\"]},"
		"\"from\":\"split\",\"of\":{\"key\":\"" TEST_KEY "\",\"original\":\"20270119T100000\"}}");
	test_patch(&changes.change[0], expected, __LINE__);
	ce_changes_clear(&changes);
	CHECK(changes.lost == 0);
	ce_event_free(event);

	/* A move by an hour moves the carried days too. */
	event = test_event(group, "20270119T110000", "20270119T120000");
	edit.event = event;
	edit.fields = CE_F_WHEN;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	test_member(&changes.change[0], "when", WHEN_19_LATE, __LINE__);
	test_member(&changes.change[0], "dates", "[\"20270128T110000\"]", __LINE__);
	test_member(&changes.change[0], "gone", "[\"20270202T110000\"]", __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);
	ce_group_free(group);

	/* Whole days are named by their date. */
	group = test_series(DAY_SERIES_WHOLE);
	target = test_target(group);
	event = NULL;
	CHECK(ce_event_copy(group->master, &event) == 0);
	if (event == NULL)
		exit(1);
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	test_member(&changes.change[0], "dates", "[\"20270128\",\"20270211\"]", __LINE__);
	test_member(&changes.change[0], "gone", "[\"20270202\",\"20270216\"]", __LINE__);
	ce_changes_clear(&changes);
	ce_event_free(event);
	ce_group_free(group);

	/* Turns changed on their own after the cut are counted. */
	texts[0] = SERIES;
	texts[1] = TURN_CHANGED("c1", "20270112");
	texts[2] = TURN_CHANGED("c2", "20270126");
	texts[3] = TURN_CHANGED("c3", "20270209");
	group = test_group(texts, 4);
	target = test_target(group);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.count == 2);
	CHECK(changes.lost == 2);
	ce_changes_clear(&changes);
	CHECK(changes.lost == 0);

	/* No other operation loses a turn. */
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.lost == 0);
	ce_changes_clear(&changes);
	error = ce_change_remove(&target, CE_REACH_LATER, "20270119T100000", 0, &changes);
	CHECK(error == 0);
	CHECK(changes.lost == 0);
	ce_changes_clear(&changes);
	ce_event_free(event);
	ce_group_free(group);
}

/* Checks one member of the event a creation carries. */
static void
test_member(
	const struct ol_change *change,
	const char *name,
	const char *expected,
	int line)
{
	struct mj_value *wanted;
	struct mj_value *event;
	struct mj_value *got;
	char *got_text;
	char *wanted_text;
	size_t length;
	int same;

	got = NULL;
	event = NULL;
	if (change->patch != NULL)
		event = mj_get(change->patch, "event");
	if (event != NULL)
		got = mj_get(event, name);
	if (got == NULL) {
		test_check(0, line, "no member");
		return;
	}

	/* Both texts come from the same writer, so only the values differ. */
	wanted = test_json(expected);
	got_text = NULL;
	wanted_text = NULL;
	CHECK(ol_json_write(got, &got_text, &length) == 0);
	CHECK(ol_json_write(wanted, &wanted_text, &length) == 0);
	same = got_text != NULL && wanted_text != NULL && strcmp(got_text, wanted_text) == 0;
	test_check(same, line, expected);
	free(got_text);
	free(wanted_text);
	mj_free(wanted);
}

/* Changes too large, and the base (C9). */
static void
test_large(void)
{
	struct ce_group *group;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_event *event;
	struct ce_edit edit;
	char *notes;
	const char *etag;
	int error;

	group = test_series(SERIES);
	target = test_target(group);
	notes = malloc(70001);
	CHECK(notes != NULL);
	if (notes == NULL)
		exit(1);
	memset(notes, 'a', 70000);
	notes[70000] = '\0';
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->notes, notes) == 0);
	error = ce_change_create(TEST_STREAM, event, NULL, NULL, &changes);
	test_refused(error, EMSGSIZE, &changes, __LINE__);
	edit.event = event;
	edit.fields = CE_F_NOTES;
	edit.rule = NULL;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	test_refused(error, EMSGSIZE, &changes, __LINE__);
	error = ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes);
	test_refused(error, EMSGSIZE, &changes, __LINE__);

	etag = TEST_ETAG;
	target.etag = etag;
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &changes);
	CHECK(error == 0);
	CHECK(changes.change[0].base != NULL && changes.change[0].base != etag && strcmp(changes.change[0].base, etag) == 0);
	ce_changes_clear(&changes);

	ce_event_free(event);
	free(notes);
	ce_group_free(group);
}

/*
 * A refused change made again on the event as it is now: the same patch, with
 * what is there now as its was.
 */
static void
test_again(
	void)
{
	static const char *const now_texts[2] = { SERIES, TURN_CHANGED("t", "20270119") };
	struct ce_group *group;
	struct ce_group *now;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_changes again;
	struct ce_event *event;
	struct ce_edit edit;
	int error;

	/* The place of one that happens once, moved by another since. */
	group = test_series(ONE(CAN_ALL));
	target = test_target(group);
	event = test_event(group, "20270105T100000", "20270105T110000");
	CHECK(ce_event_text(&event->place, "Room B") == 0);
	edit.event = event;
	edit.fields = CE_F_PLACE;
	edit.rule = NULL;
	CHECK(ce_change_edit(&target, CE_REACH_ALL, "", &edit, 0, &changes) == 0);
	now = test_series(SERIES_HEAD(CAN_ALL) ",\"place\":\"Room C\"}");
	error = ce_change_again(&changes.change[0], now, "etag-2", 1, &again);
	CHECK(error == 0 && again.count == 1U);
	CHECK(again.change[0].op == CE_OP_CHANGE);
	CHECK(strcmp(again.change[0].object, TEST_KEY) == 0);
	CHECK(again.change[0].base != NULL && strcmp(again.change[0].base, "etag-2") == 0);
	CHECK(strcmp(again.change[0].uuid, changes.change[0].uuid) != 0);
	test_patch(&again.change[0], "{\"v\":1,\"set\":{\"place\":\"Room B\"},\"was\":{\"place\":\"Room C\"},\"tell\":1}", __LINE__);
	test_free(&again, SERIES_HEAD(CAN_ALL) ",\"place\":\"Room C\"}", __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);
	ce_group_free(now);
	ce_event_free(event);
	ce_group_free(group);

	/* The times and the rule of a series. */
	group = test_series(SERIES);
	target = test_target(group);
	event = test_event(group, "20270105T120000", "20270105T130000");
	edit.event = event;
	edit.fields = CE_F_WHEN | CE_F_RULE;
	edit.rule = "FREQ=DAILY;COUNT=3";
	CHECK(ce_change_edit(&target, CE_REACH_ALL, "", &edit, 0, &changes) == 0);
	error = ce_change_again(&changes.change[0], group, "etag-2", 0, &again);
	CHECK(error == 0 && again.count == 1U);
	test_free(&again, SERIES, __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* One turn, changed by another since. */
	event = test_event(group, "20270119T110000", "20270119T120000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	CHECK(ce_change_edit(&target, CE_REACH_ONE, "20270119T100000", &edit, 0, &changes) == 0);
	now = test_group(now_texts, 2U);
	error = ce_change_again(&changes.change[0], now, "etag-2", 0, &again);
	CHECK(error == 0 && again.count == 1U);
	CHECK(again.change[0].op == CE_OP_CHANGE_ONE);
	test_patch(&again.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"Sync\"},\"was\":{\"title\":\"Late\"},\"tell\":0}", __LINE__);
	test_free(&again, TURN_CHANGED("t", "20270119"), __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);
	ce_event_free(event);
	ce_group_free(now);

	/* A cut keeps its cut and part, against the rule as it is now. */
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	CHECK(ce_change_edit(&target, CE_REACH_LATER, "20270119T100000", &edit, 0, &changes) == 0);
	CHECK(changes.count == 2U);
	error = ce_change_again(&changes.change[1], group, "etag-2", 0, &again);
	CHECK(error == 0 && again.count == 1U);
	CHECK(strcmp(again.change[0].after[0], changes.change[0].uuid) == 0);
	test_patch(&again.change[0], "{\"v\":1,\"part\":1,\"cut\":\"20270119T100000\",\"set\":{\"rules\":[\"" CUT_RULE "\"]},"
		"\"was\":{\"rules\":[\"" WEEKLY_RULE "\"]},\"tell\":0}", __LINE__);
	test_free(&again, SERIES, __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* A removal takes the title and start there now, which is what a service holds it against. */
	CHECK(ce_change_remove(&target, CE_REACH_ALL, "", 0, &changes) == 0);
	now = test_series(SERIES_RENAMED);
	error = ce_change_again(&changes.change[0], now, "etag-2", 1, &again);
	CHECK(error == 0 && again.count == 1U && again.change[0].op == CE_OP_DELETE);
	test_patch(&again.change[0], "{\"v\":1,\"was\":{\"title\":\"Renamed\",\"start\":" TOKYO_U("20270105T100000", "1799110800") "},\"tell\":1}", __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);

	ce_group_free(now);
	ce_group_free(group);
}

/* A turn that is no more, and the changes that are not made again. */
static void
test_again_refused(
	void)
{
	struct ce_group *group;
	struct ce_group *now;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_changes again;
	struct ce_event *event;
	struct ce_edit edit;
	int error;

	group = test_series(SERIES);
	target = test_target(group);
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_event_text(&event->title, "Sync") == 0);
	edit.event = event;
	edit.fields = CE_F_TITLE;
	edit.rule = NULL;
	CHECK(ce_change_edit(&target, CE_REACH_ONE, "20270119T100000", &edit, 0, &changes) == 0);

	/* The turn removed since, or the event no series any more. */
	now = test_series(SERIES_HEAD(CAN_ALL) ",\"rules\":[\"" WEEKLY_RULE "\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\"]}");
	error = ce_change_again(&changes.change[0], now, "etag-2", 0, &again);
	test_refused(error, ENOENT, &again, __LINE__);
	ce_group_free(now);
	now = test_series(ONE(CAN_ALL));
	error = ce_change_again(&changes.change[0], now, "etag-2", 0, &again);
	test_refused(error, ENOENT, &again, __LINE__);
	ce_group_free(now);
	ce_changes_clear(&changes);
	ce_event_free(event);

	/* A removed turn is removed again as it was said. */
	CHECK(ce_change_remove(&target, CE_REACH_ONE, "20270119T100000", 0, &changes) == 0);
	error = ce_change_again(&changes.change[0], group, "etag-2", 1, &again);
	CHECK(error == 0 && again.count == 1U && again.change[0].op == CE_OP_DELETE_ONE);
	test_patch(&again.change[0], "{\"v\":1,\"original\":\"20270119T100000\",\"tell\":1}", __LINE__);
	ce_changes_clear(&again);
	ce_changes_clear(&changes);

	/* A creation and an answer are not made again. */
	event = test_event(group, "20270119T100000", "20270119T110000");
	CHECK(ce_change_create(TEST_STREAM, event, NULL, NULL, &changes) == 0);
	error = ce_change_again(&changes.change[0], group, "etag-2", 0, &again);
	test_refused(error, ENOTSUP, &again, __LINE__);
	ce_changes_clear(&changes);
	CHECK(ce_change_answer(&target, NULL, CE_ANSWER_YES, 1, &changes) == 0);
	error = ce_change_again(&changes.change[0], group, "etag-2", 0, &again);
	test_refused(error, ENOTSUP, &again, __LINE__);
	ce_changes_clear(&changes);

	ce_event_free(event);
	ce_group_free(group);
}

/* Checks that a change made again finds nothing against the record it is made on. */
static void
test_free(
	struct ce_changes *changes,
	const char *record,
	int line)
{
	struct ce_item *item;
	struct mj_value *left;
	struct mj_value *fields;
	unsigned answer;
	int error;

	item = NULL;
	error = ce_item_read(record, strlen(record), &item);
	test_check(error == 0, line, "the record");
	if (error != 0 || changes->count == 0U)
		return;
	left = NULL;
	fields = NULL;
	answer = 0U;
	error = ce_compare(item, changes->change[0].patch, &answer, &left, &fields);
	test_check(error == 0 && answer == CE_FREE, line, "not free");
	mj_free(left);
	mj_free(fields);
	ce_item_free(item);
}
