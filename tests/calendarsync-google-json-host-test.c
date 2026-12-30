/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what is sent to Google Calendar for a waiting change
 * (calendarsync/google-json.c).
 *
 * The expected bodies are written by hand from the shape of the service's
 * event resource and the rules of docs/architecture/calendar.md.
 */

#include "userland/desktop/calendarsync/google-json.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The uuid of the creation of the example, and the id it makes. */
#define TEST_UUID "0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0"

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static struct mj_value *test_json(const char *text);
static void test_strip(char *text);
static void test_same(int line, struct mj_value *body, const char *want);
static void test_create_example(void);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	test_create_example();

	/* Tells how the run went. */
	if (failures != 0) {
		printf("calendarsync-google-json: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendarsync-google-json: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	/* Says only the failures. */
	if (ok == 0) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Parses a text the test wrote; the caller owns it. */
static struct mj_value *
test_json(
	const char *text)
{
	struct mj_value *value;
	int error;

	value = NULL;
	error = ol_json_parse(text, strlen(text), &value);
	CHECK(error == 0);

	/* Succeeded: the parsed value, or NULL. */
	return value;
}

/* Takes the white space outside strings out of a written JSON text. */
static void
test_strip(
	char *text)
{
	size_t at;
	size_t used;
	int quoted;

	/* Copies the bytes to keep over the text itself. */
	used = 0U;
	quoted = 0;
	for (at = 0U; text[at] != '\0'; at++) {
		if (quoted != 0 && text[at] == '\\' && text[at + 1U] != '\0') {
			text[used++] = text[at++];
			text[used++] = text[at];
			continue;
		}
		if (text[at] == '"')
			quoted = quoted == 0;
		if (quoted == 0 && (text[at] == ' ' || text[at] == '\n' || text[at] == '\t' || text[at] == '\r'))
			continue;
		text[used++] = text[at];
	}
	text[used] = '\0';
}

/* Checks a body against the expected text, byte for byte without the white space. */
static void
test_same(
	int line,
	struct mj_value *body,
	const char *want)
{
	char *text;
	size_t length;
	int same;
	int error;

	/* A missing body is a failure of its own. */
	test_check(body != NULL, line, "a body was made");
	if (body == NULL)
		return;

	/* Writes the body and takes the white space out. */
	text = NULL;
	error = ol_json_write(body, &text, &length);
	test_check(error == 0, line, "the body is written");
	if (error != 0)
		return;
	test_strip(text);

	/* Compares, and shows both when they differ. */
	same = strcmp(text, want);
	if (same != 0) {
		printf("got:  %s\nwant: %s\n", text, want);
		test_check(0, line, "the body is as expected");
	}
	free(text);
}

/* The example: a weekly meeting with a reminder and one week left out. */
static void
test_create_example(void)
{
	static const char event_json[] =
		"{\"title\":\"Standup\",\"place\":\"\",\"notes\":\"\","
		"\"when\":{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\"}},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"alarms\":[10],\"gone\":[\"20270119T100000\"]}";
	static const char want[] =
		"{\"id\":\"kl0f1e2d3c4b5a69788796a5b4c3d2e1f0\",\"summary\":\"Standup\",\"location\":\"\",\"description\":\"\","
		"\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":10}]},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\"]}";
	struct mj_value *event;
	struct mj_value *body;
	const char *word;
	int error;

	event = test_json(event_json);
	body = NULL;
	word = NULL;
	error = gc_create_body(event, TEST_UUID, &body, &word);
	CHECK(error == 0);
	test_same(__LINE__, body, want);
	mj_free(body);
	mj_free(event);
}
