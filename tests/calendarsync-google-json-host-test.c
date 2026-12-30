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

#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/zone.h"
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
static void test_create(int line, const char *event_json, const char *want);
static void test_create_refused(int line, const char *event_json, int error_wanted, const char *word_wanted);
static void test_create_times(void);
static void test_create_alarms(void);
static void test_ids(void);
static void test_answers(void);
static void test_original(const char *name, const char *zone, int all_day, const char *want);
static void test_originals(void);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* A time of no zone is read on a system's zone the test names. */
	setenv("TZ", "Asia/Tokyo", 1);
	ce_zone_system_again();
	test_create_example();
	test_create_times();
	test_create_alarms();
	test_ids();
	test_answers();
	test_originals();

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

/* Checks the body of one creation. */
static void
test_create(
	int line,
	const char *event_json,
	const char *want)
{
	struct mj_value *event;
	struct mj_value *body;
	const char *word;
	int error;

	event = test_json(event_json);
	body = NULL;
	word = NULL;
	error = gc_create_body(event, TEST_UUID, &body, &word);
	test_check(error == 0, line, "the creation is made");
	test_same(line, body, want);
	mj_free(body);
	mj_free(event);
}

/* Checks that a creation is not made, and why. */
static void
test_create_refused(
	int line,
	const char *event_json,
	int error_wanted,
	const char *word_wanted)
{
	struct mj_value *event;
	struct mj_value *body;
	const char *word;
	int error;

	event = test_json(event_json);
	body = NULL;
	word = NULL;
	error = gc_create_body(event, TEST_UUID, &body, &word);
	test_check(error == error_wanted, line, "the creation is refused");
	test_check(body == NULL, line, "no body is made");
	if (word_wanted == NULL) {
		test_check(word == NULL, line, "no word");
	} else {
		test_check(word != NULL && strcmp(word, word_wanted) == 0, line, "the word");
	}
	mj_free(body);
	mj_free(event);
}

/* The id the examples make, at the start of a body. */
#define TEST_HEAD "{\"id\":\"kl0f1e2d3c4b5a69788796a5b4c3d2e1f0\",\"summary\":\"A\",\"location\":\"\",\"description\":\"\","

/* The texts every short creation has. */
#define TEST_TEXTS "\"title\":\"A\",\"place\":\"\",\"notes\":\"\","

/* Days, more than one day, zones, a moment, no rule, added and removed days. */
static void
test_create_times(void)
{
	/* A day. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270301\"},\"end\":{\"t\":\"20270302\"}}}",
		TEST_HEAD "\"start\":{\"date\":\"2027-03-01\"},\"end\":{\"date\":\"2027-03-02\"}}");

	/* Two days, the end being the day after. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270301\"},\"end\":{\"t\":\"20270303\"}}}",
		TEST_HEAD "\"start\":{\"date\":\"2027-03-01\"},\"end\":{\"date\":\"2027-03-03\"}}");

	/* New York on either side of the change to summer time, on the 14th of March 2027. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270313T100000\",\"z\":\"America/New_York\"},\"end\":{\"t\":\"20270314T100000\",\"z\":\"America/New_York\"}}}",
		TEST_HEAD "\"start\":{\"dateTime\":\"2027-03-13T10:00:00-05:00\",\"timeZone\":\"America/New_York\"},\"end\":{\"dateTime\":\"2027-03-14T10:00:00-04:00\",\"timeZone\":\"America/New_York\"}}");

	/* And back, on the 7th of November. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20271106T100000\",\"z\":\"America/New_York\"},\"end\":{\"t\":\"20271107T100000\",\"z\":\"America/New_York\"}}}",
		TEST_HEAD "\"start\":{\"dateTime\":\"2027-11-06T10:00:00-04:00\",\"timeZone\":\"America/New_York\"},\"end\":{\"dateTime\":\"2027-11-07T10:00:00-05:00\",\"timeZone\":\"America/New_York\"}}");

	/* A moment of UTC, and a zone told by its Windows name. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270105T100000\",\"z\":\"UTC\"},\"end\":{\"t\":\"20270105T200000\",\"z\":\"Tokyo Standard Time\"}}}",
		TEST_HEAD "\"start\":{\"dateTime\":\"2027-01-05T10:00:00+00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T20:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}");

	/* A time of no zone is the reader's, Tokyo here, and is told on UTC. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270105T100000\"},\"end\":{\"t\":\"20270105T110000\"}},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"gone\":[\"20270119T100000\"]}",
		TEST_HEAD "\"start\":{\"dateTime\":\"2027-01-05T01:00:00+00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T02:00:00+00:00\",\"timeZone\":\"UTC\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE:20270119T010000Z\"]}");

	/* No rule, or an empty list of rules, writes no recurrence. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270301\"},\"end\":{\"t\":\"20270302\"}},\"rules\":[]}",
		TEST_HEAD "\"start\":{\"date\":\"2027-03-01\"},\"end\":{\"date\":\"2027-03-02\"}}");

	/* Two added and two removed days, in time order, the removed ones first. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\"}},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"dates\":[\"20270114T100000\",\"20270107T100000\"],\"gone\":[\"20270202T100000\",\"20270119T100000\"]}",
		TEST_HEAD "\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000,20270202T100000\",\"RDATE;TZID=Asia/Tokyo:20270107T100000,20270114T100000\"]}");

	/* The removed days of a series of days are days. */
	test_create(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270105\"},\"end\":{\"t\":\"20270106\"}},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"],\"gone\":[\"20270202\",\"20270119\"]}",
		TEST_HEAD "\"start\":{\"date\":\"2027-01-05\"},\"end\":{\"date\":\"2027-01-06\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;VALUE=DATE:20270119,20270202\"]}");

	/* A zone nobody knows is refused; removed days with no rule are no change. */
	test_create_refused(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Mars/Olympus\",\"u\":1799110800},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Mars/Olympus\",\"u\":1799114400}}}",
		ENOTSUP, "refused");
	test_create_refused(__LINE__,
		"{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270301\"},\"end\":{\"t\":\"20270302\"}},\"gone\":[\"20270301\"]}",
		EINVAL, NULL);
}

/* A creation of one day with the given reminders, and what it sends for them. */
#define TEST_ALARM_EVENT(alarms) "{" TEST_TEXTS "\"when\":{\"start\":{\"t\":\"20270301\"},\"end\":{\"t\":\"20270302\"}},\"alarms\":" alarms "}"
#define TEST_ALARM_BODY(reminders) TEST_HEAD "\"start\":{\"date\":\"2027-03-01\"},\"end\":{\"date\":\"2027-03-02\"},\"reminders\":" reminders "}"

/* The reminders of a new event. */
static void
test_create_alarms(void)
{
	test_create(__LINE__, TEST_ALARM_EVENT("[]"), TEST_ALARM_BODY("{\"useDefault\":false,\"overrides\":[]}"));
	test_create(__LINE__, TEST_ALARM_EVENT("[10]"), TEST_ALARM_BODY("{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":10}]}"));
	test_create(__LINE__, TEST_ALARM_EVENT("[60,0,1440]"),
		TEST_ALARM_BODY("{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":0},{\"method\":\"popup\",\"minutes\":60},{\"method\":\"popup\",\"minutes\":1440}]}"));
	test_create(__LINE__, TEST_ALARM_EVENT("\"default\""), TEST_ALARM_BODY("{\"useDefault\":true,\"overrides\":[]}"));
	test_create(__LINE__, TEST_ALARM_EVENT("[40320]"), TEST_ALARM_BODY("{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":40320}]}"));
	test_create_refused(__LINE__, TEST_ALARM_EVENT("[-5]"), ENOTSUP, "refused");
	test_create_refused(__LINE__, TEST_ALARM_EVENT("[40321]"), ENOTSUP, "refused");
	test_create_refused(__LINE__, TEST_ALARM_EVENT("[1,2,3,4,5,6]"), ENOTSUP, "refused");
}

/* The id of a new event, of a uuid of either case. */
static void
test_ids(void)
{
	char id[35];
	int error;

	error = gc_event_id("0F1E2D3C-4B5A-6978-8796-A5B4C3D2E1F0", id);
	CHECK(error == 0 && strcmp(id, "kl0f1e2d3c4b5a69788796a5b4c3d2e1f0") == 0);
	error = gc_event_id("0f1e2d3c4b5a69788796a5b4c3d2e1f0", id);
	CHECK(error == EINVAL);
	error = gc_event_id("0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1fz", id);
	CHECK(error == EINVAL);
	error = gc_event_id("0f1e2d3c04b5a-6978-8796-a5b4c3d2e1f0", id);
	CHECK(error == EINVAL);
}

/* The three answers, and what is no answer. */
static void
test_answers(void)
{
	static const char *const words[] = { "accepted", "tentative", "declined" };
	struct mj_value *body;
	char want[160];
	unsigned at;
	int error;

	for (at = 0U; at < 3U; at++) {
		body = NULL;
		error = gc_answer_body("me@example.com", CE_ANSWER_YES + at, &body);
		CHECK(error == 0);
		snprintf(want, sizeof(want), "{\"attendeesOmitted\":true,\"attendees\":[{\"email\":\"me@example.com\",\"responseStatus\":\"%s\"}]}", words[at]);
		test_same(__LINE__, body, want);
		mj_free(body);
	}
	error = gc_answer_body("me@example.com", CE_ANSWER_HOST, &body);
	CHECK(error == EINVAL && body == NULL);
	error = gc_answer_body("", CE_ANSWER_YES, &body);
	CHECK(error == EINVAL && body == NULL);
}

/* Checks the original start of one turn's name. */
static void
test_original(
	const char *name,
	const char *zone,
	int all_day,
	const char *want)
{
	struct ce_when series;
	char text[32];
	int error;

	memset(&series, 0, sizeof(series));
	series.all_day = all_day;
	if (zone != NULL) {
		snprintf(series.zone_name, sizeof(series.zone_name), "%s", zone);
		series.zone = ce_zone_named(zone);
	}
	error = gc_original_text(name, &series, text, sizeof(text));
	if (want == NULL) {
		CHECK(error == EINVAL);
		return;
	}
	CHECK(error == 0);
	CHECK(strcmp(text, want) == 0);
}

/* The texts that name turns to the service. */
static void
test_originals(void)
{
	struct ce_when series;
	char text[20];
	int error;

	test_original("20270119T100000", "Asia/Tokyo", 0, "2027-01-19T01:00:00Z");
	test_original("20270313T100000", "America/New_York", 0, "2027-03-13T15:00:00Z");
	test_original("20270315T100000", "America/New_York", 0, "2027-03-15T14:00:00Z");
	test_original("20270119", NULL, 1, "2027-01-19");
	test_original("20270119", "Asia/Tokyo", 0, NULL);
	test_original("20270119T100000", "Asia/Tokyo", 1, NULL);
	test_original("soon", "Asia/Tokyo", 0, NULL);

	/* A room one byte short is refused. */
	memset(&series, 0, sizeof(series));
	series.zone = ce_zone_named("Asia/Tokyo");
	error = gc_original_text("20270119T100000", &series, text, sizeof(text));
	CHECK(error == EINVAL);
}
