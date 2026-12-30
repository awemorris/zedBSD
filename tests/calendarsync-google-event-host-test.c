/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reader of Google Calendar's events and calendars
 * (calendarsync/google-event.c).
 *
 * The expected records are written by hand from the shape of the service's
 * event and calendar-list resources: the example of a weekly meeting and its
 * turns listed, the kinds of element, times in zones, people and what may be
 * done, the body, the alarms and the link, calendars, and fields of wrong
 * types.
 */

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The stream of the calendar the events lie in. */
#define TEST_STREAM "0123456789abcdef"

/* The moment of 2026-12-29 10:00 in Tokyo. */
#define TEST_TOKYO_TEN 1798506000LL

/* 2027-03-13 10:00 and 2027-03-15 10:00 in New York, around the change to summer time. */
#define TEST_NEW_YORK_WINTER 1804950000LL
#define TEST_NEW_YORK_SUMMER 1805119200LL

/* The most lines the test of many lines writes. */
#define TEST_LINES 70

/* The moments of the start of January and of February 2027 in Tokyo. */
#define TEST_JANUARY 1798729200LL
#define TEST_FEBRUARY 1801407600LL

/* Every mark of what a change tells, and what one with others tells. */
#define TEST_TELLS_ALL (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM)
#define TEST_TELLS (CE_TELLS_CHANGE | CE_TELLS_DELETE)

/* What an event of one's own allows, and what an invitation allows. */
#define TEST_QUIET (CE_CAN_QUIET | CE_CAN_QUIET_ONE)
#define TEST_OWN (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM | TEST_QUIET)

/* The turns a series lists. */
struct test_turns {
	char titles[8][32];
	struct ce_time clocks[8];
	int count;
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_text_same(const char *one, const char *other);
static int test_read(const char *json, const char *zone, const struct ce_when *series_start, struct ce_item **item);
static struct ce_item *test_item(const char *json, const char *zone, const struct ce_when *series_start);
static struct ce_item *test_again(const struct ce_item *item);
static void test_clock(const struct ce_when *when, int year, int month, int day, int hour, int minute);
static int test_remember(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_list(struct ce_item *const *items, size_t count, int64_t from, int64_t to, struct test_turns *turns, unsigned *partly);
static void test_example(void);
static void test_head(const char *json, const char *id, const char *master, int removed, int series);
static void test_refused(const char *json, const char *zone);
static void test_kinds(void);
static void test_all_day_series(void);
static void test_time(const char *start, const char *zone, const char *name, int day, int hour, int64_t instant);
static void test_times(void);
static void test_rules(void);

/* The example of the description: a weekly meeting run by the account. */
static const char test_meeting_json[] =
	"{\"id\":\"ev1\",\"etag\":\"\\\"3181161784712000\\\"\",\"status\":\"confirmed\",\"summary\":\"Plan\",\"location\":\"Room 1\",\"iCalUID\":\"ev1@google.com\","
	"\"description\":\"Agenda\",\"htmlLink\":\"https://www.google.com/calendar/event?eid=x\","
	"\"start\":{\"dateTime\":\"2026-12-29T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},\"end\":{\"dateTime\":\"2026-12-29T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXDATE;TZID=Asia/Tokyo:20270105T100000\"],"
	"\"organizer\":{\"email\":\"me@example.com\",\"self\":true},"
	"\"attendees\":[{\"email\":\"me@example.com\",\"self\":true,\"organizer\":true,\"responseStatus\":\"accepted\"},"
	"{\"email\":\"aiko@example.com\",\"displayName\":\"Aiko\",\"responseStatus\":\"tentative\"}],"
	"\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":15},{\"method\":\"email\",\"minutes\":60}]},"
	"\"eventType\":\"default\"}";

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	test_example();
	test_kinds();
	test_all_day_series();
	test_times();
	test_rules();

	/* Tells how the run went. */
	if (failures != 0) {
		printf("calendarsync-google-event: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendarsync-google-event: PASS\n");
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

/* Tells whether two texts are the same; a missing one is only itself. */
static int
test_text_same(
	const char *one,
	const char *other)
{
	int same;

	/* A missing text is only the same as a missing one. */
	if (one == NULL || other == NULL)
		return one == other;
	same = strcmp(one, other);

	/* Succeeded: says whether the bytes are. */
	return same == 0;
}

/* Reads one element from its JSON text, in a calendar of the given zone. */
static int
test_read(
	const char *json,
	const char *zone,
	const struct ce_when *series_start,
	struct ce_item **item)
{
	struct gc_where where;
	struct mj_value *value;
	int error;

	/* Parses the element. */
	*item = NULL;
	value = NULL;
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	if (error != 0)
		return error;

	/* Reads it where it lies. */
	where.stream = TEST_STREAM;
	where.zone = zone;
	where.series_start = series_start;
	error = gc_event_read(value, &where, item);
	mj_free(value);

	/* Reports what the reader said. */
	return error;
}

/* Reads an element that must be read; never NULL after a failed check. */
static struct ce_item *
test_item(
	const char *json,
	const char *zone,
	const struct ce_when *series_start)
{
	struct ce_item *item;
	int error;

	/* Reads the element and tells a failure. */
	error = test_read(json, zone, series_start, &item);
	if (error != 0)
		printf("  error %d\n", error);
	CHECK(error == 0);
	if (item == NULL)
		item = ce_item_new();

	/* Succeeded: an item to look at. */
	return item;
}

/* Writes an item's record and reads it back. */
static struct ce_item *
test_again(
	const struct ce_item *item)
{
	struct ce_item *read;
	char *text;
	size_t length;
	int error;

	/* Writes the record and reads it back. */
	text = NULL;
	length = 0U;
	read = NULL;
	error = ce_item_write(item, &text, &length);
	CHECK(error == 0);
	if (error == 0) {
		error = ce_item_read(text, length, &read);
		CHECK(error == 0);
	}
	free(text);
	if (read == NULL)
		read = ce_item_new();

	/* Succeeded: the record as it is read. */
	return read;
}

/* Checks the clock of a time. */
static void
test_clock(
	const struct ce_when *when,
	int year,
	int month,
	int day,
	int hour,
	int minute)
{
	/* Each part of the clock is compared. */
	CHECK(when->clock.year == year);
	CHECK(when->clock.month == month);
	CHECK(when->clock.day == day);
	CHECK(when->clock.hour == hour);
	CHECK(when->clock.minute == minute);
}

/* Keeps the title and clock of one listed turn. */
static int
test_remember(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_turns *turns;

	(void)end;

	/* Keeps the first turns only. */
	turns = context;
	if (turns->count < 8) {
		turns->titles[turns->count][0] = '\0';
		if (event->title != NULL)
			snprintf(turns->titles[turns->count], sizeof(turns->titles[0]), "%s", event->title);
		turns->clocks[turns->count] = turn->clock;
		turns->count++;
	}

	/* Goes on. */
	return 0;
}

/* Puts items together and lists their turns between two moments, in Tokyo. */
static void
test_list(
	struct ce_item *const *items,
	size_t count,
	int64_t from,
	int64_t to,
	struct test_turns *turns,
	unsigned *partly)
{
	struct ce_group *group;
	int error;

	/* Puts the items together. */
	memset(turns, 0, sizeof(*turns));
	group = NULL;
	error = ce_items_group((const struct ce_item *const *)items, count, &group);
	CHECK(error == 0);
	if (error != 0)
		return;

	/* Lists the turns in Tokyo. */
	error = ce_group_each(group, from, to, ce_zone_named("Asia/Tokyo"), test_remember, turns, partly);
	CHECK(error == 0);
	ce_group_free(group);
}

/* Reads the example and its record, compares the fields and lists January. */
static void
test_example(
	void)
{
	struct ce_item *item;
	struct ce_item *read;
	struct ce_item *both[2];
	struct ce_event *event;
	struct test_turns turns;
	unsigned partly;
	int i;

	/* The item as it is read and as its record reads back. */
	item = test_item(test_meeting_json, NULL, NULL);
	read = test_again(item);
	both[0] = item;
	both[1] = read;

	/* The item and the record read back say the same. */
	for (i = 0; i < 2; i++) {
		event = both[i]->event;
		CHECK(both[i]->kind == CE_ITEM_SERIES);
		CHECK(both[i]->spread == 0 && both[i]->partly == 0);
		CHECK(both[i]->rule_count == 2);
		if (both[i]->rule_count == 2) {
			CHECK(test_text_same(both[i]->rules[0], "RRULE:FREQ=WEEKLY;BYDAY=TU"));
			CHECK(test_text_same(both[i]->rules[1], "EXDATE;TZID=Asia/Tokyo:20270105T100000"));
		}
		CHECK(test_text_same(event->id, "ev1"));
		CHECK(test_text_same(event->etag, "\"3181161784712000\""));
		CHECK(test_text_same(event->uid, "ev1@google.com"));
		CHECK(test_text_same(event->title, "Plan"));
		CHECK(test_text_same(event->place, "Room 1"));
		CHECK(test_text_same(event->notes, "Agenda"));
		CHECK(test_text_same(event->link, "https://www.google.com/calendar/event?eid=x"));
		test_clock(&event->start, 2026, 12, 29, 10, 0);
		test_clock(&event->end, 2026, 12, 29, 11, 0);
		CHECK(test_text_same(event->start.zone_name, "Asia/Tokyo"));
		CHECK(event->start.instant == TEST_TOKYO_TEN);
		CHECK(event->end.instant == TEST_TOKYO_TEN + 3600);
		CHECK(event->alarm_count == 1 && event->alarms[0] == 15);
		CHECK((event->marks & (CE_ALARM_DEFAULT | CE_ALARM_NONE | CE_NOTES_RICH | CE_PRIVATE)) == 0);
		CHECK(event->more == CE_MORE_OTHER);
		CHECK(event->answer == CE_ANSWER_HOST);
		CHECK(event->can == TEST_OWN);
		CHECK((event->marks & TEST_TELLS_ALL) == TEST_TELLS);
		CHECK(event->show == CE_SHOW_BUSY);
		CHECK(event->person_count == 2 && event->people_all == 2);
		if (event->person_count == 2) {
			CHECK(test_text_same(event->people[0].mail, "me@example.com"));
			CHECK(event->people[0].self == 1 && event->people[0].host == 1);
			CHECK(event->people[0].answer == CE_ANSWER_YES);
			CHECK(test_text_same(event->people[1].name, "Aiko"));
			CHECK(test_text_same(event->people[1].mail, "aiko@example.com"));
			CHECK(event->people[1].self == 0 && event->people[1].host == 0);
			CHECK(event->people[1].answer == CE_ANSWER_MAYBE);
			CHECK(event->people[1].part == CE_PART_MUST);
		}
	}

	/* January 2027 has the Tuesdays but the fifth, at ten. */
	partly = 0U;
	test_list(&read, 1U, TEST_JANUARY, TEST_FEBRUARY, &turns, &partly);
	CHECK(partly == 0U);
	CHECK(turns.count == 3);
	if (turns.count == 3) {
		CHECK(turns.clocks[0].day == 12 && turns.clocks[0].hour == 10);
		CHECK(turns.clocks[1].day == 19 && turns.clocks[1].hour == 10);
		CHECK(turns.clocks[2].day == 26 && turns.clocks[2].hour == 10);
		CHECK(test_text_same(turns.titles[0], "Plan"));
	}

	ce_item_free(item);
	ce_item_free(read);
}

/* Checks the head of an element. */
static void
test_head(
	const char *json,
	const char *id,
	const char *master,
	int removed,
	int series)
{
	struct mj_value *value;
	struct gc_head head;
	int error;

	/* Parses the element and reads its head. */
	value = NULL;
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	error = gc_event_head(value, &head);
	CHECK(error == 0);
	CHECK(test_text_same(head.id, id));
	CHECK(test_text_same(head.master, master));
	CHECK(head.removed == removed);
	CHECK(head.series == series);
	mj_free(value);
}

/* Checks that an element is refused with no item. */
static void
test_refused(
	const char *json,
	const char *zone)
{
	struct ce_item *item;
	int error;

	/* Reads the element and expects a refusal. */
	error = test_read(json, zone, NULL, &item);
	if (error != EINVAL)
		printf("  got %d\n", error);
	CHECK(error == EINVAL);
	CHECK(item == NULL);
	ce_item_free(item);
}

/* The five kinds, the turns' names, and a series with a moved and a removed turn. */
static void
test_kinds(
	void)
{
	static const char *const removed = "{\"id\":\"X\",\"status\":\"cancelled\"}";
	static const char *const removed_series =
		"{\"id\":\"Y\",\"status\":\"cancelled\",\"recurrence\":[\"RRULE:FREQ=DAILY\"]}";
	static const char *const gone =
		"{\"id\":\"ev1_20270119T010000Z\",\"etag\":\"\\\"2\\\"\",\"status\":\"cancelled\",\"recurringEventId\":\"ev1\","
		"\"originalStartTime\":{\"dateTime\":\"2027-01-19T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}";
	static const char *const moved =
		"{\"id\":\"ev1_20270112T010000Z\",\"recurringEventId\":\"ev1\",\"summary\":\"Moved\",\"iCalUID\":\"ev1@google.com\","
		"\"organizer\":{\"email\":\"me@example.com\",\"self\":true},"
		"\"originalStartTime\":{\"dateTime\":\"2027-01-12T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"start\":{\"dateTime\":\"2027-01-14T14:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-14T15:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}";
	static const char *const zoned =
		"{\"id\":\"z\",\"recurringEventId\":\"ev1\",\"originalStartTime\":{\"dateTime\":\"2027-01-12T01:00:00Z\",\"timeZone\":\"America/New_York\"},"
		"\"start\":{\"dateTime\":\"2027-01-12T01:00:00Z\"},\"end\":{\"dateTime\":\"2027-01-12T02:00:00Z\"}}";
	static const char *const once =
		"{\"id\":\"one\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}}";
	struct ce_item *items[3];
	struct ce_item *read[3];
	struct ce_item *item;
	struct test_turns turns;
	int i;

	/* The head of a removed event, of a removed series and of a removed turn. */
	test_head(removed, "X", NULL, 1, 0);
	test_head(removed_series, "Y", NULL, 1, 0);
	test_head(gone, "ev1_20270119T010000Z", "ev1", 0, 0);
	test_head(moved, "ev1_20270112T010000Z", "ev1", 0, 0);
	test_head(test_meeting_json, "ev1", NULL, 0, 1);
	test_head(once, "one", NULL, 0, 0);
	test_refused(removed, NULL);

	/* A removed turn keeps its id, its tag, its series and its original start only. */
	items[0] = test_item(test_meeting_json, NULL, NULL);
	items[1] = test_item(gone, NULL, &items[0]->event->start);
	items[2] = test_item(moved, NULL, &items[0]->event->start);
	CHECK(items[0]->kind == CE_ITEM_SERIES);
	CHECK(items[1]->kind == CE_ITEM_GONE);
	CHECK(test_text_same(items[1]->event->id, "ev1_20270119T010000Z"));
	CHECK(test_text_same(items[1]->event->etag, "\"2\""));
	CHECK(test_text_same(items[1]->series, "i/" TEST_STREAM "/ev1"));
	CHECK(test_text_same(items[1]->event->original, "20270119T100000"));
	CHECK(items[1]->event->title == NULL && items[1]->event->uid == NULL);
	CHECK(items[2]->kind == CE_ITEM_CHANGE);
	CHECK(test_text_same(items[2]->series, "i/" TEST_STREAM "/ev1"));
	CHECK(test_text_same(items[2]->event->original, "20270112T100000"));
	CHECK(test_text_same(items[2]->event->uid, "ev1@google.com"));
	test_clock(&items[2]->event->start, 2027, 1, 14, 14, 0);

	/* The series with them: January shows the moved turn and the last one. */
	for (i = 0; i < 3; i++)
		read[i] = test_again(items[i]);
	CHECK(test_text_same(read[1]->event->original, "20270119T100000"));
	test_list(read, 3U, TEST_JANUARY, TEST_FEBRUARY, &turns, NULL);
	CHECK(turns.count == 2);
	if (turns.count == 2) {
		CHECK(turns.clocks[0].day == 14 && turns.clocks[0].hour == 14);
		CHECK(test_text_same(turns.titles[0], "Moved"));
		CHECK(turns.clocks[1].day == 26 && turns.clocks[1].hour == 10);
		CHECK(test_text_same(turns.titles[1], "Plan"));
	}

	/* With the series known its zone names the turn, else the original start's zone does. */
	item = test_item(zoned, NULL, &items[0]->event->start);
	CHECK(test_text_same(item->event->original, "20270112T100000"));
	ce_item_free(item);
	item = test_item(zoned, NULL, NULL);
	CHECK(test_text_same(item->event->original, "20270111T200000"));
	ce_item_free(item);

	/* A turn with no original start is refused. */
	test_refused("{\"id\":\"e\",\"recurringEventId\":\"ev1\",\"start\":{\"dateTime\":\"2027-01-12T01:00:00Z\"},"
		     "\"end\":{\"dateTime\":\"2027-01-12T02:00:00Z\"}}", NULL);
	test_refused("{\"id\":\"e\",\"status\":\"cancelled\",\"recurringEventId\":\"ev1\"}", NULL);

	/* An event that happens once. */
	item = test_item(once, NULL, NULL);
	CHECK(item->kind == CE_ITEM_ONE);
	CHECK(item->series == NULL && item->rule_count == 0);
	ce_item_free(item);

	for (i = 0; i < 3; i++) {
		ce_item_free(items[i]);
		ce_item_free(read[i]);
	}
}

/* A series of whole days with a moved and a removed turn. */
static void
test_all_day_series(
	void)
{
	static const char *const elements[] = {
		"{\"id\":\"d\",\"summary\":\"Day\",\"start\":{\"date\":\"2027-01-05\"},\"end\":{\"date\":\"2027-01-06\"},"
		"\"recurrence\":[\"RRULE:FREQ=WEEKLY\"]}",
		"{\"id\":\"d1\",\"recurringEventId\":\"d\",\"summary\":\"Later\",\"originalStartTime\":{\"date\":\"2027-01-12\"},"
		"\"start\":{\"date\":\"2027-01-13\"},\"end\":{\"date\":\"2027-01-14\"}}",
		"{\"id\":\"d2\",\"status\":\"cancelled\",\"recurringEventId\":\"d\",\"originalStartTime\":{\"date\":\"2027-01-19\"}}"
	};
	struct ce_item *items[3];
	struct ce_item *read[3];
	struct test_turns turns;
	int i;

	/* The master, the moved turn and the removed one. */
	items[0] = test_item(elements[0], "Asia/Tokyo", NULL);
	items[1] = test_item(elements[1], "Asia/Tokyo", &items[0]->event->start);
	items[2] = test_item(elements[2], "Asia/Tokyo", &items[0]->event->start);
	CHECK(items[0]->event->start.all_day == 1);
	CHECK(test_text_same(items[1]->event->original, "20270112"));
	CHECK(test_text_same(items[2]->event->original, "20270119"));
	CHECK(items[1]->event->start.all_day == 1 && items[1]->event->start.clock.day == 13);
	CHECK(items[1]->event->end.clock.day == 14);

	/* January has the 5th, the moved 13th and the 26th. */
	for (i = 0; i < 3; i++)
		read[i] = test_again(items[i]);
	test_list(read, 3U, TEST_JANUARY, TEST_FEBRUARY, &turns, NULL);
	CHECK(turns.count == 3);
	if (turns.count == 3) {
		CHECK(turns.clocks[0].day == 5 && turns.clocks[1].day == 13 && turns.clocks[2].day == 26);
		CHECK(test_text_same(turns.titles[1], "Later"));
	}

	for (i = 0; i < 3; i++) {
		ce_item_free(items[i]);
		ce_item_free(read[i]);
	}
}

/* Reads an hour of one time and checks its start. */
static void
test_time(
	const char *start,
	const char *zone,
	const char *name,
	int day,
	int hour,
	int64_t instant)
{
	char json[512];
	struct ce_item *item;
	struct ce_item *read;

	/* The same time starts and ends the event. */
	snprintf(json, sizeof(json), "{\"id\":\"t\",\"start\":%s,\"end\":%s}", start, start);
	item = test_item(json, zone, NULL);
	read = test_again(item);
	CHECK(test_text_same(read->event->start.zone_name, name));
	CHECK(read->event->start.clock.day == day);
	CHECK(read->event->start.clock.hour == hour);
	CHECK(read->event->start.instant == instant);
	ce_item_free(item);
	ce_item_free(read);
}

/* Offsets and zones, the calendar's zone, a zone nobody knows, whole days and ends. */
static void
test_times(
	void)
{
	struct ce_item *item;
	struct ce_item *read;

	/* The zone gives the clock, whatever the offset of the moment. */
	test_time("{\"dateTime\":\"2026-12-29T01:00:00Z\",\"timeZone\":\"Asia/Tokyo\"}", NULL, "Asia/Tokyo", 29, 10, TEST_TOKYO_TEN);
	test_time("{\"dateTime\":\"2027-03-13T10:00:00-05:00\",\"timeZone\":\"America/New_York\"}", NULL,
		  "America/New_York", 13, 10, TEST_NEW_YORK_WINTER);
	test_time("{\"dateTime\":\"2027-03-15T10:00:00-04:00\",\"timeZone\":\"America/New_York\"}", NULL,
		  "America/New_York", 15, 10, TEST_NEW_YORK_SUMMER);
	test_time("{\"dateTime\":\"2027-03-15T14:00:00Z\",\"timeZone\":\"America/New_York\"}", NULL,
		  "America/New_York", 15, 10, TEST_NEW_YORK_SUMMER);

	/* With no zone of its own it is the calendar's, and UTC without one. */
	test_time("{\"dateTime\":\"2026-12-29T01:00:00Z\"}", "Asia/Tokyo", "Asia/Tokyo", 29, 10, TEST_TOKYO_TEN);
	test_time("{\"dateTime\":\"2026-12-29T01:00:00Z\"}", NULL, "UTC", 29, 1, TEST_TOKYO_TEN);

	/* A clock with no offset is read in its zone, or else the calendar's. */
	test_time("{\"dateTime\":\"2026-12-29T10:00:00\",\"timeZone\":\"Asia/Tokyo\"}", NULL, "Asia/Tokyo", 29, 10, TEST_TOKYO_TEN);
	test_time("{\"dateTime\":\"2026-12-29T10:00:00\"}", "Asia/Tokyo", "Asia/Tokyo", 29, 10, TEST_TOKYO_TEN);
	test_refused("{\"id\":\"t\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00\",\"timeZone\":\"Mars/Olympus\"},"
		     "\"end\":{\"dateTime\":\"2026-12-29T11:00:00Z\"}}", NULL);

	/* A zone nobody knows keeps the clock of UTC, the name and the moment, and is not moved. */
	item = test_item("{\"id\":\"t\",\"organizer\":{\"self\":true},"
			 "\"start\":{\"dateTime\":\"2026-12-29T01:00:00Z\",\"timeZone\":\"Mars/Olympus\"},"
			 "\"end\":{\"dateTime\":\"2026-12-29T02:00:00Z\",\"timeZone\":\"Mars/Olympus\"}}", NULL, NULL);
	read = test_again(item);
	CHECK(item->event->start.zone == NULL);
	CHECK(test_text_same(read->event->start.zone_name, "Mars/Olympus"));
	CHECK(read->event->start.clock.hour == 1);
	CHECK(read->event->start.instant == TEST_TOKYO_TEN);
	CHECK(read->event->can == (TEST_OWN & ~CE_CAN_WHEN));
	ce_item_free(item);
	ce_item_free(read);

	/* A day is its date, and the end is the day after the last. */
	item = test_item("{\"id\":\"t\",\"start\":{\"date\":\"2026-12-29\"},\"end\":{\"date\":\"2027-01-01\"}}", "Asia/Tokyo", NULL);
	read = test_again(item);
	CHECK(read->event->start.all_day == 1 && read->event->end.all_day == 1);
	test_clock(&read->event->start, 2026, 12, 29, 0, 0);
	test_clock(&read->event->end, 2027, 1, 1, 0, 0);
	ce_item_free(item);
	ce_item_free(read);

	/* An end that is not told, or before the start, is the start. */
	item = test_item("{\"id\":\"t\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00Z\"}}", NULL, NULL);
	CHECK(item->event->end.instant == item->event->start.instant);
	ce_item_free(item);
	item = test_item("{\"id\":\"t\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00Z\"},\"end\":{\"dateTime\":\"2026-12-29T09:00:00Z\"}}",
			 NULL, NULL);
	CHECK(item->event->end.instant == item->event->start.instant);
	ce_item_free(item);
}

/* The repetition lines that are kept, those that are not, and a series that cannot be listed. */
static void
test_rules(
	void)
{
	static const char *const mixed =
		"{\"id\":\"m\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		"\"recurrence\":[\"rrule:FREQ=WEEKLY\",\"EXRULE:FREQ=MONTHLY\",\"rDate;TZID=Asia/Tokyo:20270107T100000\","
		"\"ExDate;TZID=Asia/Tokyo:20270112T100000\",\"DTSTART:20270105T100000\",\"RRULE\",5]}";
	static const char *const unknown =
		"{\"id\":\"u\",\"start\":{\"dateTime\":\"2026-12-29T01:00:00Z\",\"timeZone\":\"Mars/Olympus\"},"
		"\"end\":{\"dateTime\":\"2026-12-29T02:00:00Z\",\"timeZone\":\"Mars/Olympus\"},\"recurrence\":[\"RRULE:FREQ=WEEKLY\"]}";
	char many[TEST_LINES * 32 + 256];
	struct ce_item *item;
	struct ce_item *read;
	struct test_turns turns;
	unsigned partly;
	size_t used;
	int i;

	/* The names are written one way; the others make the series shown in part. */
	item = test_item(mixed, NULL, NULL);
	read = test_again(item);
	CHECK(read->partly == 1);
	CHECK(read->rule_count == 3);
	if (read->rule_count == 3) {
		CHECK(test_text_same(read->rules[0], "RRULE:FREQ=WEEKLY"));
		CHECK(test_text_same(read->rules[1], "RDATE;TZID=Asia/Tokyo:20270107T100000"));
		CHECK(test_text_same(read->rules[2], "EXDATE;TZID=Asia/Tokyo:20270112T100000"));
	}
	CHECK((read->event->can & CE_CAN_WHEN) == 0);
	ce_item_free(item);
	ce_item_free(read);

	/* Only the first 64 lines are kept. */
	used = (size_t)snprintf(many, sizeof(many),
				"{\"id\":\"n\",\"start\":{\"date\":\"2027-01-05\"},\"end\":{\"date\":\"2027-01-06\"},\"recurrence\":[");
	for (i = 1; i < TEST_LINES; i++)
		used += (size_t)snprintf(many + used, sizeof(many) - used, "\"RRULE:FREQ=DAILY\",");
	used += (size_t)snprintf(many + used, sizeof(many) - used, "\"RRULE:FREQ=DAILY\"");
	(void)snprintf(many + used, sizeof(many) - used, "]}");
	item = test_item(many, NULL, NULL);
	CHECK(item->rule_count == CE_ITEM_RULES_MAX);
	CHECK(item->partly == 1);
	ce_item_free(item);

	/* A series in a zone nobody knows shows its first turn only, marked. */
	item = test_item(unknown, NULL, NULL);
	read = test_again(item);
	CHECK(read->rule_count == 1);
	partly = 0U;
	test_list(&read, 1U, TEST_TOKYO_TEN - 86400, TEST_FEBRUARY, &turns, &partly);
	CHECK(turns.count == 1);
	CHECK((partly & CE_PARTLY_STRANGE) != 0U);
	ce_item_free(item);
	ce_item_free(read);
}
