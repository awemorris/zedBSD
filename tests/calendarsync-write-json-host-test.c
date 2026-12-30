/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the bodies calendarsync sends to Microsoft Graph
 * (calendarsync/graph-json.c).
 *
 * The changes are made with ce_change_create, as Calendar makes them.  The
 * expected bodies are written by hand from the service's forms; the last case
 * reads the bodies back as the service's events and compares each field.
 */

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/calendarsync/graph-json.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

#define TOKYO		"Tokyo Standard Time"

/* The values of one new event. */
struct spec {
	const char *title;
	const char *place;
	const char *notes;
	const char *start;		/* "20270105T100000", or "20270105" for a day */
	const char *end;
	const char *zone;		/* NULL: no zone */
	const char *rule;		/* without "RRULE:"; NULL: once */
	int alarms[4];
	int alarm_count;		/* -1: the calendar's own */
	int64_t instant;		/* for a zone nobody knows; 0: none */
};

/* What a body came out as. */
struct made {
	struct mj_value *body;
	char *written;		/* as it is sent */
	char *text;		/* the same without the spaces between its parts */
	const char *word;
	int error;
	char uuid[37];
};

static int failures;

static void do_check(int cond, int line, const char *text);
static void spec_init(struct spec *spec);
static void when_make(const struct spec *spec, const char *text, struct ce_when *when);
static void event_make(const struct spec *spec, struct ce_event *event);
static char *squeeze(const char *text);
static void made_make(const struct spec *spec, struct made *made);
static void made_free(struct made *made);
static void expect_text(const struct made *made, const char *part, int line);
static void expect_absent(const struct made *made, const char *part, int line);
static void expect_refused(const struct spec *spec, const char *word, int line);
static void test_example(void);
static void test_times(void);
static void test_alarms(void);
static void test_rules(void);
static void test_refusals(void);
static void test_round_trip(void);
static void round_trip(const struct spec *spec, int line);

int
main(void)
{
	/* The system's zone, for days and the reader's own clock. */
	(void)setenv("TZ", "Europe/Paris", 1);

	test_example();
	test_times();
	test_alarms();
	test_rules();
	test_refusals();
	test_round_trip();

	if (failures != 0) {
		printf("calendarsync-write-json: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-write-json: PASS\n");
	return 0;
}

static void
do_check(
	int cond,
	int line,
	const char *text)
{
	if (cond == 0) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

static void
spec_init(
	struct spec *spec)
{
	memset(spec, 0, sizeof(*spec));
	spec->title = "Standup";
	spec->start = "20270105T100000";
	spec->end = "20270105T110000";
	spec->zone = "Asia/Tokyo";
}

static void
when_make(
	const struct spec *spec,
	const char *text,
	struct ce_when *when)
{
	int all_day;

	memset(when, 0, sizeof(*when));
	CHECK(ce_name_read(text, &when->clock, &all_day) == 0);
	when->all_day = all_day;
	when->instant = CE_NO_INSTANT;
	if (all_day || spec->zone == NULL)
		return;
	(void)snprintf(when->zone_name, sizeof(when->zone_name), "%s", spec->zone);
	when->zone = ce_zone_named(spec->zone);
	if (when->zone != NULL)
		when->instant = ce_zone_instant(when->zone, &when->clock, NULL);
	else if (spec->instant != 0)
		when->instant = spec->instant;
}

static void
event_make(
	const struct spec *spec,
	struct ce_event *event)
{
	int at;

	memset(event, 0, sizeof(*event));
	event->title = (char *)spec->title;
	event->place = (char *)spec->place;
	event->notes = (char *)spec->notes;
	when_make(spec, spec->start, &event->start);
	when_make(spec, spec->end, &event->end);
	if (spec->alarm_count < 0) {
		event->marks |= CE_ALARM_DEFAULT;
		return;
	}
	for (at = 0; at < spec->alarm_count; at++)
		event->alarms[at] = spec->alarms[at];
	event->alarm_count = (unsigned)spec->alarm_count;
}

/* Makes the change that creates the event, and the body of that change. */
static void
made_make(
	const struct spec *spec,
	struct made *made)
{
	struct ce_event event;
	struct ce_changes changes;
	struct mj_value *value;
	char stream[CE_STREAM_ROOM];
	size_t length;

	memset(made, 0, sizeof(*made));
	event_make(spec, &event);
	CHECK(ce_stream_of("C1", stream) == 0);
	CHECK(ce_change_create(stream, &event, spec->rule, NULL, &changes) == 0);
	CHECK(changes.count == 1U);
	if (changes.count != 1U)
		return;
	(void)snprintf(made->uuid, sizeof(made->uuid), "%s", changes.change[0].uuid);
	value = ol_json_object(changes.change[0].patch, "event");
	CHECK(value != NULL);
	made->error = cg_create_body(value, made->uuid, &made->body, &made->word);
	if (made->error == 0) {
		CHECK(ol_json_write(made->body, &made->written, &length) == 0);
		made->text = squeeze(made->written);
	}
	ce_changes_clear(&changes);
}

/* The text without the white space outside its strings. */
static char *
squeeze(
	const char *text)
{
	char *out;
	size_t used;
	int string;

	out = malloc(strlen(text) + 1U);
	used = 0U;
	string = 0;
	for (; *text != '\0'; text++) {
		if (string && *text == '\\' && text[1] != '\0') {
			out[used++] = *text++;
			out[used++] = *text;
			continue;
		}
		if (*text == '"')
			string = !string;
		if (!string && (*text == ' ' || *text == '\n' || *text == '\t' || *text == '\r'))
			continue;
		out[used++] = *text;
	}
	out[used] = '\0';
	return out;
}

static void
made_free(
	struct made *made)
{
	mj_free(made->body);
	free(made->written);
	free(made->text);
	memset(made, 0, sizeof(*made));
}

static void
expect_text(
	const struct made *made,
	const char *part,
	int line)
{
	if (made->text == NULL || strstr(made->text, part) == NULL) {
		do_check(0, line, "the body does not hold the part");
		printf("  want %s\n  got  %s\n", part, made->text != NULL ? made->text : "(none)");
	}
}

static void
expect_absent(
	const struct made *made,
	const char *part,
	int line)
{
	if (made->text == NULL || strstr(made->text, part) != NULL) {
		do_check(0, line, "the body holds a part it should not");
		printf("  not %s\n  got %s\n", part, made->text != NULL ? made->text : "(none)");
	}
}

static void
expect_refused(
	const struct spec *spec,
	const char *word,
	int line)
{
	struct made made;

	made_make(spec, &made);
	do_check(made.error == ENOTSUP && made.body == NULL && made.word != NULL && strcmp(made.word, word) == 0,
		 line, "the event is not refused with the word");
	made_free(&made);
}

/* The example: Tokyo, weekly, ten minutes before. */
static void
test_example(void)
{
	static const char expected[] =
		"{\"subject\":\"Standup\",\"body\":{\"contentType\":\"text\",\"content\":\"\"},"
		"\"location\":{\"displayName\":\"\"},"
		"\"start\":{\"dateTime\":\"2027-01-05T10:00:00\",\"timeZone\":\"Tokyo Standard Time\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00\",\"timeZone\":\"Tokyo Standard Time\"},"
		"\"isAllDay\":false,\"isReminderOn\":true,\"reminderMinutesBeforeStart\":10,"
		"\"recurrence\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],"
		"\"firstDayOfWeek\":\"monday\"},\"range\":{\"type\":\"noEnd\",\"startDate\":\"2027-01-05\","
		"\"recurrenceTimeZone\":\"Tokyo Standard Time\"}},\"transactionId\":\"%s\"}";
	struct spec spec;
	struct made made;
	struct mj_value *parsed;
	char want[1024];
	char *written;
	size_t length;

	spec_init(&spec);
	spec.rule = "FREQ=WEEKLY";
	spec.alarms[0] = 10;
	spec.alarm_count = 1;
	made_make(&spec, &made);
	CHECK(made.error == 0);
	(void)snprintf(want, sizeof(want), expected, made.uuid);
	CHECK(made.text != NULL && strcmp(made.text, want) == 0);
	if (made.text != NULL && strcmp(made.text, want) != 0)
		printf("  want %s\n  got  %s\n", want, made.text);

	/* Byte for byte what the example is written as. */
	parsed = NULL;
	written = NULL;
	CHECK(ol_json_parse(want, strlen(want), &parsed) == 0);
	CHECK(ol_json_write(parsed, &written, &length) == 0);
	CHECK(written != NULL && made.written != NULL && strcmp(made.written, written) == 0);
	free(written);
	mj_free(parsed);
	made_free(&made);
}

/* Days, zones and moments. */
static void
test_times(void)
{
	struct spec spec;
	struct made made;

	/* One day: from midnight to the next midnight, in the system's zone. */
	spec_init(&spec);
	spec.start = "20270105";
	spec.end = "20270106";
	spec.zone = NULL;
	made_make(&spec, &made);
	CHECK(made.error == 0);
	expect_text(&made, "\"start\":{\"dateTime\":\"2027-01-05T00:00:00\",\"timeZone\":\"Romance Standard Time\"},"
			   "\"end\":{\"dateTime\":\"2027-01-06T00:00:00\",\"timeZone\":\"Romance Standard Time\"},"
			   "\"isAllDay\":true", __LINE__);
	expect_absent(&made, "recurrence", __LINE__);
	made_free(&made);

	/* Two days. */
	spec.end = "20270107";
	made_make(&spec, &made);
	expect_text(&made, "\"end\":{\"dateTime\":\"2027-01-07T00:00:00\"", __LINE__);
	made_free(&made);

	/* A zone with daylight saving keeps its clock. */
	spec_init(&spec);
	spec.start = "20270705T100000";
	spec.end = "20270705T110000";
	spec.zone = "America/New_York";
	made_make(&spec, &made);
	expect_text(&made, "\"start\":{\"dateTime\":\"2027-07-05T10:00:00\",\"timeZone\":\"Eastern Standard Time\"}", __LINE__);
	made_free(&made);

	/* A moment on UTC. */
	spec.zone = "UTC";
	made_make(&spec, &made);
	expect_text(&made, "\"start\":{\"dateTime\":\"2027-07-05T10:00:00\",\"timeZone\":\"UTC\"}", __LINE__);
	made_free(&made);

	/* A zone with no name here: its moment, 2027-01-05T01:00:00Z, on UTC. */
	spec_init(&spec);
	spec.zone = "Antarctica/Troll";
	spec.instant = 1799110800LL;
	made_make(&spec, &made);
	CHECK(made.error == 0);
	expect_text(&made, "\"start\":{\"dateTime\":\"2027-01-05T01:00:00\",\"timeZone\":\"UTC\"}", __LINE__);
	made_free(&made);

	/* Without the moment there is nothing to say. */
	spec.instant = 0;
	expect_refused(&spec, "refused", __LINE__);

	/* The reader's own clock is the system's zone's. */
	spec_init(&spec);
	spec.zone = NULL;
	spec.rule = "FREQ=DAILY";
	made_make(&spec, &made);
	expect_text(&made, "\"start\":{\"dateTime\":\"2027-01-05T10:00:00\",\"timeZone\":\"Romance Standard Time\"}", __LINE__);
	expect_text(&made, "\"recurrenceTimeZone\":\"Romance Standard Time\"", __LINE__);
	made_free(&made);
}

/* The one reminder of the service. */
static void
test_alarms(void)
{
	struct spec spec;
	struct made made;

	spec_init(&spec);
	made_make(&spec, &made);
	expect_text(&made, "\"isAllDay\":false,\"isReminderOn\":false,\"transactionId\"", __LINE__);
	expect_absent(&made, "reminderMinutesBeforeStart", __LINE__);
	made_free(&made);

	spec.alarms[0] = 15;
	spec.alarm_count = 1;
	made_make(&spec, &made);
	expect_text(&made, "\"isReminderOn\":true,\"reminderMinutesBeforeStart\":15", __LINE__);
	made_free(&made);

	/* Of three, the closest before the start. */
	spec.alarms[0] = 1440;
	spec.alarms[1] = 30;
	spec.alarms[2] = -5;
	spec.alarm_count = 3;
	made_make(&spec, &made);
	expect_text(&made, "\"reminderMinutesBeforeStart\":30", __LINE__);
	made_free(&made);

	/* The calendar's own are left to it. */
	spec.alarm_count = -1;
	made_make(&spec, &made);
	CHECK(made.error == 0);
	expect_absent(&made, "isReminderOn", __LINE__);
	expect_absent(&made, "reminderMinutesBeforeStart", __LINE__);
	made_free(&made);

	/* Only after the start: refused. */
	spec.alarms[0] = -10;
	spec.alarm_count = 1;
	expect_refused(&spec, "refused", __LINE__);
}

/* Each of the six patterns, the ends, and no rule. */
static void
test_rules(void)
{
	static const struct {
		const char *rule;
		const char *start;
		const char *pattern;
	} cases[] = {
		{ "FREQ=DAILY", "20270105T100000", "{\"type\":\"daily\",\"interval\":1}" },
		{ "FREQ=WEEKLY;INTERVAL=2;BYDAY=MO,TH", "20270104T100000",
		  "{\"type\":\"weekly\",\"interval\":2,\"daysOfWeek\":[\"monday\",\"thursday\"],\"firstDayOfWeek\":\"monday\"}" },
		{ "FREQ=MONTHLY;BYMONTHDAY=5", "20270105T100000", "{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":5}" },
		{ "FREQ=MONTHLY;BYDAY=1TU", "20270105T100000",
		  "{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"index\":\"first\"}" },
		{ "FREQ=YEARLY;BYMONTH=1;BYMONTHDAY=5", "20270105T100000",
		  "{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":1,\"dayOfMonth\":5}" },
		{ "FREQ=YEARLY;BYMONTH=1;BYDAY=1TU", "20270105T100000",
		  "{\"type\":\"relativeYearly\",\"interval\":1,\"month\":1,\"daysOfWeek\":[\"tuesday\"],\"index\":\"first\"}" }
	};
	struct spec spec;
	struct made made;
	struct cg_form form;
	struct mj_value *set;
	struct mj_value *body;
	struct mj_value *rules;
	struct ce_when start;
	const char *word;
	char want[256];
	char *text;
	char *squeezed;
	size_t length;
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		spec_init(&spec);
		spec.start = cases[at].start;
		spec.end = cases[at].start;
		spec.rule = cases[at].rule;
		made_make(&spec, &made);
		CHECK(made.error == 0);
		(void)snprintf(want, sizeof(want), "\"recurrence\":{\"pattern\":%s,", cases[at].pattern);
		expect_text(&made, want, __LINE__);
		made_free(&made);
	}

	spec_init(&spec);
	spec.rule = "FREQ=WEEKLY;COUNT=10";
	made_make(&spec, &made);
	expect_text(&made, "\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-05\",\"numberOfOccurrences\":10,"
			   "\"recurrenceTimeZone\":\"" TOKYO "\"}", __LINE__);
	made_free(&made);

	/* 01:00 UTC is 10:00 in Tokyo, the start's clock: that day is the last. */
	spec.rule = "FREQ=WEEKLY;UNTIL=20270302T010000Z";
	made_make(&spec, &made);
	expect_text(&made, "\"range\":{\"type\":\"endDate\",\"startDate\":\"2027-01-05\",\"endDate\":\"2027-03-02\","
			   "\"recurrenceTimeZone\":\"" TOKYO "\"}", __LINE__);
	made_free(&made);

	/* A day-long series has no zone of its rule. */
	spec.start = "20270105";
	spec.end = "20270106";
	spec.zone = NULL;
	spec.rule = "FREQ=DAILY;COUNT=3";
	made_make(&spec, &made);
	expect_text(&made, "\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-05\",\"numberOfOccurrences\":3}", __LINE__);
	made_free(&made);

	/* A rule the service has no pattern for. */
	spec_init(&spec);
	spec.rule = "FREQ=HOURLY";
	expect_refused(&spec, "rule", __LINE__);
	spec.rule = "FREQ=MONTHLY;BYDAY=MO;BYSETPOS=2,3";
	expect_refused(&spec, "rule", __LINE__);

	/* No rule when changing: null. */
	set = mj_new(MJ_OBJECT);
	body = mj_new(MJ_OBJECT);
	rules = mj_new(MJ_ARRAY);
	CHECK(mj_attach(set, "rules", rules) == 0);
	spec_init(&spec);
	when_make(&spec, spec.start, &start);
	memset(&form, 0, sizeof(form));
	form.start = &start.clock;
	form.zone = start.zone;
	form.remove_rule = 1;
	CHECK(cg_put_fields(set, &form, body, &word) == 0);
	text = NULL;
	CHECK(ol_json_write(body, &text, &length) == 0);
	squeezed = squeeze(text != NULL ? text : "");
	CHECK(strcmp(squeezed, "{\"recurrence\":null}") == 0);
	free(squeezed);
	free(text);
	mj_free(body);
	mj_free(set);
}

/*
 * Added days are not sent; removed days are not in the body, and their turns
 * are removed afterwards.
 */
static void
test_refusals(void)
{
	static const char *const keys[2] = { "dates", "gone" };
	struct spec spec;
	struct ce_event event;
	struct ce_changes changes;
	struct mj_value *value;
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *body;
	const char *word;
	char stream[CE_STREAM_ROOM];
	int at;
	int error;

	spec_init(&spec);
	spec.rule = "FREQ=DAILY";
	event_make(&spec, &event);
	CHECK(ce_stream_of("C1", stream) == 0);
	for (at = 0; at < 2; at++) {
		CHECK(ce_change_create(stream, &event, spec.rule, NULL, &changes) == 0);
		value = ol_json_object(changes.change[0].patch, "event");
		list = mj_new(MJ_ARRAY);
		entry = mj_new(MJ_STRING);
		entry->text = strdup("20270106T100000");
		mj_append(list, entry);
		CHECK(mj_attach(value, keys[at], list) == 0);
		body = NULL;
		word = NULL;
		error = cg_create_body(value, "u", &body, &word);
		if (at == 0)
			CHECK(error == ENOTSUP && body == NULL && word != NULL && strcmp(word, "rule") == 0);
		else
			CHECK(error == 0 && body != NULL && mj_get(body, "gone") == NULL);
		mj_free(body);
		ce_changes_clear(&changes);
	}
}

/*
 * Each body, read back as the service would give the event, holds the same six
 * fields as the change.
 */
static void
test_round_trip(void)
{
	static const char *const zones[4] = { "Asia/Tokyo", "America/New_York", "UTC", "Europe/Paris" };
	struct spec spec;
	int at;

	for (at = 0; at < 4; at++) {
		/* One event, with a place and notes. */
		spec_init(&spec);
		spec.zone = zones[at];
		spec.place = "Room 1";
		spec.notes = "line one\nline two";
		spec.alarms[0] = 10;
		spec.alarm_count = 1;
		round_trip(&spec, __LINE__);

		/* A series. */
		spec.rule = "FREQ=WEEKLY;BYDAY=TU,FR;COUNT=6";
		spec.alarm_count = 0;
		round_trip(&spec, __LINE__);

		/* Whole days. */
		spec_init(&spec);
		spec.start = "20270110";
		spec.end = at % 2 == 0 ? "20270111" : "20270113";
		spec.zone = NULL;
		spec.rule = at >= 2 ? "FREQ=MONTHLY;BYMONTHDAY=10" : NULL;
		spec.alarms[0] = 1440;
		spec.alarm_count = 1;
		round_trip(&spec, __LINE__);
	}
}

static void
round_trip(
	const struct spec *spec,
	int line)
{
	static const char *const fields[6] = { "title", "place", "notes", "when", "rules", "alarms" };
	struct made made;
	struct ce_event event;
	struct cg_where where;
	struct ce_item *item;
	struct mj_value *json;
	struct mj_value *start;
	struct mj_value *a;
	struct mj_value *b;
	const char *rule_line;
	const char *zone;
	char rule_text[256];
	char stream[CE_STREAM_ROOM];
	int same;
	int at;

	made_make(spec, &made);
	do_check(made.error == 0, line, "no body");
	if (made.error != 0)
		return;

	/* The service's answer: the body, with its id and the zones it was made in. */
	json = NULL;
	CHECK(ol_json_parse(made.written, strlen(made.written), &json) == 0);
	CHECK(ol_json_set_text(json, "id", "AAMk1") == 0);
	CHECK(ol_json_set_text(json, "type", spec->rule != NULL ? "seriesMaster" : "singleInstance") == 0);
	start = ol_json_object(json, "start");
	zone = ol_json_text(start, "timeZone");
	CHECK(ol_json_set_text(json, "originalStartTimeZone", zone) == 0);
	CHECK(ol_json_set_text(json, "originalEndTimeZone", zone) == 0);
	CHECK(ce_stream_of("C1", stream) == 0);
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.address = "user@example.com";
	item = NULL;
	do_check(cg_event_read(json, &where, &item) == 0, line, "the body is not read as an event");
	if (item == NULL) {
		mj_free(json);
		made_free(&made);
		return;
	}

	/* Field by field. */
	event_make(spec, &event);
	rule_line = NULL;
	if (spec->rule != NULL) {
		(void)snprintf(rule_text, sizeof(rule_text), "RRULE:%s", spec->rule);
		rule_line = rule_text;
	}
	for (at = 0; at < 6; at++) {
		a = NULL;
		b = NULL;
		CHECK(ce_field_value(&event, &rule_line, rule_line != NULL ? 1U : 0U, fields[at], &a) == 0);
		CHECK(ce_field_value(item->event, (const char *const *)item->rules, item->rule_count, fields[at], &b) == 0);
		same = 0;
		CHECK(ce_field_same(fields[at], a, &event.start.clock, b, &item->event->start.clock, &same) == 0);
		if (same == 0) {
			do_check(0, line, "a field differs after the round trip");
			printf("  field %s zone %s rule %s\n", fields[at], spec->zone != NULL ? spec->zone : "-", spec->rule != NULL ? spec->rule : "-");
		}
		mj_free(a);
		mj_free(b);
	}

	ce_item_free(item);
	mj_free(json);
	made_free(&made);
}
