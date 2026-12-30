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

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/calendarsync/google-json.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The uuid of the creation of the example, and the id it makes. */
#define TEST_UUID "0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0"

/* The most items of one series a case builds. */
#define TEST_ITEMS 4

/* The room of the list of the turns of a series. */
#define TEST_LIST_ROOM 4096U

/* One series as the service has it: its items and what the first one said. */
struct test_series {
	struct ce_item *items[TEST_ITEMS];
	struct mj_value *raw;
	size_t count;
};

/* The turns of a series, one line each. */
struct test_list {
	char text[TEST_LIST_ROOM];
	size_t used;
};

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
static void test_load(struct test_series *series, const char *first, const char *gone);
static void test_unload(struct test_series *series);
static struct ce_item *test_read_item(struct mj_value *json);
static int test_edit(struct test_series *series, const char *set, const char *cut, struct mj_value **body, int *quiet, const char **word);
static void test_change(int line, struct test_series *series, const char *set, const char *cut, const char *want, int quiet_wanted);
static void test_change_refused(int line, struct test_series *series, const char *set, const char *cut, int error_wanted, const char *word_wanted);
static int test_note_turn(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_list_group(const struct ce_group *group, struct test_list *list);
static int test_is_time(const char *key);
static void test_same_turns(int line, struct test_series *series, const char *set, const char *absent, const char *present);
static void test_fields(void);
static void test_email_alarms(void);
static void test_series_moves(void);
static void test_rule_changes(void);
static void test_notes_html(const char *notes, const char *want);
static void test_descriptions(void);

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
	test_fields();
	test_email_alarms();
	test_series_moves();
	test_rule_changes();
	test_descriptions();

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

/* A meeting that happens once, with a reminder by e-mail beside a popup. */
static const char test_once_json[] =
	"{\"id\":\"one\",\"summary\":\"Plan\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":15},{\"method\":\"email\",\"minutes\":60}]}}";

/* A weekly series with one day left out and one added, and a removed turn the table holds. */
static const char test_weekly_json[] =
	"{\"id\":\"ser\",\"summary\":\"Sync\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\",\"RDATE;TZID=Asia/Tokyo:20270107T100000\"]}";

static const char test_removed_json[] =
	"{\"id\":\"ser_20270202T010000Z\",\"status\":\"cancelled\",\"recurringEventId\":\"ser\","
	"\"originalStartTime\":{\"dateTime\":\"2027-02-02T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}";

/* A changed turn of that series. */
static const char test_turn_json[] =
	"{\"id\":\"ser_20270112T010000Z\",\"summary\":\"Moved\",\"recurringEventId\":\"ser\","
	"\"originalStartTime\":{\"dateTime\":\"2027-01-12T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"start\":{\"dateTime\":\"2027-01-12T15:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},\"end\":{\"dateTime\":\"2027-01-12T16:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}";

/* The new times of the series and of one event. */
#define TEST_WHEN(start, end, zone) "\"when\":{\"start\":{\"t\":\"" start "\",\"z\":\"" zone "\"},\"end\":{\"t\":\"" end "\",\"z\":\"" zone "\"}}"
#define TEST_WHEN_DAY(start, end) "\"when\":{\"start\":{\"t\":\"" start "\"},\"end\":{\"t\":\"" end "\"}}"

/* The times of a body of a change, with the other form named as null. */
#define TEST_SIDE(text, zone) "{\"dateTime\":\"" text "\",\"timeZone\":\"" zone "\",\"date\":null}"
#define TEST_SIDE_DAY(text) "{\"date\":\"" text "\",\"dateTime\":null,\"timeZone\":null}"

/* Reads one element as an item of the table. */
static struct ce_item *
test_read_item(
	struct mj_value *json)
{
	struct gc_where where;
	struct ce_item *item;
	int error;

	where.stream = "0123456789abcdef";
	where.zone = "Asia/Tokyo";
	where.series_start = NULL;
	item = NULL;
	error = gc_event_read(json, &where, &item);
	CHECK(error == 0);

	/* Succeeded: the item, or NULL. */
	return item;
}

/* Reads a series: the event or master, and a removed turn when there is one. */
static void
test_load(
	struct test_series *series,
	const char *first,
	const char *gone)
{
	struct mj_value *json;

	memset(series, 0, sizeof(*series));
	series->raw = test_json(first);
	series->items[series->count++] = test_read_item(series->raw);
	if (gone == NULL)
		return;
	json = test_json(gone);
	series->items[series->count++] = test_read_item(json);
	mj_free(json);
}

/* Releases a series. */
static void
test_unload(
	struct test_series *series)
{
	size_t at;

	for (at = 0U; at < series->count; at++)
		ce_item_free(series->items[at]);
	mj_free(series->raw);
}

/* Makes the body of one change of a series. */
static int
test_edit(
	struct test_series *series,
	const char *set,
	const char *cut,
	struct mj_value **body,
	int *quiet,
	const char **word)
{
	struct gc_edit edit;
	struct mj_value *values;
	int error;

	values = test_json(set);
	edit.items = (const struct ce_item *const *)series->items;
	edit.count = series->count;
	edit.raw = series->raw;
	edit.set = values;
	edit.cut = cut;
	error = gc_edit_body(&edit, body, quiet, word);
	mj_free(values);

	/* Succeeded: what the maker said. */
	return error;
}

/* Checks the body of one change. */
static void
test_change(
	int line,
	struct test_series *series,
	const char *set,
	const char *cut,
	const char *want,
	int quiet_wanted)
{
	struct mj_value *body;
	const char *word;
	int quiet;
	int error;

	body = NULL;
	word = NULL;
	quiet = -1;
	error = test_edit(series, set, cut, &body, &quiet, &word);
	test_check(error == 0, line, "the change is made");
	test_same(line, body, want);
	test_check(quiet == quiet_wanted, line, "whether it is quiet");
	mj_free(body);
}

/* Checks that a change is not made, and why. */
static void
test_change_refused(
	int line,
	struct test_series *series,
	const char *set,
	const char *cut,
	int error_wanted,
	const char *word_wanted)
{
	struct mj_value *body;
	const char *word;
	int quiet;
	int error;

	body = NULL;
	word = NULL;
	quiet = 0;
	error = test_edit(series, set, cut, &body, &quiet, &word);
	test_check(error == error_wanted, line, "the change is refused");
	test_check(body == NULL, line, "no body is made");
	if (word_wanted == NULL) {
		test_check(word == NULL, line, "no word");
	} else {
		test_check(word != NULL && strcmp(word, word_wanted) == 0, line, "the word");
	}
	mj_free(body);
}

/* Each field on its own gives that field only; reminders alone are quiet. */
static void
test_fields(void)
{
	struct test_series series;

	test_load(&series, test_once_json, NULL);
	test_change(__LINE__, &series, "{\"title\":\"B\"}", NULL, "{\"summary\":\"B\"}", 0);
	test_change(__LINE__, &series, "{\"place\":\"Room 2\"}", NULL, "{\"location\":\"Room 2\"}", 0);
	test_change(__LINE__, &series, "{\"notes\":\"x\"}", NULL, "{\"description\":\"x\"}", 0);
	test_change(__LINE__, &series, "{" TEST_WHEN("20270106T120000", "20270106T130000", "Asia/Tokyo") "}", NULL,
		"{\"start\":" TEST_SIDE("2027-01-06T12:00:00+09:00", "Asia/Tokyo") ",\"end\":" TEST_SIDE("2027-01-06T13:00:00+09:00", "Asia/Tokyo") "}", 0);
	test_change(__LINE__, &series, "{" TEST_WHEN_DAY("20270106", "20270107") "}", NULL,
		"{\"start\":" TEST_SIDE_DAY("2027-01-06") ",\"end\":" TEST_SIDE_DAY("2027-01-07") "}", 0);
	test_change(__LINE__, &series, "{\"rules\":[\"RRULE:FREQ=DAILY;COUNT=3\"]}", NULL,
		"{\"recurrence\":[\"RRULE:FREQ=DAILY;COUNT=3\"]}", 0);
	test_change(__LINE__, &series, "{\"alarms\":[5]}", NULL,
		"{\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":5},{\"method\":\"email\",\"minutes\":60}]}}", 1);
	test_change(__LINE__, &series, "{\"title\":\"B\",\"alarms\":[]}", NULL,
		"{\"summary\":\"B\",\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"email\",\"minutes\":60}]}}", 0);
	test_unload(&series);
}

/* The service's e-mail reminders are kept, and count against the five. */
static void
test_email_alarms(void)
{
	struct test_series series;

	test_load(&series, test_once_json, NULL);
	test_change(__LINE__, &series, "{\"alarms\":[4,3,2,1]}", NULL,
		"{\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":1},{\"method\":\"popup\",\"minutes\":2},"
		"{\"method\":\"popup\",\"minutes\":3},{\"method\":\"popup\",\"minutes\":4},{\"method\":\"email\",\"minutes\":60}]}}", 1);
	test_change_refused(__LINE__, &series, "{\"alarms\":[5,4,3,2,1]}", NULL, ENOTSUP, "refused");
	test_change_refused(__LINE__, &series, "{\"alarms\":[-1]}", NULL, ENOTSUP, "refused");
	test_change(__LINE__, &series, "{\"alarms\":\"default\"}", NULL, "{\"reminders\":{\"useDefault\":true,\"overrides\":[]}}", 1);
	test_unload(&series);
}

/* Notes one turn of a list: its name, the moment and the clock it shows. */
static int
test_note_turn(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_list *list;
	int length;

	list = context;
	length = snprintf(list->text + list->used, sizeof(list->text) - list->used, "%s %lld %lld %02d:%02d %s\n",
		turn->name, (long long)turn->instant, (long long)end, event->start.clock.hour, event->start.clock.minute, event->start.zone_name);
	if (length > 0 && (size_t)length < sizeof(list->text) - list->used)
		list->used += (size_t)length;
	return 0;
}

/* Lists the turns of a series in the first quarter of 2027. */
static void
test_list_group(
	const struct ce_group *group,
	struct test_list *list)
{
	unsigned partly;

	memset(list, 0, sizeof(*list));
	partly = 0U;
	ce_group_each(group, 1798761600LL, 1806537600LL, ce_zone_utc(), test_note_turn, list, &partly);
}

/* Tells whether a member of an event says when it is. */
static int
test_is_time(
	const char *key)
{
	int start;
	int end;
	int recurrence;

	start = strcmp(key, "start");
	end = strcmp(key, "end");
	recurrence = strcmp(key, "recurrence");
	return start == 0 || end == 0 || recurrence == 0;
}

/*
 * The series read back from the body shows the same turns as the change laid
 * over the series on the screen.
 */
static void
test_same_turns(
	int line,
	struct test_series *series,
	const char *set,
	const char *absent,
	const char *present)
{
	static struct test_list shown_list;
	static struct test_list told_list;
	struct ol_change change;
	const struct ol_change *changes[1];
	struct ce_group *base;
	struct ce_group *shown;
	struct ce_group *told;
	struct ce_item *item;
	const struct ce_item *given;
	struct mj_value *patch;
	struct mj_value *body;
	struct mj_value *event;
	struct mj_value *member;
	struct mj_value *copy;
	const char *word;
	char *text;
	char *patch_text;
	size_t length;
	unsigned marks;
	int quiet;
	int moved;
	int differ;
	int error;

	/* What the screen shows: the change laid over the series. */
	base = NULL;
	error = ce_items_group((const struct ce_item *const *)series->items, series->count, &base);
	test_check(error == 0, line, "the series is put together");
	length = strlen(set) + 32U;
	patch_text = malloc(length);
	snprintf(patch_text, length, "{\"v\":1,\"set\":%s,\"tell\":0}", set);
	patch = test_json(patch_text);
	free(patch_text);
	memset(&change, 0, sizeof(change));
	change.op = CE_OP_CHANGE;
	change.patch = patch;
	changes[0] = &change;
	shown = NULL;
	marks = 0U;
	error = ce_overlay(base, changes, 1U, &shown, &marks);
	test_check(error == 0 && shown != NULL, line, "the change is laid over");

	/* What the service will hold: the event with the body's members. */
	body = NULL;
	word = NULL;
	error = test_edit(series, set, NULL, &body, &quiet, &word);
	test_check(error == 0, line, "the change is made");
	event = mj_new(MJ_OBJECT);
	for (member = series->raw->child; member != NULL; member = member->next) {
		moved = test_is_time(member->key);
		if (moved != 0)
			continue;
		text = NULL;
		ol_json_write(member, &text, &length);
		copy = test_json(text);
		free(text);
		mj_attach(event, member->key, copy);
	}
	for (member = body->child; member != NULL; member = member->next) {
		text = NULL;
		ol_json_write(member, &text, &length);
		copy = test_json(text);
		free(text);
		mj_attach(event, member->key, copy);
	}
	item = test_read_item(event);
	given = item;
	told = NULL;
	error = ce_items_group(&given, 1U, &told);
	test_check(error == 0, line, "the told series is put together");

	/* The two lists of turns are the same. */
	test_list_group(shown, &shown_list);
	test_list_group(told, &told_list);
	test_check(shown_list.used != 0U, line, "there are turns");
	differ = strcmp(shown_list.text, told_list.text);
	if (differ != 0) {
		printf("shown:\n%stold:\n%s", shown_list.text, told_list.text);
		test_check(0, line, "the turns are the same");
	}
	test_check(absent == NULL || strstr(told_list.text, absent) == NULL, line, "the removed turn stays removed");
	test_check(present == NULL || strstr(told_list.text, present) != NULL, line, "the added turn is there");

	ce_item_free(item);
	ce_group_free(told);
	ce_group_free(shown);
	ce_group_free(base);
	mj_free(event);
	mj_free(body);
	mj_free(patch);
}

/* The series moved in time, to another day, to another zone and to days. */
static void
test_series_moves(void)
{
	struct test_series series;
	const char *set;

	test_load(&series, test_weekly_json, test_removed_json);

	/* An hour and a half later. */
	set = "{" TEST_WHEN("20270105T113000", "20270105T123000", "Asia/Tokyo") "}";
	test_change(__LINE__, &series, set, NULL,
		"{\"start\":" TEST_SIDE("2027-01-05T11:30:00+09:00", "Asia/Tokyo") ",\"end\":" TEST_SIDE("2027-01-05T12:30:00+09:00", "Asia/Tokyo") ","
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T113000,20270202T113000\",\"RDATE;TZID=Asia/Tokyo:20270107T113000\"]}", 0);
	test_same_turns(__LINE__, &series, set, "20270119T113000", "20270107T113000");

	/* From Tuesday to Wednesday. */
	set = "{" TEST_WHEN("20270106T100000", "20270106T110000", "Asia/Tokyo") ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=WE\"]}";
	test_change(__LINE__, &series, set, NULL,
		"{\"start\":" TEST_SIDE("2027-01-06T10:00:00+09:00", "Asia/Tokyo") ",\"end\":" TEST_SIDE("2027-01-06T11:00:00+09:00", "Asia/Tokyo") ","
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=WE\",\"EXDATE;TZID=Asia/Tokyo:20270120T100000,20270203T100000\",\"RDATE;TZID=Asia/Tokyo:20270108T100000\"]}", 0);
	test_same_turns(__LINE__, &series, set, "20270120T100000", "20270108T100000");

	/* From Tokyo to New York, on the same clock. */
	set = "{" TEST_WHEN("20270105T100000", "20270105T110000", "America/New_York") "}";
	test_change(__LINE__, &series, set, NULL,
		"{\"start\":" TEST_SIDE("2027-01-05T10:00:00-05:00", "America/New_York") ",\"end\":" TEST_SIDE("2027-01-05T11:00:00-05:00", "America/New_York") ","
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=America/New_York:20270119T100000,20270202T100000\",\"RDATE;TZID=America/New_York:20270107T100000\"]}", 0);
	test_same_turns(__LINE__, &series, set, "20270119T100000", "20270107T100000");

	/* To whole days. */
	set = "{" TEST_WHEN_DAY("20270105", "20270106") "}";
	test_change(__LINE__, &series, set, NULL,
		"{\"start\":" TEST_SIDE_DAY("2027-01-05") ",\"end\":" TEST_SIDE_DAY("2027-01-06") ","
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;VALUE=DATE:20270119,20270202\",\"RDATE;VALUE=DATE:20270107\"]}", 0);
	test_same_turns(__LINE__, &series, set, "20270119 ", "20270107 ");

	/* A time in a zone nobody knows is refused; a title only needs no series. */
	test_change_refused(__LINE__, &series,
		"{\"when\":{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Mars/Olympus\",\"u\":1799110800},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Mars/Olympus\",\"u\":1799114400}}}",
		NULL, ENOTSUP, "refused");
	test_change(__LINE__, &series, "{\"title\":\"B\"}", NULL, "{\"summary\":\"B\"}", 0);
	test_unload(&series);
}

/* Rules given, replaced and taken away, a cut, what cannot be changed, and one turn. */
static void
test_rule_changes(void)
{
	static const char longer_json[] =
		"{\"id\":\"ser\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\","
		"\"RDATE;TZID=Asia/Tokyo:20270107T100000,20270128T100000\"]}";
	static const char partly_json[] =
		"{\"id\":\"ser\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXRULE:FREQ=DAILY\"]}";
	static const char unknown_json[] =
		"{\"id\":\"ser\",\"start\":{\"dateTime\":\"2027-01-05T01:00:00Z\",\"timeZone\":\"Mars/Olympus\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T02:00:00Z\",\"timeZone\":\"Mars/Olympus\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"]}";
	struct test_series series;
	const char *when;

	/* Another rule keeps the days it has and drops the removed turn it has not. */
	test_load(&series, test_weekly_json, test_removed_json);
	test_change(__LINE__, &series, "{\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=3;BYDAY=TU\"]}", NULL,
		"{\"recurrence\":[\"RRULE:FREQ=WEEKLY;COUNT=3;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\",\"RDATE;TZID=Asia/Tokyo:20270107T100000\"]}", 0);

	/* The rule taken away. */
	test_change(__LINE__, &series, "{\"rules\":[]}", NULL, "{\"recurrence\":null}", 0);
	test_unload(&series);

	/* Cut at a turn: what comes before stays, what comes after goes. */
	test_load(&series, longer_json, test_removed_json);
	test_change(__LINE__, &series, "{\"rules\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270119T010000Z;BYDAY=TU\"]}", "20270126T100000",
		"{\"recurrence\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270119T010000Z;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\",\"RDATE;TZID=Asia/Tokyo:20270107T100000\"]}", 0);

	/* A day as the end of a series of times is its last second, told on UTC. */
	test_change(__LINE__, &series, "{\"rules\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270119;BYDAY=TU\"]}", "20270126T100000",
		"{\"recurrence\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270119T145959Z;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\",\"RDATE;TZID=Asia/Tokyo:20270107T100000\"]}", 0);

	/* A cut at the first turn leaves nothing, which is a removal. */
	test_change_refused(__LINE__, &series, "{\"rules\":[]}", "20270105T100000", ENOTSUP, "rule");
	test_unload(&series);

	/* A series told in part cannot be moved, but can be renamed. */
	when = "{" TEST_WHEN("20270105T113000", "20270105T123000", "Asia/Tokyo") "}";
	test_load(&series, partly_json, NULL);
	test_change_refused(__LINE__, &series, when, NULL, ENOTSUP, "rule");
	test_change(__LINE__, &series, "{\"title\":\"B\"}", NULL, "{\"summary\":\"B\"}", 0);
	test_unload(&series);

	/* A series in a zone nobody knows cannot be walked. */
	test_load(&series, unknown_json, NULL);
	test_change_refused(__LINE__, &series, when, NULL, ENOTSUP, "rule");
	test_unload(&series);

	/* One turn takes new times and no rules. */
	test_load(&series, test_turn_json, NULL);
	test_change(__LINE__, &series, when, NULL,
		"{\"start\":" TEST_SIDE("2027-01-05T11:30:00+09:00", "Asia/Tokyo") ",\"end\":" TEST_SIDE("2027-01-05T12:30:00+09:00", "Asia/Tokyo") "}", 0);
	test_change(__LINE__, &series, "{\"alarms\":[1]}", NULL, "{\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":1}]}}", 1);
	test_change_refused(__LINE__, &series, "{\"rules\":[]}", NULL, EINVAL, NULL);
	test_change_refused(__LINE__, &series, "{}", "20270112T100000", EINVAL, NULL);
	test_unload(&series);
}

/* Checks the description notes are sent as, and that it reads back as the same words. */
static void
test_notes_html(
	const char *notes,
	const char *want)
{
	struct test_series series;
	struct mj_value *values;
	struct mj_value *body;
	struct mj_value *event;
	struct gc_edit edit;
	struct ce_item *item;
	const char *description;
	const char *word;
	int quiet;
	int error;

	/* The change of the notes, made. */
	test_load(&series, test_once_json, NULL);
	values = mj_new(MJ_OBJECT);
	ol_json_set_text(values, "notes", notes);
	edit.items = (const struct ce_item *const *)series.items;
	edit.count = series.count;
	edit.raw = series.raw;
	edit.set = values;
	edit.cut = NULL;
	body = NULL;
	word = NULL;
	error = gc_edit_body(&edit, &body, &quiet, &word);
	CHECK(error == 0);
	description = ol_json_text(body, "description");
	CHECK(description != NULL && strcmp(description, want) == 0);

	/* The service's event with that description, read again. */
	event = test_json(test_once_json);
	ol_json_set_text(event, "description", description);
	item = test_read_item(event);
	CHECK(item != NULL && item->event->notes != NULL && strcmp(item->event->notes, notes) == 0);
	CHECK(item != NULL && (item->event->marks & CE_NOTES_RICH) == 0U);

	ce_item_free(item);
	mj_free(event);
	mj_free(body);
	mj_free(values);
	test_unload(&series);
}

/* Plain text as it is; what looks like HTML is written as HTML. */
static void
test_descriptions(void)
{
	test_notes_html("a < b", "a < b");
	test_notes_html("a & b\nc > d", "a & b\nc > d");
	test_notes_html("x <b> y", "<span>x &lt;b&gt; y</span>");
	test_notes_html("1 < 2 & 3 > 0\nsecond <line>", "<span>1 &lt; 2 &amp; 3 &gt; 0<br>second &lt;line&gt;</span>");
}
