/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the items of accounts' events (core/item.c).
 *
 * Times are read with their zones, the five kinds of item are read, written
 * and read again and compared field by field, and texts over their limits and
 * records of wrong shapes are cut or refused.
 */

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The moment of 2026-12-29 10:00 in Tokyo. */
#define TEST_TOKYO_TEN 1798506000LL

/* A record that is refused: its text and the error it gives. */
struct test_refused {
	const char *text;
	int error;
};

/* A repetition line and whether it may stand in an item. */
struct test_line {
	const char *line;
	int passes;
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_text_same(const char *one, const char *other);
static int test_when_read(const char *text, struct ce_when *when);
static struct ce_item *test_item_read(const char *text);
static int test_read_error(const char *text);
static int test_write_error(const struct ce_item *item);
static struct ce_item *test_again(const struct ce_item *item);
static void test_when_same(const struct ce_when *one, const struct ce_when *other);
static void test_item_same(const struct ce_item *one, const struct ce_item *other);
static void test_round(const char *text);
static void test_times(void);
static void test_example(void);
static void test_kinds(void);
static void test_ends(void);
static void test_alarms(void);
static void test_limits(void);
static void test_lines(void);
static void test_refused(void);
static void test_people(void);
static void test_words(void);
static void test_many_people(void);
static void test_parts(void);
static void test_cuts(void);
static void test_people_cut(void);
static void test_text_of_json_same(const struct mj_value *one, const struct mj_value *other);
static char *test_fill(size_t count, char byte);
static void test_set_people(struct ce_event *event, size_t count, size_t name_length, size_t mail_length, char byte);
static void test_set_rules(struct ce_item *item, size_t count, size_t length);
static void test_word_record(const char *field, unsigned *can, unsigned *more, unsigned *marks);

/* The series of the description of the record. */
static const char test_series[] =
	"{\"v\":1,\"kind\":\"series\",\"id\":\"AAMk1\",\"etag\":\"e7\",\"uid\":\"u1\",\"title\":\"Standup\",\"place\":\"Room A\","
	"\"start\":{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\",\"u\":1798506000},\"end\":{\"t\":\"20261229T103000\",\"z\":\"Asia/Tokyo\",\"u\":1798507800},"
	"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"alarms\":[10]}";

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_times();
	test_example();
	test_kinds();
	test_ends();
	test_alarms();
	test_limits();
	test_lines();
	test_refused();
	test_people();
	test_words();
	test_many_people();
	test_parts();
	test_cuts();
	test_people_cut();

	/* Reports the failures. */
	if (failures != 0) {
		printf("calendar-item: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-item: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	/* A held check is silent. */
	if (ok != 0)
		return;

	failures++;
	if (failures <= 40)
		printf("FAIL line %d: %s\n", line, text);
}

/* Tells whether two texts, either of which may be absent, are the same. */
static int
test_text_same(
	const char *one,
	const char *other)
{
	int order;

	/* Two absent texts are the same, one is not. */
	if (one == NULL && other == NULL)
		return 1;
	if (one == NULL || other == NULL)
		return 0;

	order = strcmp(one, other);
	if (order != 0)
		return 0;

	/* Succeeded: the bytes are the same. */
	return 1;
}

/* Reads one time given as a text. */
static int
test_when_read(
	const char *text,
	struct ce_when *when)
{
	struct mj_value *json;
	int error;

	/* Parses the text into a tree first. */
	error = ol_json_parse(text, strlen(text), &json);
	CHECK(error == 0);
	if (error != 0)
		return error;

	error = ce_when_from_json(json, when);
	mj_free(json);

	/* Succeeded: reports what the reading gave. */
	return error;
}

/* Reads an item that must be readable. */
static struct ce_item *
test_item_read(
	const char *text)
{
	struct ce_item *item;
	int error;

	item = NULL;
	error = ce_item_read(text, strlen(text), &item);
	CHECK(error == 0);
	CHECK(item != NULL);

	/* Succeeded: reports the item, or NULL. */
	return item;
}

/* Reads an item that is expected to be refused. */
static int
test_read_error(
	const char *text)
{
	struct ce_item *item;
	int error;

	/* A value that is not NULL, so that clearing it is seen. */
	item = (struct ce_item *)&failures;
	error = ce_item_read(text, strlen(text), &item);
	if (error != 0)
		CHECK(item == NULL);
	else
		ce_item_free(item);

	/* Succeeded: reports what the reading gave. */
	return error;
}

/* Writes an item that is expected to be refused and drops any text. */
static int
test_write_error(
	const struct ce_item *item)
{
	char *text;
	size_t length;
	int error;

	text = NULL;
	length = 0;
	error = ce_item_write(item, &text, &length);

	/* A refusal gives no text. */
	if (error != 0) {
		CHECK(text == NULL);
		CHECK(length == 0);
	}
	free(text);

	/* Succeeded: reports what the writing gave. */
	return error;
}

/* Writes an item and reads the text back. */
static struct ce_item *
test_again(
	const struct ce_item *item)
{
	struct ce_item *back;
	char *text;
	size_t length;
	int error;

	text = NULL;
	length = 0;
	error = ce_item_write(item, &text, &length);
	CHECK(error == 0);
	if (error != 0)
		return NULL;

	back = NULL;
	error = ce_item_read(text, length, &back);
	CHECK(error == 0);
	free(text);

	/* Succeeded: reports the item read back, or NULL. */
	return back;
}

/* Checks that two times are the same. */
static void
test_when_same(
	const struct ce_when *one,
	const struct ce_when *other)
{
	CHECK(one->clock.year == other->clock.year);
	CHECK(one->clock.month == other->clock.month);
	CHECK(one->clock.day == other->clock.day);
	CHECK(one->clock.hour == other->clock.hour);
	CHECK(one->clock.minute == other->clock.minute);
	CHECK(one->clock.second == other->clock.second);
	CHECK(one->all_day == other->all_day);
	CHECK(one->zone == other->zone);
	CHECK(test_text_same(one->zone_name, other->zone_name));
	CHECK(one->instant == other->instant);
}

/* Checks that two items hold the same. */
static void
test_item_same(
	const struct ce_item *one,
	const struct ce_item *other)
{
	const struct ce_event *first;
	const struct ce_event *second;
	unsigned at;
	size_t line;

	first = one->event;
	second = other->event;

	/* What the table adds. */
	CHECK(one->kind == other->kind);
	CHECK(test_text_same(one->series, other->series));
	CHECK(one->partly == other->partly);
	CHECK(one->spread == other->spread);
	CHECK(one->rule_count == other->rule_count);
	if (one->rule_count == other->rule_count) {
		for (line = 0; line < one->rule_count; line++)
			CHECK(test_text_same(one->rules[line], other->rules[line]));
	}

	/* What every calendar shares. */
	CHECK(test_text_same(first->id, second->id));
	CHECK(test_text_same(first->etag, second->etag));
	CHECK(test_text_same(first->uid, second->uid));
	CHECK(test_text_same(first->title, second->title));
	CHECK(test_text_same(first->place, second->place));
	CHECK(test_text_same(first->notes, second->notes));
	CHECK(test_text_same(first->link, second->link));
	CHECK(test_text_same(first->original, second->original));
	CHECK(first->marks == second->marks);
	test_when_same(&first->start, &second->start);
	test_when_same(&first->end, &second->end);
	CHECK(first->alarm_count == second->alarm_count);
	if (first->alarm_count == second->alarm_count) {
		for (at = 0; at < first->alarm_count; at++)
			CHECK(first->alarms[at] == second->alarms[at]);
	}

	/* The people and what may be done. */
	CHECK(first->show == second->show);
	CHECK(first->answer == second->answer);
	CHECK(first->can == second->can);
	CHECK(first->more == second->more);
	CHECK(first->people_all == second->people_all);
	CHECK(first->person_count == second->person_count);
	if (first->person_count == second->person_count) {
		for (line = 0; line < first->person_count; line++) {
			CHECK(test_text_same(first->people[line].name, second->people[line].name));
			CHECK(test_text_same(first->people[line].mail, second->people[line].mail));
			CHECK(first->people[line].answer == second->people[line].answer);
			CHECK(first->people[line].part == second->people[line].part);
			CHECK(first->people[line].self == second->people[line].self);
			CHECK(first->people[line].host == second->people[line].host);
		}
	}

	/* The larger parts. */
	CHECK(test_text_same(one->zones, other->zones));
	CHECK(test_text_same(one->raw, other->raw));
	test_text_of_json_same(one->svc, other->svc);
}

/* Reads a record, writes it and reads it again, and compares the two. */
static void
test_round(
	const char *text)
{
	struct ce_item *item;
	struct ce_item *back;

	item = test_item_read(text);
	if (item == NULL)
		return;

	back = test_again(item);
	if (back != NULL)
		test_item_same(item, back);

	ce_item_free(back);
	ce_item_free(item);
}

/* Checks how one time is read. */
static void
test_times(void)
{
	static const char *const refused[] = {
		"{}",
		"{\"t\":5}",
		"{\"t\":\"20260230\"}",
		"{\"t\":\"20261229T1000\"}",
		"{\"t\":\"20261229T100000\",\"z\":5}",
		"{\"t\":\"20261229T100000\",\"z\":\"Nowhere/Zone\",\"u\":\"x\"}",
		"{\"t\":\"20261229T100000\",\"z\":\"Nowhere/Zone\",\"u\":\"1798506000\"}",
		"[1]",
		"5"
	};
	struct ce_when when;
	struct mj_value *json;
	const struct ce_zone *tokyo;
	char text[256];
	size_t at;
	int error;

	tokyo = ce_zone_named("Asia/Tokyo");
	CHECK(tokyo != NULL);

	/* A zone known by its name. */
	error = test_when_read("{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\"}", &when);
	CHECK(error == 0);
	CHECK(when.all_day == 0);
	CHECK(when.zone == tokyo);
	CHECK(when.instant == TEST_TOKYO_TEN);

	/* A zone known by its Windows name, which stays as it came. */
	error = test_when_read("{\"t\":\"20261229T100000\",\"z\":\"Tokyo Standard Time\"}", &when);
	CHECK(error == 0);
	CHECK(when.zone == tokyo);
	CHECK(when.instant == TEST_TOKYO_TEN);
	CHECK(test_text_same(when.zone_name, "Tokyo Standard Time"));

	/* A zone nobody knows, with the moment told. */
	error = test_when_read("{\"t\":\"20261229T010000\",\"z\":\"Nowhere/Zone\",\"u\":1798506000}", &when);
	CHECK(error == 0);
	CHECK(when.zone == NULL);
	CHECK(test_text_same(when.zone_name, "Nowhere/Zone"));
	CHECK(when.instant == TEST_TOKYO_TEN);

	/* The same without a moment. */
	error = test_when_read("{\"t\":\"20261229T010000\",\"z\":\"Nowhere/Zone\"}", &when);
	CHECK(error == 0);
	CHECK(when.instant == CE_NO_INSTANT);

	/* A day has no zone. */
	error = test_when_read("{\"t\":\"20261229\",\"z\":\"Asia/Tokyo\",\"u\":5}", &when);
	CHECK(error == 0);
	CHECK(when.all_day == 1);
	CHECK(when.zone == NULL);
	CHECK(when.zone_name[0] == '\0');
	CHECK(when.instant == CE_NO_INSTANT);

	/* A time without a zone is the reader's clock. */
	error = test_when_read("{\"t\":\"20261229T100000\"}", &when);
	CHECK(error == 0);
	CHECK(when.zone == NULL);
	CHECK(when.zone_name[0] == '\0');
	CHECK(when.instant == CE_NO_INSTANT);

	/* A told moment does not count in a zone that is known. */
	error = test_when_read("{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\",\"u\":0}", &when);
	CHECK(error == 0);
	CHECK(when.instant == TEST_TOKYO_TEN);

	/* A zone name of 127 bytes fits, one of 128 does not. */
	strcpy(text, "{\"t\":\"20261229T100000\",\"z\":\"");
	at = strlen(text);
	memset(text + at, 'z', 127);
	strcpy(text + at + 127, "\"}");
	error = test_when_read(text, &when);
	CHECK(error == 0);
	CHECK(strlen(when.zone_name) == 127);
	memset(text + at, 'z', 128);
	strcpy(text + at + 128, "\"}");
	error = test_when_read(text, &when);
	CHECK(error == EINVAL);

	/* Times that are refused. */
	for (at = 0; at < sizeof(refused) / sizeof(refused[0]); at++) {
		error = test_when_read(refused[at], &when);
		CHECK(error == EINVAL);
		if (error != EINVAL)
			printf("time row %u\n", (unsigned)at);
	}

	/* Writing a day that does not exist. */
	error = test_when_read("{\"t\":\"20261229\"}", &when);
	CHECK(error == 0);
	when.clock.day = 40;
	json = (struct mj_value *)&failures;
	error = ce_when_to_json(&when, &json);
	CHECK(error == EINVAL);
	CHECK(json == NULL);
}

/* Reads the series of the description and writes it back. */
static void
test_example(void)
{
	struct ce_item *item;
	const struct ce_event *event;

	item = test_item_read(test_series);
	if (item == NULL)
		return;
	event = item->event;

	CHECK(item->kind == CE_ITEM_SERIES);
	CHECK(test_text_same(event->id, "AAMk1"));
	CHECK(test_text_same(event->etag, "e7"));
	CHECK(test_text_same(event->uid, "u1"));
	CHECK(test_text_same(event->title, "Standup"));
	CHECK(test_text_same(event->place, "Room A"));
	CHECK(event->start.clock.year == 2026);
	CHECK(event->start.clock.month == 12);
	CHECK(event->start.clock.day == 29);
	CHECK(event->start.clock.hour == 10);
	CHECK(event->start.clock.minute == 0);
	CHECK(event->start.zone == ce_zone_named("Asia/Tokyo"));
	CHECK(event->start.instant == TEST_TOKYO_TEN);
	CHECK(event->end.instant == TEST_TOKYO_TEN + 1800);
	CHECK(item->rule_count == 1);
	if (item->rule_count == 1)
		CHECK(test_text_same(item->rules[0], "RRULE:FREQ=WEEKLY;BYDAY=TU"));
	CHECK(event->alarm_count == 1);
	CHECK(event->alarms[0] == 10);
	CHECK(event->marks == 0);
	ce_item_free(item);

	test_round(test_series);
}

/* Takes the five kinds of item through a write and a read. */
static void
test_kinds(void)
{
	static const char one[] =
		"{\"v\":1,\"kind\":\"one\",\"id\":\"o1\",\"title\":\"Trip\",\"notes\":\"<b>x</b>\",\"notes_rich\":1,\"notes_cut\":1,"
		"\"link\":\"https://example.org/e\",\"start\":{\"t\":\"20261229\"},\"end\":{\"t\":\"20261231\"}}";
	static const char change[] =
		"{\"v\":1,\"kind\":\"change\",\"id\":\"c1\",\"series\":\"i/x/AAMk1\",\"original\":\"20270105T100000\",\"title\":\"Moved\","
		"\"start\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270105T113000\",\"z\":\"Asia/Tokyo\"},\"alarms\":[5]}";
	static const char turn[] =
		"{\"v\":1,\"kind\":\"turn\",\"id\":\"t1\",\"series\":\"i/x/AAMk1\",\"original\":\"20270105T100000\",\"partly\":1,\"turns\":1,"
		"\"start\":{\"t\":\"20270105T100000\",\"z\":\"Nowhere/Zone\",\"u\":1799110800},\"end\":{\"t\":\"20270105T103000\",\"z\":\"Nowhere/Zone\",\"u\":1799112600}}";
	static const char gone[] =
		"{\"v\":1,\"kind\":\"gone\",\"id\":\"g1\",\"series\":\"i/x/AAMk1\",\"original\":\"20270105T100000\"}";
	struct ce_item *item;

	/* Each kind stays itself. */
	test_round(one);
	test_round(change);
	test_round(turn);
	test_round(gone);

	/* A day-long item keeps the end after its last day. */
	item = test_item_read(one);
	if (item != NULL) {
		CHECK(item->kind == CE_ITEM_ONE);
		CHECK(item->event->start.all_day == 1);
		CHECK(item->event->end.clock.day == 31);
		CHECK((item->event->marks & CE_NOTES_RICH) != 0);
		CHECK((item->event->marks & CE_NOTES_CUT) != 0);
		CHECK(test_text_same(item->event->link, "https://example.org/e"));
		CHECK(item->series == NULL);
		CHECK(item->event->original[0] == '\0');
		ce_item_free(item);
	}

	/* A removed turn needs no time. */
	item = test_item_read(gone);
	if (item != NULL) {
		CHECK(item->kind == CE_ITEM_GONE);
		CHECK(test_text_same(item->series, "i/x/AAMk1"));
		CHECK(test_text_same(item->event->original, "20270105T100000"));
		ce_item_free(item);
	}

	/* The master is not read for a single event or a series. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"o2\",\"series\":5,\"original\":5,\"start\":{\"t\":\"20261229\"}}");
	if (item != NULL) {
		CHECK(item->series == NULL);
		CHECK(item->event->original[0] == '\0');
		ce_item_free(item);
	}

	/* Freeing nothing is allowed. */
	ce_item_free(NULL);
}

/* Checks how the end is made from the start. */
static void
test_ends(void)
{
	struct ce_item *item;
	int error;

	/* A day without an end lasts that day. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261231\"}}");
	if (item != NULL) {
		CHECK(item->event->end.all_day == 1);
		CHECK(item->event->end.clock.year == 2027);
		CHECK(item->event->end.clock.month == 1);
		CHECK(item->event->end.clock.day == 1);
		ce_item_free(item);
	}

	/* A time without an end ends at once. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\"}}");
	if (item != NULL) {
		test_when_same(&item->event->start, &item->event->end);
		ce_item_free(item);
	}

	/* An end before the start is moved to it. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\"},"
			      "\"end\":{\"t\":\"20261229T090000\",\"z\":\"Asia/Tokyo\"}}");
	if (item != NULL) {
		test_when_same(&item->event->start, &item->event->end);
		ce_item_free(item);
	}

	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"end\":{\"t\":\"20261220\"}}");
	if (item != NULL) {
		test_when_same(&item->event->start, &item->event->end);
		ce_item_free(item);
	}

	/* Moments are compared, not clocks: this end is later than the start. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229T100000\",\"z\":\"Asia/Tokyo\"},"
			      "\"end\":{\"t\":\"20261229T020000\",\"z\":\"UTC\"}}");
	if (item != NULL) {
		CHECK(item->event->end.clock.hour == 2);
		ce_item_free(item);
	}

	/* A day and a time do not go together. */
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"end\":{\"t\":\"20261229T100000\"}}");
	CHECK(error == EINVAL);
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229T100000\"},\"end\":{\"t\":\"20261230\"}}");
	CHECK(error == EINVAL);

	/* Nor are they written together. */
	item = test_item_read(test_series);
	if (item != NULL) {
		item->event->end.all_day = 1;
		error = test_write_error(item);
		CHECK(error == EINVAL);
		ce_item_free(item);
	}
}

/* Checks how the alarms are told. */
static void
test_alarms(void)
{
	struct ce_item *item;
	struct ce_item *back;
	char *text;
	size_t length;
	int error;

	/* Nothing told means no alarm. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"}}");
	if (item != NULL) {
		CHECK(item->event->marks == CE_ALARM_NONE);
		CHECK(item->event->alarm_count == 0);
		back = test_again(item);
		if (back != NULL)
			test_item_same(item, back);
		ce_item_free(back);
		ce_item_free(item);
	}

	/* An empty list is no alarm too. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"alarms\":[]}");
	if (item != NULL) {
		CHECK(item->event->marks == CE_ALARM_NONE);
		ce_item_free(item);
	}

	/* The calendar's alarms: the list is not read and not written. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"alarm_default\":1,\"alarms\":[5]}");
	if (item != NULL) {
		CHECK(item->event->marks == CE_ALARM_DEFAULT);
		CHECK(item->event->alarm_count == 0);
		text = NULL;
		length = 0;
		error = ce_item_write(item, &text, &length);
		CHECK(error == 0);
		if (error == 0) {
			CHECK(strstr(text, "\"alarms\"") == NULL);
			CHECK(strstr(text, "\"alarm_default\"") != NULL);
			free(text);
		}
		back = test_again(item);
		if (back != NULL)
			test_item_same(item, back);
		ce_item_free(back);
		ce_item_free(item);
	}

	/* A list of its own stays as it is. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"alarms\":[10,-5]}");
	if (item != NULL) {
		CHECK(item->event->marks == 0);
		CHECK(item->event->alarm_count == 2);
		CHECK(item->event->alarms[0] == 10);
		CHECK(item->event->alarms[1] == -5);
		back = test_again(item);
		if (back != NULL)
			test_item_same(item, back);
		ce_item_free(back);
		ce_item_free(item);
	}

	/* Eleven are too many. */
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"alarms\":[1,2,3,4,5,6,7,8,9,10,11]}");
	CHECK(error == EINVAL);

	/* What could not be read back is not written. */
	item = test_item_read(test_series);
	if (item != NULL) {
		item->event->alarm_count = 11;
		error = test_write_error(item);
		CHECK(error == EINVAL);
		item->event->alarm_count = 1;
		item->event->alarms[0] = 2000000;
		error = test_write_error(item);
		CHECK(error == EINVAL);
		ce_item_free(item);
	}
}

/* Checks what is cut and what is refused at the limits. */
static void
test_limits(void)
{
	struct ce_item *item;
	struct ce_item *back;
	char *text;
	size_t at;
	int error;

	/* 21846 letters of three bytes are 65538 bytes; 21845 of them stay. */
	text = malloc(70000);
	CHECK(text != NULL);
	if (text == NULL)
		return;
	item = test_item_read(test_series);
	if (item == NULL) {
		free(text);
		return;
	}

	for (at = 0; at < 21846; at++)
		memcpy(text + at * 3, "\xe3\x81\x82", 3);
	text[65538] = '\0';
	error = ce_event_text(&item->event->notes, text);
	CHECK(error == 0);

	/* 1025 bytes of title are cut to 1024. */
	memset(text, 't', 1025);
	text[1025] = '\0';
	error = ce_event_text(&item->event->title, text);
	CHECK(error == 0);

	/* A link too long is left out. */
	memset(text, 'l', 2049);
	text[2049] = '\0';
	error = ce_event_text(&item->event->link, text);
	CHECK(error == 0);

	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->notes != NULL);
		if (back->event->notes != NULL)
			CHECK(strlen(back->event->notes) == 65535);
		CHECK((back->event->marks & CE_NOTES_CUT) != 0);
		CHECK(back->event->title != NULL);
		if (back->event->title != NULL)
			CHECK(strlen(back->event->title) == 1024);
		CHECK(back->event->link == NULL);
		ce_item_free(back);
	}

	/* A link that just fits stays. */
	memset(text, 'l', 2048);
	text[2048] = '\0';
	error = ce_event_text(&item->event->link, text);
	CHECK(error == 0);
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->link != NULL);
		ce_item_free(back);
	}

	/* What names another thing is not cut. */
	memset(text, 'e', 1025);
	text[1025] = '\0';
	error = ce_event_text(&item->event->etag, text);
	CHECK(error == 0);
	error = test_write_error(item);
	CHECK(error == EMSGSIZE);

	error = ce_event_text(&item->event->etag, "e7");
	CHECK(error == 0);
	memset(text, 'i', 2049);
	text[2049] = '\0';
	error = ce_event_text(&item->event->id, text);
	CHECK(error == 0);
	error = test_write_error(item);
	CHECK(error == EMSGSIZE);

	/* Without an id there is nothing to write. */
	error = ce_event_text(&item->event->id, NULL);
	CHECK(error == 0);
	error = test_write_error(item);
	CHECK(error == EINVAL);
	error = ce_event_text(&item->event->id, "a");
	CHECK(error == 0);

	/* A kind nobody knows is not written. */
	item->kind = 9;
	error = test_write_error(item);
	CHECK(error == EINVAL);

	/* A change needs its master and its turn. */
	item->kind = CE_ITEM_CHANGE;
	error = test_write_error(item);
	CHECK(error == EINVAL);
	item->series = strdup("i/x/AAMk1");
	CHECK(item->series != NULL);
	error = test_write_error(item);
	CHECK(error == EINVAL);
	strcpy(item->event->original, "x");
	error = test_write_error(item);
	CHECK(error == EINVAL);
	strcpy(item->event->original, "20270105T100000");
	error = test_write_error(item);
	CHECK(error == 0);

	ce_item_free(item);
	free(text);
}

/* Checks the repetition lines. */
static void
test_lines(void)
{
	static const struct test_line rows[] = {
		{ "RRULE:FREQ=DAILY", 1 },
		{ "EXDATE;TZID=Asia/Tokyo:20270105T100000", 1 },
		{ "RDATE;VALUE=DATE:20270105", 1 },
		{ "EXRULE:FREQ=DAILY", 1 },
		{ "RRULES:x", 0 },
		{ "SUMMARY:x", 0 },
		{ "RRULE", 0 },
		{ "rrule:x", 0 },
		{ "RRULE:a\\nATTACH:b", 0 },
		{ "RRULE:a\\u007fb", 0 },
		{ "", 0 }
	};
	struct ce_item *item;
	struct ce_item *source;
	char text[1024];
	char *long_text;
	char *line;
	size_t at;
	size_t used;
	int error;
	int expected;

	source = test_item_read(test_series);
	if (source == NULL)
		return;

	/* Each line is read, and the same bytes are refused on writing. */
	for (at = 0; at < sizeof(rows) / sizeof(rows[0]); at++) {
		snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"rules\":[\"%s\"]}", rows[at].line);
		expected = EINVAL;
		if (rows[at].passes != 0)
			expected = 0;
		error = test_read_error(text);
		CHECK(error == expected);
		if (error != expected)
			printf("line row %u (read)\n", (unsigned)at);

		/* The escapes of the text are one byte in the line itself. */
		item = test_item_read(test_series);
		if (item == NULL)
			continue;
		free(item->rules[0]);
		if (at == 8)
			item->rules[0] = strdup("RRULE:a\nATTACH:b");
		else if (at == 9)
			item->rules[0] = strdup("RRULE:a\x7f" "b");
		else
			item->rules[0] = strdup(rows[at].line);
		error = test_write_error(item);
		CHECK(error == expected);
		if (error != expected)
			printf("line row %u (write)\n", (unsigned)at);
		ce_item_free(item);
	}

	/* 65 lines are too many on either side. */
	used = (size_t)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"rules\":[");
	for (at = 0; at < 65; at++)
		used += (size_t)snprintf(text + used, sizeof(text) - used, "%s\"RRULE:x\"", at == 0 ? "" : ",");
	snprintf(text + used, sizeof(text) - used, "]}");
	error = test_read_error(text);
	CHECK(error == EINVAL);
	item = test_item_read(test_series);
	if (item != NULL) {
		free(item->rules[0]);
		free(item->rules);
		item->rules = calloc(65, sizeof(*item->rules));
		CHECK(item->rules != NULL);
		if (item->rules != NULL) {
			for (at = 0; at < 65; at++)
				item->rules[at] = strdup("RRULE:x");
			item->rule_count = 65;
			error = test_write_error(item);
			CHECK(error == EMSGSIZE);
		} else {
			item->rule_count = 0;
		}
		ce_item_free(item);
	}

	/* A line longer than its limit. */
	long_text = malloc(CE_ITEM_RULE_MAX + 256);
	line = malloc(CE_ITEM_RULE_MAX + 2);
	CHECK(long_text != NULL);
	CHECK(line != NULL);
	if (long_text != NULL && line != NULL) {
		memset(line, 'x', CE_ITEM_RULE_MAX + 1);
		memcpy(line, "RRULE:", 6);
		line[CE_ITEM_RULE_MAX + 1] = '\0';
		snprintf(long_text, CE_ITEM_RULE_MAX + 256, "{\"v\":1,\"kind\":\"series\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"rules\":[\"%s\"]}", line);
		error = test_read_error(long_text);
		CHECK(error == EINVAL);
		free(source->rules[0]);
		source->rules[0] = strdup(line);
		error = test_write_error(source);
		CHECK(error == EMSGSIZE);
	}
	free(long_text);
	free(line);
	ce_item_free(source);
}

/* Reads records of wrong shapes. */
static void
test_refused(void)
{
	static const struct test_refused rows[] = {
		{ "{\"v\":2,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"}}", ENOTSUP },
		{ "{\"v\":1,\"id\":\"a\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"task\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":1,\"id\":\"a\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\"}", EINVAL },
		{ "{\"v\":1,\"kind\":\"series\",\"id\":\"a\"}", EINVAL },
		{ "{\"v\":1,\"kind\":\"turn\",\"id\":\"a\",\"series\":\"s\",\"original\":\"20261229\"}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":\"20261229\"}", EINVAL },
		{ "{\"v\":1,\"kind\":\"change\",\"id\":\"a\",\"original\":\"20261229\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"change\",\"id\":\"a\",\"series\":\"\",\"original\":\"20261229\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"change\",\"id\":\"a\",\"series\":\"s\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"change\",\"id\":\"a\",\"series\":\"s\",\"original\":\"x\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"gone\",\"id\":\"a\",\"series\":\"s\"}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"title\":5,\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"notes_rich\":2,\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"link\":5,\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"series\",\"id\":\"a\",\"rules\":\"RRULE:x\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"series\",\"id\":\"a\",\"rules\":[5],\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"partly\":2,\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"turns\":\"1\",\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"alarm_default\":2,\"start\":{\"t\":\"20261229\"}}", EINVAL },
		{ "[1]", EINVAL },
		{ "{\"v\":1", EINVAL }
	};
	size_t at;
	int error;

	/* Each row gives its error and no item. */
	for (at = 0; at < sizeof(rows) / sizeof(rows[0]); at++) {
		error = test_read_error(rows[at].text);
		CHECK(error == rows[at].error);
		if (error != rows[at].error)
			printf("row %u\n", (unsigned)at);
	}

	/* Nothing to read from. */
	error = ce_item_read(NULL, 0, NULL);
	CHECK(error == EINVAL);
}

/* Checks that two trees, either of which may be absent, are written the same. */
static void
test_text_of_json_same(
	const struct mj_value *one,
	const struct mj_value *other)
{
	char *first;
	char *second;
	size_t length;
	int error;

	/* Two absent trees are the same, one is not. */
	if (one == NULL || other == NULL) {
		CHECK(one == NULL && other == NULL);
		return;
	}

	first = NULL;
	second = NULL;
	error = ol_json_write(one, &first, &length);
	CHECK(error == 0);
	error = ol_json_write(other, &second, &length);
	CHECK(error == 0);
	CHECK(test_text_same(first, second));
	free(first);
	free(second);
}

/* Gives a text of count bytes that are all the same. */
static char *
test_fill(
	size_t count,
	char byte)
{
	char *text;

	text = malloc(count + 1);
	CHECK(text != NULL);
	if (text == NULL)
		exit(1);
	memset(text, byte, count);
	text[count] = '\0';

	/* Succeeded: the caller frees the text. */
	return text;
}

/*
 * Gives an event count people.  Their mails start with their number, so that
 * they can be told apart; the event owns them.
 */
static void
test_set_people(
	struct ce_event *event,
	size_t count,
	size_t name_length,
	size_t mail_length,
	char byte)
{
	size_t at;
	char number[16];

	event->people = calloc(count, sizeof(*event->people));
	CHECK(event->people != NULL);
	if (event->people == NULL)
		exit(1);

	/* Fills one person after another. */
	for (at = 0; at < count; at++) {
		event->people[at].name = test_fill(name_length, byte);
		event->people[at].mail = test_fill(mail_length, byte);
		snprintf(number, sizeof(number), "%03u", (unsigned)at);
		memcpy(event->people[at].mail, number, 3);
		event->person_count = at + 1;
	}
}

/* Replaces the lines of a series with count lines of length bytes. */
static void
test_set_rules(
	struct ce_item *item,
	size_t count,
	size_t length)
{
	size_t at;

	/* Releases the lines that were there. */
	for (at = 0; at < item->rule_count; at++)
		free(item->rules[at]);
	free(item->rules);
	item->rule_count = 0;

	item->rules = calloc(count, sizeof(*item->rules));
	CHECK(item->rules != NULL);
	if (item->rules == NULL)
		exit(1);

	/* Each is "RRULE:" and then 'x' to the length. */
	for (at = 0; at < count; at++) {
		item->rules[at] = test_fill(length, 'x');
		memcpy(item->rules[at], "RRULE:", 6);
		item->rule_count = at + 1;
	}
}

/* Reads a meeting that tells the people and what may be done. */
static void
test_people(void)
{
	static const char meeting[] =
		"{\"v\":1,\"kind\":\"one\",\"id\":\"m1\",\"start\":{\"t\":\"20261229\"},"
		"\"people\":[{\"name\":\"Ann\",\"mail\":\"ann@example.org\",\"answer\":\"yes\",\"self\":1,\"host\":1},"
		"{\"mail\":\"bob@example.org\",\"answer\":\"none\",\"part\":\"may\"}],"
		"\"people_count\":340,\"answer\":\"host\",\"can\":[\"change\",\"when\",\"delete\"],\"more\":[\"online\"],"
		"\"tells\":[\"change\",\"delete\"],\"show\":\"free\",\"private\":1}";
	struct ce_item *item;
	const struct ce_event *event;

	item = test_item_read(meeting);
	if (item == NULL)
		return;
	event = item->event;

	CHECK(event->person_count == 2);
	CHECK(event->people_all == 340);
	if (event->person_count == 2) {
		CHECK(test_text_same(event->people[0].name, "Ann"));
		CHECK(test_text_same(event->people[0].mail, "ann@example.org"));
		CHECK(event->people[0].answer == CE_ANSWER_YES);
		CHECK(event->people[0].part == CE_PART_MUST);
		CHECK(event->people[0].self == 1);
		CHECK(event->people[0].host == 1);
		CHECK(event->people[1].name == NULL);
		CHECK(test_text_same(event->people[1].mail, "bob@example.org"));
		CHECK(event->people[1].answer == CE_ANSWER_NONE);
		CHECK(event->people[1].part == CE_PART_MAY);
		CHECK(event->people[1].self == 0);
		CHECK(event->people[1].host == 0);
	}
	CHECK(event->answer == CE_ANSWER_HOST);
	CHECK(event->can == (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_DELETE));
	CHECK(event->more == CE_MORE_ONLINE);
	CHECK(event->marks == (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_PRIVATE | CE_ALARM_NONE));
	CHECK(event->show == CE_SHOW_FREE);
	ce_item_free(item);

	test_round(meeting);

	/* A count smaller than the people told is taken as their number. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"m2\",\"start\":{\"t\":\"20261229\"},\"people\":[{},{}],\"people_count\":1}");
	if (item != NULL) {
		CHECK(item->event->person_count == 2);
		CHECK(item->event->people_all == 2);
		ce_item_free(item);
	}

	/* Nothing told: nothing may be done, and nobody is there. */
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"m3\",\"start\":{\"t\":\"20261229\"}}");
	if (item != NULL) {
		CHECK(item->event->can == 0);
		CHECK(item->event->more == 0);
		CHECK(item->event->show == CE_SHOW_BUSY);
		CHECK(item->event->answer == CE_ANSWER_NONE);
		CHECK(item->event->person_count == 0);
		CHECK(item->event->people == NULL);
		CHECK(item->event->people_all == 0);
		ce_item_free(item);
	}
}

/* Reads a record that adds one field to the smallest one. */
static void
test_word_record(
	const char *field,
	unsigned *can,
	unsigned *more,
	unsigned *marks)
{
	struct ce_item *item;
	char text[512];

	*can = 0;
	*more = 0;
	*marks = 0;
	snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},%s}", field);
	item = test_item_read(text);
	if (item == NULL)
		return;
	*can = item->event->can;
	*more = item->event->more;
	*marks = item->event->marks & ~CE_ALARM_NONE;
	ce_item_free(item);

	test_round(text);
}

/* Takes each word through a read and a write. */
static void
test_words(void)
{
	static const char *const can_words[] = {
		"change", "when", "notes", "delete", "answer", "alarm", "quiet", "quiet_one"
	};
	static const unsigned can_bits[] = {
		CE_CAN_CHANGE, CE_CAN_WHEN, CE_CAN_NOTES, CE_CAN_DELETE, CE_CAN_ANSWER, CE_CAN_ALARM, CE_CAN_QUIET, CE_CAN_QUIET_ONE
	};
	static const char *const more_words[] = {
		"attachments", "online", "categories", "color", "private", "show", "rich", "other"
	};
	static const unsigned more_bits[] = {
		CE_MORE_ATTACHMENTS, CE_MORE_ONLINE, CE_MORE_CATEGORIES, CE_MORE_COLOR, CE_MORE_PRIVATE, CE_MORE_SHOW, CE_MORE_RICH, CE_MORE_OTHER
	};
	static const char *const tells_words[] = { "change", "delete", "alarm" };
	static const unsigned tells_bits[] = { CE_TELLS_CHANGE, CE_TELLS_DELETE, CE_TELLS_ALARM };
	static const char *const show_words[] = { "busy", "free", "tentative", "away", "elsewhere" };
	static const char *const answer_words[] = { "none", "yes", "maybe", "no", "host" };
	static const char *const part_words[] = { "must", "may", "room" };
	static const struct test_refused refused[] = {
		{ "\"can\":[5]", EINVAL },
		{ "\"can\":\"delete\"", EINVAL },
		{ "\"more\":{}", EINVAL },
		{ "\"tells\":[null]", EINVAL },
		{ "\"show\":5", EINVAL },
		{ "\"answer\":5", EINVAL },
		{ "\"people\":[5]", EINVAL },
		{ "\"people\":{}", EINVAL },
		{ "\"people\":[{\"name\":5}]", EINVAL },
		{ "\"people\":[{\"mail\":5}]", EINVAL },
		{ "\"people\":[{\"answer\":5}]", EINVAL },
		{ "\"people\":[{\"part\":5}]", EINVAL },
		{ "\"people\":[{\"self\":2}]", EINVAL },
		{ "\"people\":[{\"host\":\"1\"}]", EINVAL },
		{ "\"people_count\":-1", EINVAL },
		{ "\"people_count\":1000001", EINVAL },
		{ "\"private\":2", EINVAL }
	};
	struct ce_item *item;
	char field[256];
	char many[1024];
	size_t at;
	size_t used;
	unsigned can;
	unsigned more;
	unsigned marks;
	int error;

	/* Every word of the sets stands for its bit. */
	for (at = 0; at < 8; at++) {
		snprintf(field, sizeof(field), "\"can\":[\"%s\"]", can_words[at]);
		test_word_record(field, &can, &more, &marks);
		CHECK(can == can_bits[at]);
		snprintf(field, sizeof(field), "\"more\":[\"%s\"]", more_words[at]);
		test_word_record(field, &can, &more, &marks);
		CHECK(more == more_bits[at]);
	}
	for (at = 0; at < 3; at++) {
		snprintf(field, sizeof(field), "\"tells\":[\"%s\"]", tells_words[at]);
		test_word_record(field, &can, &more, &marks);
		CHECK(marks == tells_bits[at]);
	}

	/* Every word of the single values stands for its number. */
	for (at = 0; at < 5; at++) {
		snprintf(field, sizeof(field), "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"show\":\"%s\",\"answer\":\"%s\"}",
			 show_words[at], answer_words[at]);
		item = test_item_read(field);
		if (item != NULL) {
			CHECK(item->event->show == (unsigned)at);
			CHECK(item->event->answer == (unsigned)at);
			ce_item_free(item);
		}
		test_round(field);
	}
	for (at = 0; at < 3; at++) {
		snprintf(field, sizeof(field), "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"people\":[{\"part\":\"%s\"}]}", part_words[at]);
		item = test_item_read(field);
		if (item != NULL) {
			CHECK(item->event->person_count == 1);
			if (item->event->person_count == 1)
				CHECK(item->event->people[0].part == (unsigned)at);
			ce_item_free(item);
		}
		test_round(field);
	}

	/* Words nobody knows are passed over or take the usual value. */
	test_word_record("\"can\":[\"fly\",\"delete\"]", &can, &more, &marks);
	CHECK(can == CE_CAN_DELETE);
	test_word_record("\"tells\":[\"shout\"]", &can, &more, &marks);
	CHECK(marks == 0);
	item = test_item_read("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"show\":\"x\",\"answer\":\"x\",\"people\":[{\"answer\":\"x\",\"part\":\"x\"}]}");
	if (item != NULL) {
		CHECK(item->event->show == CE_SHOW_BUSY);
		CHECK(item->event->answer == CE_ANSWER_NONE);
		CHECK(item->event->person_count == 1);
		if (item->event->person_count == 1) {
			CHECK(item->event->people[0].answer == CE_ANSWER_NONE);
			CHECK(item->event->people[0].part == CE_PART_MUST);
		}
		ce_item_free(item);
	}

	/* Wrong shapes are refused. */
	for (at = 0; at < sizeof(refused) / sizeof(refused[0]); at++) {
		snprintf(many, sizeof(many), "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},%s}", refused[at].text);
		error = test_read_error(many);
		CHECK(error == refused[at].error);
		if (error != refused[at].error)
			printf("word row %u\n", (unsigned)at);
	}

	/* A set of 64 words is read, one of 65 is not. */
	used = (size_t)snprintf(many, sizeof(many), "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"can\":[");
	for (at = 0; at < 64; at++)
		used += (size_t)snprintf(many + used, sizeof(many) - used, "%s\"x\"", at == 0 ? "" : ",");
	snprintf(many + used, sizeof(many) - used, "]}");
	error = test_read_error(many);
	CHECK(error == 0);
	snprintf(many + used, sizeof(many) - used, ",\"x\"]}");
	error = test_read_error(many);
	CHECK(error == EINVAL);
}

/* Checks the number of people and the limits of one of them. */
static void
test_many_people(void)
{
	struct ce_item *item;
	struct ce_item *back;
	char *text;
	char *json;
	size_t used;
	size_t at;
	size_t room;
	size_t length;
	int error;

	/* 200 of 340. */
	item = test_item_read(test_series);
	if (item == NULL)
		return;
	test_set_people(item->event, 200, 8, 8, 'n');
	item->event->people_all = 340;
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->person_count == 200);
		CHECK(back->event->people_all == 340);
		test_item_same(item, back);
		ce_item_free(back);
	}

	/* A count not above the number written is not told. */
	item->event->people_all = 200;
	text = NULL;
	length = 0;
	error = ce_item_write(item, &text, &length);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(strstr(text, "people_count") == NULL);
		free(text);
	}
	ce_item_free(item);

	/* 201 are written as the first 200, with the number of all. */
	item = test_item_read(test_series);
	if (item == NULL)
		return;
	test_set_people(item->event, 201, 8, 8, 'n');
	item->event->people_all = 201;
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->person_count == 200);
		CHECK(back->event->people_all == 201);
		ce_item_free(back);
	}
	ce_item_free(item);

	/* 201 in a record are refused. */
	room = 64 * 1024;
	json = malloc(room);
	CHECK(json != NULL);
	if (json == NULL)
		return;
	used = (size_t)snprintf(json, room, "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"people\":[");
	for (at = 0; at < 201; at++)
		used += (size_t)snprintf(json + used, room - used, "%s{}", at == 0 ? "" : ",");
	snprintf(json + used, room - used, "]}");
	error = test_read_error(json);
	CHECK(error == EINVAL);
	free(json);

	/* A long name is cut; a long mail is left out, and the person stays. */
	item = test_item_read(test_series);
	if (item == NULL)
		return;
	test_set_people(item->event, 2, 300, 321, 'n');
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->person_count == 2);
		if (back->event->person_count == 2) {
			CHECK(back->event->people[0].name != NULL);
			if (back->event->people[0].name != NULL)
				CHECK(strlen(back->event->people[0].name) == 256);
			CHECK(back->event->people[0].mail == NULL);
		}
		ce_item_free(back);
	}
	ce_item_free(item);

	/* A mail of 320 bytes stays. */
	item = test_item_read(test_series);
	if (item == NULL)
		return;
	test_set_people(item->event, 1, 256, 320, 'n');
	item->event->people_all = 1;
	back = test_again(item);
	if (back != NULL) {
		test_item_same(item, back);
		ce_item_free(back);
	}
	ce_item_free(item);
}

/* Checks the service's own part, the zones and the whole object. */
static void
test_parts(void)
{
	static const char with_svc[] =
		"{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"svc\":{\"a\":[1,\"x\"],\"b\":{\"c\":true}},"
		"\"zones\":\"BEGIN:VTIMEZONE\\r\\nEND:VTIMEZONE\\r\\n\",\"raw\":\"BEGIN:VCALENDAR\\r\\nEND:VCALENDAR\\r\\n\"}";
	struct ce_item *item;
	struct ce_item *back;
	char *big;
	char *json;
	char *text;
	size_t length;
	size_t room;
	int error;

	/* The three are read and come back unchanged. */
	item = test_item_read(with_svc);
	if (item != NULL) {
		CHECK(item->svc != NULL);
		CHECK(test_text_same(item->zones, "BEGIN:VTIMEZONE\r\nEND:VTIMEZONE\r\n"));
		CHECK(test_text_same(item->raw, "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n"));
		back = test_again(item);
		if (back != NULL) {
			test_item_same(item, back);
			ce_item_free(back);
		}
		ce_item_free(item);
	}

	/* The service's part is an object. */
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"svc\":5}");
	CHECK(error == EINVAL);
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"zones\":5}");
	CHECK(error == EINVAL);
	error = test_read_error("{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"raw\":5}");
	CHECK(error == EINVAL);

	/* Zones and a whole object over their limits are refused in a record. */
	room = 600 * 1024;
	json = malloc(room);
	CHECK(json != NULL);
	if (json == NULL)
		return;
	big = test_fill(64 * 1024 + 1, 'z');
	snprintf(json, room, "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"zones\":\"%s\"}", big);
	error = test_read_error(json);
	CHECK(error == EINVAL);
	free(big);
	big = test_fill(512 * 1024 + 1, 'r');
	snprintf(json, room, "{\"v\":1,\"kind\":\"one\",\"id\":\"a\",\"start\":{\"t\":\"20261229\"},\"raw\":\"%s\"}", big);
	error = test_read_error(json);
	CHECK(error == EINVAL);
	free(big);
	free(json);

	/* Zones over their limit are left out when written. */
	item = test_item_read(test_series);
	if (item == NULL)
		return;
	item->zones = test_fill(64 * 1024 + 1, 'z');
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->zones == NULL);
		ce_item_free(back);
	}
	free(item->zones);

	/* Zones of the limit stay. */
	item->zones = test_fill(64 * 1024, 'z');
	back = test_again(item);
	if (back != NULL) {
		CHECK(test_text_same(back->zones, item->zones));
		ce_item_free(back);
	}

	/* The service's part over its limit is refused when written. */
	big = test_fill(64 * 1024, 's');
	item->svc = mj_new(MJ_OBJECT);
	CHECK(item->svc != NULL);
	if (item->svc != NULL) {
		error = ol_json_set_text(item->svc, "k", big);
		CHECK(error == 0);
		text = NULL;
		length = 0;
		error = ce_item_write(item, &text, &length);
		CHECK(error == EMSGSIZE);
		free(text);
	}
	free(big);
	ce_item_free(item);
}

/* Checks what is dropped when an item is too large to be held. */
static void
test_cuts(void)
{
	struct ce_item *item;
	struct ce_item *back;
	char *big;
	char *text;
	size_t length;
	int error;

	item = test_item_read(test_series);
	if (item == NULL)
		return;
	item->event->can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES;

	/* The largest whole object and notes fit together. */
	item->raw = test_fill(512 * 1024, 'x');
	item->event->notes = test_fill(65536, 'x');
	back = test_again(item);
	if (back != NULL) {
		test_item_same(item, back);
		ce_item_free(back);
	}

	/* A whole object that doubles in the text: notes, then it, go. */
	memset(item->raw, '"', 512 * 1024);
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->raw == NULL);
		CHECK(back->event->can == 0);
		CHECK(back->event->notes == NULL);
		CHECK((back->event->marks & CE_NOTES_CUT) != 0);
		ce_item_free(back);
	}

	/* The item that was given is not changed. */
	CHECK(item->event->notes != NULL);
	if (item->event->notes != NULL)
		CHECK(strlen(item->event->notes) == 65536);
	CHECK(item->raw != NULL);
	if (item->raw != NULL)
		CHECK(strlen(item->raw) == 512 * 1024);
	CHECK(item->event->can == (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES));
	CHECK(item->event->marks == 0);

	/* A whole object over its limit is left out; the notes stay. */
	free(item->raw);
	item->raw = test_fill(512 * 1024 + 1, 'x');
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->raw == NULL);
		CHECK(back->event->can == 0);
		CHECK(back->event->notes != NULL);
		ce_item_free(back);
	}

	/* Notes of line breaks are six times as long in the text: they go. */
	free(item->raw);
	item->raw = test_fill(300 * 1024, 'x');
	memset(item->event->notes, '\n', 65536);
	big = test_fill(60000, 'x');
	item->svc = mj_new(MJ_OBJECT);
	CHECK(item->svc != NULL);
	if (item->svc != NULL) {
		error = ol_json_set_text(item->svc, "k", big);
		CHECK(error == 0);
	}
	free(big);
	test_set_rules(item, 4, 120 * 1024);
	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->notes == NULL);
		CHECK((back->event->marks & CE_NOTES_CUT) != 0);
		CHECK(back->raw != NULL);
		CHECK(back->event->can == (CE_CAN_CHANGE | CE_CAN_WHEN));
		CHECK(back->rule_count == 4);
		ce_item_free(back);
	}

	/* Nor did this change what was given. */
	CHECK(item->event->notes != NULL);
	if (item->event->notes != NULL)
		CHECK(strlen(item->event->notes) == 65536);
	CHECK(item->raw != NULL);
	CHECK(item->event->can == (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES));
	CHECK(item->event->marks == 0);

	/* Lines alone over the limit cannot be held at all. */
	test_set_rules(item, 8, 120 * 1024);
	text = NULL;
	length = 0;
	error = ce_item_write(item, &text, &length);
	CHECK(error == EMSGSIZE);
	CHECK(text == NULL);
	CHECK(length == 0);
	free(text);
	ce_item_free(item);
}

/* Checks which people stay in a large meeting. */
static void
test_people_cut(void)
{
	struct ce_item *item;
	struct ce_item *back;
	struct ce_group group;
	char number[4];
	size_t at;
	unsigned expected;
	int others;
	int order;

	item = test_item_read(test_series);
	if (item == NULL)
		return;

	/* 200 people with long names, oneself first and the host late. */
	test_set_people(item->event, 200, 256, 320, '"');
	item->event->people[0].self = 1;
	item->event->people[150].host = 1;
	item->event->people_all = 200;
	test_set_rules(item, 6, 120 * 1024);

	back = test_again(item);
	if (back != NULL) {
		CHECK(back->event->person_count == 12);
		CHECK(back->event->people_all == 200);
		if (back->event->person_count == 12) {
			CHECK(back->event->people[0].self == 1);
			CHECK(back->event->people[11].host == 1);

			/* Oneself, the first ten others, and the host. */
			for (at = 0; at < 12; at++) {
				expected = (unsigned)at;
				if (at == 11)
					expected = 150;
				snprintf(number, sizeof(number), "%03u", expected);
				order = memcmp(back->event->people[at].mail, number, 3);
				CHECK(order == 0);
			}
		}

		/* The meeting does not look like one of oneself only. */
		memset(&group, 0, sizeof(group));
		group.master = back->event;
		others = ce_group_others(&group);
		CHECK(others == 1);
		ce_item_free(back);
	}

	/* The people given are all still there. */
	CHECK(item->event->person_count == 200);
	CHECK(item->event->people_all == 200);
	ce_item_free(item);
}
