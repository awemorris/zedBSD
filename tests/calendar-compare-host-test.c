/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the comparison of a waiting change with the event as a service
 * has it (core/compare.c).
 *
 * The values of the fields are made from events, pairs of values that mean the
 * same or differ are compared, and whole changes are compared with items to
 * see what is left to send and what clashes.
 */

#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 2027-01-05 10:00 and 11:00 in Tokyo. */
#define TEST_START 1799110800LL
#define TEST_END 1799114400LL

/* The times of the changes and items, on Tuesday and Wednesday. */
#define TEST_TUESDAY \
	"{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\"}}"
#define TEST_WEDNESDAY \
	"{\"start\":{\"t\":\"20270106T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270106T110000\",\"z\":\"Asia/Tokyo\"}}"

/* The changes of the title and the place. */
#define TEST_NAMES \
	"{\"set\":{\"title\":\"Sync\",\"place\":\"Room B\"},\"was\":{\"title\":\"Standup\",\"place\":\"Room A\"},\"tell\":0}"

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static struct mj_value *test_json(const char *text);
static void test_written(struct mj_value *value, const char *expected, int line);
static void test_same(const char *field, const char *a, const struct ce_time *a_start, const char *b, const struct ce_time *b_start, int expected, int line);
static struct ce_item *test_item(const char *title, const char *place, const char *notes, const char *day, const char *rule);
static void test_answer(const struct ce_item *now, const char *patch, unsigned answer, const char *left, const char *fields, int line);
static void test_refused(const struct ce_item *now, const char *patch, int line);
static void test_values(void);
static void test_texts(void);
static void test_alarms(void);
static void test_times(void);
static void test_rules(void);
static void test_changes(void);
static void test_series(void);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_values();
	test_texts();
	test_alarms();
	test_times();
	test_rules();
	test_changes();
	test_series();

	if (failures != 0) {
		printf("calendar-compare: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendar-compare: PASS\n");

	/* Succeeded: every check passed. */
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

/* Checks that a value is written as the expected JSON; NULL wants none. */
static void
test_written(
	struct mj_value *value,
	const char *expected,
	int line)
{
	struct mj_value *wanted;
	char *got_text;
	char *wanted_text;
	size_t length;
	int same;

	if (expected == NULL || value == NULL) {
		test_check(expected == NULL && value == NULL, line, "one value is missing");
		return;
	}

	/* Both texts come from the same writer, so only the values differ. */
	wanted = test_json(expected);
	got_text = NULL;
	wanted_text = NULL;
	CHECK(ol_json_write(value, &got_text, &length) == 0);
	CHECK(ol_json_write(wanted, &wanted_text, &length) == 0);
	same = got_text != NULL && wanted_text != NULL && strcmp(got_text, wanted_text) == 0;
	test_check(same, line, expected);
	free(got_text);
	free(wanted_text);
	mj_free(wanted);
}

/* Compares two values of a field; expected is 1, 0 or a negated error. */
static void
test_same(
	const char *field,
	const char *a,
	const struct ce_time *a_start,
	const char *b,
	const struct ce_time *b_start,
	int expected,
	int line)
{
	struct mj_value *first;
	struct mj_value *second;
	int same;
	int error;

	first = test_json(a);
	second = test_json(b);
	same = -1;
	error = ce_field_same(field, first, a_start, second, b_start, &same);
	if (expected < 0) {
		test_check(error == -expected, line, "the refusal");
	} else {
		test_check(error == 0 && same == expected, line, a);
	}

	/* The answer does not depend on which is first. */
	same = -1;
	error = ce_field_same(field, second, b_start, first, a_start, &same);
	if (expected < 0) {
		test_check(error == -expected, line, "the refusal, turned");
	} else {
		test_check(error == 0 && same == expected, line, b);
	}
	mj_free(first);
	mj_free(second);
}

/*
 * Makes the item a service has: a series when a rule is given, else one
 * event.  day is the January 2027 day it is on, at 10:00 in Tokyo.
 */
static struct ce_item *
test_item(
	const char *title,
	const char *place,
	const char *notes,
	const char *day,
	const char *rule)
{
	char text[2048];
	struct ce_item *item;
	int error;

	snprintf(text, sizeof(text),
		"{\"v\":1,\"kind\":\"%s\",\"id\":\"i1\",\"title\":\"%s\",\"place\":\"%s\",\"notes\":\"%s\","
		"\"start\":{\"t\":\"202701%sT100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"202701%sT110000\",\"z\":\"Asia/Tokyo\"},"
		"%s%s%s\"alarms\":[10]}",
		rule != NULL ? "series" : "one", title, place, notes, day, day,
		rule != NULL ? "\"rules\":[\"" : "", rule != NULL ? rule : "", rule != NULL ? "\"]," : "");
	item = NULL;
	error = ce_item_read(text, strlen(text), &item);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	return item;
}

/* Compares a change with an item and checks everything that comes back. */
static void
test_answer(
	const struct ce_item *now,
	const char *patch,
	unsigned answer,
	const char *left,
	const char *fields,
	int line)
{
	struct mj_value *change;
	struct mj_value *got_left;
	struct mj_value *got_fields;
	unsigned got;
	int error;

	change = test_json(patch);
	got = 99;
	got_left = NULL;
	got_fields = NULL;
	error = ce_compare(now, change, &got, &got_left, &got_fields);
	test_check(error == 0 && got == answer, line, "the answer");
	test_written(got_left, left, line);
	test_written(got_fields, fields, line);
	mj_free(got_left);
	mj_free(got_fields);
	mj_free(change);
}

/* Checks that a change is refused and nothing comes back. */
static void
test_refused(
	const struct ce_item *now,
	const char *patch,
	int line)
{
	struct mj_value *change;
	struct mj_value *left;
	struct mj_value *fields;
	unsigned answer;
	int error;

	change = test_json(patch);
	answer = 99;
	left = change;
	fields = change;
	error = ce_compare(now, change, &answer, &left, &fields);
	test_check(error == EINVAL, line, patch);
	test_check(left == NULL && fields == NULL && answer == CE_DONE, line, "the outputs");
	mj_free(change);
}

/* The value of each field of an event. */
static void
test_values(void)
{
	static const char *const lines[] = { "RRULE:FREQ=WEEKLY;BYDAY=TU", "EXDATE:20270112T100000" };
	struct ce_event *event;
	struct mj_value *value;
	int all_day;

	event = ce_event_new();
	if (event == NULL)
		exit(1);
	CHECK(ce_name_read("20270105T100000", &event->start.clock, &all_day) == 0);
	CHECK(ce_name_read("20270105T110000", &event->end.clock, &all_day) == 0);
	memcpy(event->start.zone_name, "Asia/Tokyo", sizeof("Asia/Tokyo"));
	event->start.zone = ce_zone_named("Asia/Tokyo");
	memcpy(event->end.zone_name, "Asia/Tokyo", sizeof("Asia/Tokyo"));
	event->end.zone = event->start.zone;

	/* The texts of an event with none are empty. */
	CHECK(ce_field_value(event, NULL, 0, "title", &value) == 0);
	test_written(value, "\"\"", __LINE__);
	mj_free(value);
	CHECK(ce_field_value(event, NULL, 0, "place", &value) == 0);
	test_written(value, "\"\"", __LINE__);
	mj_free(value);
	CHECK(ce_field_value(event, NULL, 0, "notes", &value) == 0);
	test_written(value, "\"\"", __LINE__);
	mj_free(value);

	CHECK(ce_event_text(&event->title, "Standup") == 0);
	CHECK(ce_event_text(&event->place, "Room A") == 0);
	CHECK(ce_event_text(&event->notes, "a\nb") == 0);
	CHECK(ce_field_value(event, NULL, 0, "title", &value) == 0);
	test_written(value, "\"Standup\"", __LINE__);
	mj_free(value);
	CHECK(ce_field_value(event, NULL, 0, "place", &value) == 0);
	test_written(value, "\"Room A\"", __LINE__);
	mj_free(value);
	CHECK(ce_field_value(event, NULL, 0, "notes", &value) == 0);
	test_written(value, "\"a\\nb\"", __LINE__);
	mj_free(value);

	CHECK(ce_field_value(event, NULL, 0, "when", &value) == 0);
	test_written(value,
		"{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Asia/Tokyo\",\"u\":1799110800},"
		"\"end\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\",\"u\":1799114400}}", __LINE__);
	mj_free(value);

	CHECK(ce_field_value(event, NULL, 0, "rules", &value) == 0);
	test_written(value, "[]", __LINE__);
	mj_free(value);
	CHECK(ce_field_value(event, lines, 2, "rules", &value) == 0);
	test_written(value, "[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE:20270112T100000\"]", __LINE__);
	mj_free(value);

	CHECK(ce_field_value(event, NULL, 0, "alarms", &value) == 0);
	test_written(value, "[]", __LINE__);
	mj_free(value);
	event->alarms[0] = 10;
	event->alarms[1] = 60;
	event->alarm_count = 2;
	CHECK(ce_field_value(event, NULL, 0, "alarms", &value) == 0);
	test_written(value, "[10,60]", __LINE__);
	mj_free(value);
	event->marks |= CE_ALARM_DEFAULT;
	CHECK(ce_field_value(event, NULL, 0, "alarms", &value) == 0);
	test_written(value, "\"default\"", __LINE__);
	mj_free(value);

	value = NULL;
	CHECK(ce_field_value(event, NULL, 0, "color", &value) == EINVAL);
	CHECK(value == NULL);
	ce_event_free(event);
}

/* Titles, places and notes. */
static void
test_texts(void)
{
	test_same("title", "\" A \"", NULL, "\"A\"", NULL, 1, __LINE__);
	test_same("title", "\"\\tA\"", NULL, "\"A\\t \"", NULL, 1, __LINE__);
	test_same("title", "\"A\"", NULL, "\"a\"", NULL, 0, __LINE__);
	test_same("place", "\"\"", NULL, "\"  \"", NULL, 1, __LINE__);
	test_same("place", "\"Room A\"", NULL, "\"Room  A\"", NULL, 0, __LINE__);
	test_same("notes", "\"a \\r\\nb\\r\\n\\r\\n\"", NULL, "\"a\\nb\"", NULL, 1, __LINE__);
	test_same("notes", "\"a\\n\\nb\"", NULL, "\"a\\nb\"", NULL, 0, __LINE__);
	test_same("notes", "\" a\"", NULL, "\"a\"", NULL, 0, __LINE__);
	test_same("notes", "\"\\n\\n\"", NULL, "\"\"", NULL, 1, __LINE__);

	/* One composed letter and a letter with a combining mark differ. */
	test_same("title", "\"\xc3\xa9\"", NULL, "\"e\xcc\x81\"", NULL, 0, __LINE__);
	test_same("title", "5", NULL, "\"5\"", NULL, -EINVAL, __LINE__);
	test_same("color", "\"A\"", NULL, "\"A\"", NULL, -EINVAL, __LINE__);
}

/* Alarms, as a list or the calendar's own. */
static void
test_alarms(void)
{
	test_same("alarms", "[60,10,10]", NULL, "[10,60]", NULL, 1, __LINE__);
	test_same("alarms", "[10]", NULL, "[10,60]", NULL, 0, __LINE__);
	test_same("alarms", "[]", NULL, "[]", NULL, 1, __LINE__);
	test_same("alarms", "\"default\"", NULL, "\"default\"", NULL, 1, __LINE__);
	test_same("alarms", "\"default\"", NULL, "[]", NULL, 0, __LINE__);
	test_same("alarms", "5", NULL, "[5]", NULL, -EINVAL, __LINE__);
	test_same("alarms", "\"none\"", NULL, "[]", NULL, -EINVAL, __LINE__);
	test_same("alarms", "[\"5\"]", NULL, "[5]", NULL, -EINVAL, __LINE__);
}

/* One start and end, as texts of JSON. */
#define TEST_WHEN(start, end) "{\"start\":" start ",\"end\":" end "}"
#define TEST_AT(clock, zone) "{\"t\":\"" clock "\",\"z\":\"" zone "\"}"
#define TEST_TOLD(clock, zone, moment) "{\"t\":\"" clock "\",\"z\":\"" zone "\",\"u\":" moment "}"
#define TEST_BARE(clock) "{\"t\":\"" clock "\"}"

/* Times, by the offset of their zones and not the names. */
static void
test_times(void)
{
	static const char tokyo[] = TEST_WHEN(TEST_AT("20270105T100000", "Asia/Tokyo"), TEST_AT("20270105T110000", "Asia/Tokyo"));
	static const char windows[] = TEST_WHEN(TEST_AT("20270105T100000", "Tokyo Standard Time"), TEST_AT("20270105T110000", "Tokyo Standard Time"));
	static const char seoul[] = TEST_WHEN(TEST_AT("20270105T100000", "Asia/Seoul"), TEST_AT("20270105T110000", "Asia/Seoul"));
	static const char utc[] = TEST_WHEN(TEST_AT("20270105T010000", "UTC"), TEST_AT("20270105T020000", "UTC"));
	static const char longer[] = TEST_WHEN(TEST_AT("20270105T100000", "Asia/Tokyo"), TEST_AT("20270105T113000", "Asia/Tokyo"));
	static const char day[] = TEST_WHEN(TEST_BARE("20270105"), TEST_BARE("20270106"));
	static const char next_day[] = TEST_WHEN(TEST_BARE("20270106"), TEST_BARE("20270107"));
	static const char midnight[] = TEST_WHEN(TEST_BARE("20270105T000000"), TEST_BARE("20270106T000000"));
	static const char bare[] = TEST_WHEN(TEST_BARE("20270105T100000"), TEST_BARE("20270105T110000"));
	static const char nowhere[] = TEST_WHEN(TEST_TOLD("20270105T010000", "Nowhere", "1799110800"), TEST_TOLD("20270105T020000", "Nowhere", "1799114400"));
	static const char elsewhere[] = TEST_WHEN(TEST_TOLD("20270105T010000", "Elsewhere", "1799110800"), TEST_TOLD("20270105T020000", "Elsewhere", "1799114400"));
	static const char untold[] = TEST_WHEN(TEST_AT("20270105T010000", "Nowhere"), TEST_AT("20270105T020000", "Nowhere"));

	test_same("when", tokyo, NULL, tokyo, NULL, 1, __LINE__);
	test_same("when", tokyo, NULL, windows, NULL, 1, __LINE__);
	test_same("when", tokyo, NULL, seoul, NULL, 1, __LINE__);
	test_same("when", tokyo, NULL, utc, NULL, 0, __LINE__);
	test_same("when", tokyo, NULL, longer, NULL, 0, __LINE__);
	test_same("when", day, NULL, day, NULL, 1, __LINE__);
	test_same("when", day, NULL, next_day, NULL, 0, __LINE__);
	test_same("when", day, NULL, midnight, NULL, 0, __LINE__);
	test_same("when", bare, NULL, bare, NULL, 1, __LINE__);
	test_same("when", bare, NULL, tokyo, NULL, 0, __LINE__);
	test_same("when", nowhere, NULL, nowhere, NULL, 1, __LINE__);
	test_same("when", nowhere, NULL, elsewhere, NULL, 0, __LINE__);
	test_same("when", untold, NULL, untold, NULL, 0, __LINE__);
	test_same("when", "{\"end\":" TEST_BARE("20270105T110000") "}", NULL, bare, NULL, -EINVAL, __LINE__);
	test_same("when", "{\"start\":" TEST_BARE("20270105T110000") "}", NULL, bare, NULL, -EINVAL, __LINE__);
	test_same("when", "[]", NULL, bare, NULL, -EINVAL, __LINE__);
}

/* One or two lines of a repetition, as texts of JSON. */
#define TEST_RULE(line) "[\"" line "\"]"
#define TEST_RULES(one, other) "[\"" one "\",\"" other "\"]"

/* Repetitions, by what the rules say and not how they are written. */
static void
test_rules(void)
{
	struct ce_time tuesday;
	int all_day;

	CHECK(ce_name_read("20270105T100000", &tuesday, &all_day) == 0);
	test_same("rules", "[]", NULL, "[]", NULL, 1, __LINE__);
	test_same("rules", "[]", NULL, TEST_RULE("RRULE:FREQ=WEEKLY"), NULL, 0, __LINE__);
	test_same("rules", TEST_RULE("RRULE:BYDAY=TU;FREQ=WEEKLY;INTERVAL=1"), NULL, TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=TU;WKST=MO"), NULL, 1, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=MO,TU"), NULL, TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=TU,MO"), NULL, 1, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=MONTHLY;BYMONTHDAY=5,1"), NULL, TEST_RULE("RRULE:FREQ=MONTHLY;BYMONTHDAY=1,5"), NULL, 1, __LINE__);

	/* What is left out is the start's weekday, day and month. */
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY"), &tuesday, TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=TU"), &tuesday, 1, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY"), NULL, TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=TU"), NULL, 0, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY"), &tuesday, TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=WE"), &tuesday, 0, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=MONTHLY"), &tuesday, TEST_RULE("RRULE:FREQ=MONTHLY;BYMONTHDAY=5"), &tuesday, 1, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=YEARLY"), &tuesday, TEST_RULE("RRULE:FREQ=YEARLY;BYMONTH=1;BYMONTHDAY=5"), &tuesday, 1, __LINE__);

	test_same("rules", TEST_RULE("RRULE:FREQ=DAILY;COUNT=3"), &tuesday, TEST_RULE("RRULE:FREQ=DAILY;COUNT=4"), &tuesday, 0, __LINE__);
	test_same("rules",
		TEST_RULES("RRULE:FREQ=WEEKLY;BYDAY=TU", "EXDATE:20270112T100000"), &tuesday,
		TEST_RULES("EXDATE:20270112T100000", "RRULE:FREQ=WEEKLY;BYDAY=TU"), &tuesday, 1, __LINE__);
	test_same("rules",
		TEST_RULES("RRULE:FREQ=WEEKLY;BYDAY=TU", "EXDATE:20270112T100000"), &tuesday,
		TEST_RULE("RRULE:FREQ=WEEKLY;BYDAY=TU"), &tuesday, 0, __LINE__);

	/* A rule that is not understood is its line. */
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY;X-NEW=1"), &tuesday, TEST_RULE("RRULE:FREQ=WEEKLY;X-NEW=1"), &tuesday, 1, __LINE__);
	test_same("rules", TEST_RULE("RRULE:FREQ=WEEKLY;X-NEW=1"), &tuesday, TEST_RULE("RRULE:X-NEW=1;FREQ=WEEKLY"), &tuesday, 0, __LINE__);
	test_same("rules", TEST_RULE("RRULE:nothing"), &tuesday, TEST_RULE("RRULE:nothing"), &tuesday, 1, __LINE__);
	test_same("rules", "[5]", NULL, "[]", NULL, -EINVAL, __LINE__);
	test_same("rules", "\"RRULE:FREQ=WEEKLY\"", NULL, "[]", NULL, -EINVAL, __LINE__);
}

/* Changes of texts and alarms, against what the service has now. */
static void
test_changes(void)
{
	struct ce_item *now;

	now = test_item("Standup", "Room A", "", "05", NULL);
	test_answer(now, TEST_NAMES, CE_FREE, "{\"set\":{\"title\":\"Sync\",\"place\":\"Room B\"},\"was\":{\"title\":\"Standup\",\"place\":\"Room A\"}}", NULL, __LINE__);
	ce_item_free(now);
	now = test_item("Sync", "Room A", "", "05", NULL);
	test_answer(now, TEST_NAMES, CE_FREE, "{\"set\":{\"place\":\"Room B\"},\"was\":{\"place\":\"Room A\"}}", NULL, __LINE__);
	ce_item_free(now);
	now = test_item("Sync", "Room B", "", "05", NULL);
	test_answer(now, TEST_NAMES, CE_DONE, NULL, NULL, __LINE__);
	ce_item_free(now);
	now = test_item("Weekly", "Room A", "", "05", NULL);
	test_answer(now, TEST_NAMES, CE_CLASH, NULL, "[\"title\"]", __LINE__);
	ce_item_free(now);
	now = test_item("Standup", "Room A", "Other", "05", NULL);
	test_answer(now, TEST_NAMES, CE_FREE, "{\"set\":{\"title\":\"Sync\",\"place\":\"Room B\"},\"was\":{\"title\":\"Standup\",\"place\":\"Room A\"}}", NULL, __LINE__);

	/* Without the old value only a change already there passes. */
	test_answer(now, "{\"set\":{\"title\":\"Standup\"}}", CE_DONE, NULL, NULL, __LINE__);
	test_answer(now, "{\"set\":{\"title\":\"Sync\"}}", CE_CLASH, NULL, "[\"title\"]", __LINE__);
	test_answer(now, "{\"set\":{\"title\":\"Sync\"},\"was\":{}}", CE_CLASH, NULL, "[\"title\"]", __LINE__);
	test_answer(now, "{\"set\":{}}", CE_DONE, NULL, NULL, __LINE__);
	test_answer(now, "{\"set\":{\"alarms\":\"default\"},\"was\":{\"alarms\":[10]},\"original\":\"x\",\"part\":1}", CE_FREE,
		"{\"set\":{\"alarms\":\"default\"},\"was\":{\"alarms\":[10]}}", NULL, __LINE__);

	/* The names that clash come in the order of the fields. */
	test_answer(now, "{\"set\":{\"alarms\":[5],\"title\":\"Sync\"}}", CE_CLASH, NULL, "[\"title\",\"alarms\"]", __LINE__);

	test_refused(now, "{}", __LINE__);
	test_refused(now, "{\"set\":[]}", __LINE__);
	test_refused(now, "{\"set\":{\"color\":\"x\"}}", __LINE__);
	test_refused(now, "{\"set\":{\"title\":5}}", __LINE__);
	test_refused(now, "{\"set\":{\"title\":\"Sync\"},\"was\":[]}", __LINE__);
	test_refused(now, "{\"set\":{\"when\":{}}}", __LINE__);
	test_refused(now, "[]", __LINE__);
	ce_item_free(now);
}

/* Changes of the times and the repetition of a series. */
static void
test_series(void)
{
	static const char both[] =
		"{\"set\":{\"when\":" TEST_WEDNESDAY ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=WE\"]},"
		"\"was\":{\"when\":" TEST_TUESDAY ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"]}}";
	static const char when_only[] =
		"{\"set\":{\"when\":" TEST_WEDNESDAY "},\"was\":{\"when\":" TEST_TUESDAY "}}";
	struct ce_item *now;

	/* The times and the rule clash together. */
	now = test_item("Standup", "", "", "05", "RRULE:FREQ=WEEKLY;BYDAY=TH");
	test_answer(now, both, CE_CLASH, NULL, "[\"when\",\"rules\"]", __LINE__);
	test_answer(now, when_only, CE_FREE, when_only, NULL, __LINE__);
	ce_item_free(now);

	/* A service that leaves the weekday out has the change all the same. */
	now = test_item("Standup", "", "", "06", "RRULE:FREQ=WEEKLY");
	test_answer(now, both, CE_DONE, NULL, NULL, __LINE__);
	ce_item_free(now);

	/* The old values as a service writes them are still the old values. */
	now = test_item("Standup", "", "", "05", "RRULE:FREQ=WEEKLY");
	test_answer(now, both, CE_FREE, both, NULL, __LINE__);
	ce_item_free(now);
}
