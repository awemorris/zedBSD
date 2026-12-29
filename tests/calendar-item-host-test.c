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
