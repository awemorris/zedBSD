/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the records of accounts' calendars (core/record.c).
 *
 * The names of the streams and of the items are compared with digests taken
 * with another program.  A record is written and read back field by field,
 * and records of wrong shapes are read and refused.
 */

#include "userland/desktop/calendar/core/record.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A record that is refused: its text and the error it gives. */
struct test_refused {
	const char *text;
	int error;
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_text_same(const char *one, const char *other);
static void test_stream(void);
static void test_item(void);
static void test_full(void);
static void test_least(void);
static void test_limits(void);
static void test_refused(void);
static int test_read(const char *text, struct ce_calendar *calendar);
static int test_written(const struct ce_calendar *calendar);
static void test_base(struct ce_calendar *calendar);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_stream();
	test_item();
	test_full();
	test_least();
	test_limits();
	test_refused();

	/* Reports the failures. */
	if (failures != 0) {
		printf("calendar-record: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-record: PASS\n");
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

/* Checks the short names of calendars. */
static void
test_stream(void)
{
	char stream[CE_STREAM_ROOM];
	int error;

	/* Two ids against their digests. */
	error = ce_stream_of("primary", stream);
	CHECK(error == 0);
	CHECK(test_text_same(stream, "986a1b7135f49861"));
	error = ce_stream_of("home@example.org", stream);
	CHECK(error == 0);
	CHECK(test_text_same(stream, "4283bc2ea3bd74e2"));

	/* An absent or empty id leaves the output empty. */
	memset(stream, 'z', sizeof(stream));
	error = ce_stream_of(NULL, stream);
	CHECK(error == EINVAL);
	CHECK(stream[0] == '\0');
	memset(stream, 'z', sizeof(stream));
	error = ce_stream_of("", stream);
	CHECK(error == EINVAL);
	CHECK(stream[0] == '\0');

	/* There is nowhere to write to. */
	error = ce_stream_of("primary", NULL);
	CHECK(error == EINVAL);
}

/* Checks the ids of items in keys. */
static void
test_item(void)
{
	char id[CE_ITEM_ID_ROOM];
	char service[256];
	int error;

	/* A short id stays as it is. */
	error = ce_item_id("abc", id);
	CHECK(error == 0);
	CHECK(test_text_same(id, "abc"));

	/* 200 bytes still fit. */
	memset(service, 'b', 200);
	service[200] = '\0';
	error = ce_item_id(service, id);
	CHECK(error == 0);
	CHECK(test_text_same(id, service));

	/* 201 bytes are digested. */
	memset(service, 'b', 201);
	service[201] = '\0';
	error = ce_item_id(service, id);
	CHECK(error == 0);
	CHECK(test_text_same(id, "#19f51486875f748c330c89b33c18650b8c50795ecbbe449374cf9eafdd73b3b4"));

	/* So is a short id that looks like a digest. */
	error = ce_item_id("#x", id);
	CHECK(error == 0);
	CHECK(test_text_same(id, "#acfa92747bb3b6fcdd0e61da682d2fc4fa45c96f5315faeebfd94fa2697e5a9d"));

	/* An absent or empty id leaves the output empty. */
	memset(id, 'z', sizeof(id));
	error = ce_item_id(NULL, id);
	CHECK(error == EINVAL);
	CHECK(id[0] == '\0');
	memset(id, 'z', sizeof(id));
	error = ce_item_id("", id);
	CHECK(error == EINVAL);
	CHECK(id[0] == '\0');

	/* There is nowhere to write to. */
	error = ce_item_id("abc", NULL);
	CHECK(error == EINVAL);
}

/* Writes a record with every field set and reads it back. */
static void
test_full(void)
{
	struct ce_calendar written;
	struct ce_calendar read;
	char id[] = "primary";
	char name[] = "\xe4\xbb\x95\xe4\xba\x8b \"A\"";
	char zone[] = "Asia/Tokyo";
	char etag[] = "\"etag-1\"";
	char *text;
	size_t length;
	int error;

	/* Every field gets a value other than its default. */
	memset(&written, 0, sizeof(written));
	memcpy(written.stream, "not this one", 13);
	written.id = id;
	written.name = name;
	written.zone = zone;
	written.etag = etag;
	written.has_color = 1;
	written.color = 0x0a0b0cU;
	written.first = 1;
	written.can_write = 1;
	written.selected = 0;
	written.one_alarm = 1;
	written.mode = CE_MODE_DELTA;
	memcpy(written.from, "20251201", 9);
	memcpy(written.to, "20290101", 9);
	written.alarms[0] = 10;
	written.alarms[1] = -5;
	written.alarm_count = 2;
	written.absent = 1;
	written.absent_since = 1798506000;
	memcpy(written.month, "202612", 7);
	written.order = 3;

	text = NULL;
	length = 0;
	error = ce_calendar_write(&written, &text, &length);
	CHECK(error == 0);
	CHECK(text != NULL);
	if (text == NULL)
		return;

	memset(&read, 0xaa, sizeof(read));
	error = ce_calendar_read(text, length, &read);
	CHECK(error == 0);
	free(text);

	/* The stream comes from the id, not from what the writer held. */
	CHECK(test_text_same(read.stream, "986a1b7135f49861"));
	CHECK(test_text_same(read.id, id));
	CHECK(test_text_same(read.name, name));
	CHECK(test_text_same(read.zone, zone));
	CHECK(test_text_same(read.etag, etag));
	CHECK(read.has_color == 1);
	CHECK(read.color == 0x0a0b0cU);
	CHECK(read.first == 1);
	CHECK(read.can_write == 1);
	CHECK(read.selected == 0);
	CHECK(read.one_alarm == 1);
	CHECK(read.mode == CE_MODE_DELTA);
	CHECK(test_text_same(read.from, "20251201"));
	CHECK(test_text_same(read.to, "20290101"));
	CHECK(read.alarm_count == 2);
	CHECK(read.alarms[0] == 10);
	CHECK(read.alarms[1] == -5);
	CHECK(read.absent == 1);
	CHECK(read.absent_since == 1798506000);
	CHECK(test_text_same(read.month, "202612"));
	CHECK(read.order == 3);

	ce_calendar_clear(&read);
	CHECK(read.id == NULL);
	CHECK(read.name == NULL);
	ce_calendar_clear(&read);
	ce_calendar_clear(NULL);
}

/* Reads a record that holds little or holds what is not known. */
static void
test_least(void)
{
	struct ce_calendar calendar;
	int error;

	/* Only the version, the id and the name. */
	error = test_read("{\"v\":1,\"id\":\"primary\",\"name\":\"A\"}", &calendar);
	CHECK(error == 0);
	CHECK(test_text_same(calendar.id, "primary"));
	CHECK(test_text_same(calendar.stream, "986a1b7135f49861"));
	CHECK(test_text_same(calendar.name, "A"));
	CHECK(calendar.zone == NULL);
	CHECK(calendar.etag == NULL);
	CHECK(calendar.has_color == 0);
	CHECK(calendar.color == 0);
	CHECK(calendar.first == 0);
	CHECK(calendar.can_write == 0);
	CHECK(calendar.selected == 1);
	CHECK(calendar.one_alarm == 0);
	CHECK(calendar.mode == CE_MODE_POLL);
	CHECK(calendar.from[0] == '\0');
	CHECK(calendar.to[0] == '\0');
	CHECK(calendar.alarm_count == 0);
	CHECK(calendar.absent == 0);
	CHECK(calendar.absent_since == 0);
	CHECK(calendar.month[0] == '\0');
	CHECK(calendar.order == 0);
	ce_calendar_clear(&calendar);

	/* Unknown fields are passed over. */
	error = test_read("{\"v\":1,\"id\":\"p\",\"new\":[1,{\"a\":2}]}", &calendar);
	CHECK(error == 0);
	CHECK(calendar.name == NULL);
	ce_calendar_clear(&calendar);

	/* An unknown way of telling changes is taken as asking for all. */
	error = test_read("{\"v\":1,\"id\":\"p\",\"mode\":\"push\"}", &calendar);
	CHECK(error == 0);
	CHECK(calendar.mode == CE_MODE_POLL);
	ce_calendar_clear(&calendar);

	/* A colour may be written with capital letters. */
	error = test_read("{\"v\":1,\"id\":\"p\",\"color\":\"#3B82F6\"}", &calendar);
	CHECK(error == 0);
	CHECK(calendar.has_color == 1);
	CHECK(calendar.color == 0x3b82f6U);
	ce_calendar_clear(&calendar);
}

/* Checks what is cut and what is refused on writing. */
static void
test_limits(void)
{
	struct ce_calendar calendar;
	struct ce_calendar read;
	char name[1100];
	char id[2100];
	char etag[1100];
	char zone[200];
	char *text;
	size_t length;
	size_t at;
	int error;

	/* 342 letters of three bytes are 1026 bytes; 341 of them stay. */
	for (at = 0; at < 342; at++)
		memcpy(name + at * 3, "\xe3\x81\x82", 3);
	name[1026] = '\0';
	test_base(&calendar);
	calendar.name = name;
	text = NULL;
	length = 0;
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);
	if (text != NULL) {
		error = ce_calendar_read(text, length, &read);
		CHECK(error == 0);
		CHECK(read.name != NULL);
		if (read.name != NULL) {
			CHECK(strlen(read.name) == 1023);
			CHECK(memcmp(read.name, name, 1023) == 0);
		}
		ce_calendar_clear(&read);
		free(text);
	}

	/* A name that ends at the limit is not cut. */
	memset(name, 'n', 1024);
	name[1024] = '\0';
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);
	if (error == 0) {
		error = ce_calendar_read(text, length, &read);
		CHECK(error == 0);
		CHECK(test_text_same(read.name, name));
		ce_calendar_clear(&read);
		free(text);
	}

	/* What names another thing is not cut. */
	test_base(&calendar);
	memset(id, 'i', 2049);
	id[2049] = '\0';
	calendar.id = id;
	error = test_written(&calendar);
	CHECK(error == EMSGSIZE);

	test_base(&calendar);
	memset(etag, 'e', 1025);
	etag[1025] = '\0';
	calendar.etag = etag;
	error = test_written(&calendar);
	CHECK(error == EMSGSIZE);

	test_base(&calendar);
	memset(zone, 'z', 128);
	zone[128] = '\0';
	calendar.zone = zone;
	error = test_written(&calendar);
	CHECK(error == EMSGSIZE);

	/* A name that is no UTF-8. */
	test_base(&calendar);
	name[0] = (char)0xff;
	name[1] = '\0';
	calendar.name = name;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	/* A record without an id. */
	test_base(&calendar);
	calendar.id = NULL;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	/* What could not be read back is not written. */
	test_base(&calendar);
	memcpy(calendar.from, "20260230", 9);
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	memcpy(calendar.to, "2026", 5);
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	memcpy(calendar.month, "202613", 7);
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.alarm_count = 11;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.alarms[0] = 2000000;
	calendar.alarm_count = 1;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.has_color = 1;
	calendar.color = 0x1000000U;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.absent = 1000001;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.absent_since = -1;
	error = test_written(&calendar);
	CHECK(error == EINVAL);

	test_base(&calendar);
	calendar.order = -1;
	error = test_written(&calendar);
	CHECK(error == EINVAL);
}

/* Reads records of wrong shapes. */
static void
test_refused(void)
{
	static const struct test_refused rows[] = {
		{ "{\"v\":2,\"id\":\"p\"}", ENOTSUP },
		{ "{\"v\":2}", ENOTSUP },
		{ "{\"id\":\"p\"}", EINVAL },
		{ "{\"v\":0,\"id\":\"p\"}", EINVAL },
		{ "{\"v\":\"1\",\"id\":\"p\"}", EINVAL },
		{ "{\"v\":1.5,\"id\":\"p\"}", EINVAL },
		{ "[{\"v\":1,\"id\":\"p\"}]", EINVAL },
		{ "{\"v\":1", EINVAL },
		{ "{\"v\":1}", EINVAL },
		{ "{\"v\":1,\"id\":5}", EINVAL },
		{ "{\"v\":1,\"id\":\"\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"name\":5}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"color\":\"#12345\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"color\":\"#12345g\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"color\":\"123456\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"color\":1}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"from\":\"20260230\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"from\":\"2026\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"to\":\"20260101T100000\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"month\":\"202613\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"month\":\"202600\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"month\":\"2026\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"mode\":1}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"alarms\":[1,2,3,4,5,6,7,8,9,10,11]}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"alarms\":[1.5]}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"alarms\":[\"10\"]}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"alarms\":[2000000]}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"alarms\":5}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"can_write\":2}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"selected\":true}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"order\":\"3\"}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"absent\":-1}", EINVAL },
		{ "{\"v\":1,\"id\":\"p\",\"absent_since\":-1}", EINVAL }
	};
	struct ce_calendar calendar;
	struct ce_calendar empty;
	size_t at;
	size_t count;
	int error;
	int order;

	memset(&empty, 0, sizeof(empty));
	count = sizeof(rows) / sizeof(rows[0]);

	/* Each row gives its error and leaves the output all zero. */
	for (at = 0; at < count; at++) {
		memset(&calendar, 0xaa, sizeof(calendar));
		error = test_read(rows[at].text, &calendar);
		CHECK(error == rows[at].error);
		order = memcmp(&calendar, &empty, sizeof(calendar));
		CHECK(order == 0);
		if (error != rows[at].error || order != 0)
			printf("row %u: %s\n", (unsigned)at, rows[at].text);
		if (error == 0)
			ce_calendar_clear(&calendar);
	}

	/* Nothing to read from. */
	error = ce_calendar_read(NULL, 0, &calendar);
	CHECK(error == EINVAL);
}

/* Reads a record given as a text. */
static int
test_read(
	const char *text,
	struct ce_calendar *calendar)
{
	size_t length;
	int error;

	length = strlen(text);
	error = ce_calendar_read(text, length, calendar);

	/* Succeeded: reports what the reading gave. */
	return error;
}

/* Writes a record that is expected to be refused and drops any text. */
static int
test_written(
	const struct ce_calendar *calendar)
{
	char *text;
	size_t length;
	int error;

	text = NULL;
	length = 0;
	error = ce_calendar_write(calendar, &text, &length);

	/* A refusal gives no text. */
	if (error != 0) {
		CHECK(text == NULL);
		CHECK(length == 0);
	}
	free(text);

	/* Succeeded: reports what the writing gave. */
	return error;
}

/* Sets the smallest record that can be written. */
static void
test_base(
	struct ce_calendar *calendar)
{
	static char id[] = "p";

	memset(calendar, 0, sizeof(*calendar));
	calendar->id = id;
}
