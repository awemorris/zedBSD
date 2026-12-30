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

/* What an invitation allows, with no row of one's own. */
#define TEST_INVITED (CE_CAN_ALARM | CE_CAN_DELETE | TEST_QUIET)

/* What an invitation allows when the copy is locked: only one's own part. */
#define TEST_LOCKED (CE_CAN_ALARM | TEST_QUIET)

/* The room of a list of many people. */
#define TEST_PEOPLE_ROOM (64U * 1024U)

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
static struct ce_item *test_with(const char *fields);
static void test_people(void);
static void test_many_people(void);
static void test_may(const char *fields, unsigned can, unsigned tells);
static void test_abilities(void);
static void test_notes(const char *description, const char *notes, int rich);
static void test_reminders(const char *fields, unsigned alarm_count, unsigned marks);
static void test_link(const char *fields, const char *link);
static void test_body_alarms_links(void);
static int test_calendar_read(const char *json, struct ce_calendar *calendar);
static void test_access(const char *role, int shown, int can_write);
static void test_calendar(void);
static void test_types(void);
static void test_remove_member(struct mj_value *object, struct mj_value *member);
static void test_nulls(void);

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
	test_people();
	test_many_people();
	test_abilities();
	test_body_alarms_links();
	test_calendar();
	test_types();
	test_nulls();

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

/* Reads an event at ten in Tokyo on a day of January with further members. */
static struct ce_item *
test_with(
	const char *fields)
{
	const char *separator;
	char json[2048];
	struct ce_item *item;

	/* Further members follow a comma. */
	separator = ",";
	if (fields[0] == '\0')
		separator = "";
	snprintf(json, sizeof(json),
		 "{\"id\":\"w\",\"start\":{\"dateTime\":\"2027-01-05T10:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"},"
		 "\"end\":{\"dateTime\":\"2027-01-05T11:00:00+09:00\",\"timeZone\":\"Asia/Tokyo\"}%s%s}",
		 separator, fields);
	item = test_item(json, NULL, NULL);

	/* Succeeded: the item. */
	return item;
}

/* Who is in the event, who is put in front, and one's own answer. */
static void
test_people(
	void)
{
	static const char *const boss = "\"organizer\":{\"email\":\"boss@example.com\",\"displayName\":\"Boss\"}";
	static const char *const mine = "\"organizer\":{\"email\":\"me@example.com\",\"self\":true}";
	char fields[1024];
	struct ce_item *item;
	struct ce_item *read;
	struct ce_event *event;

	/* Invited: the organizer is put in front of the attendees. */
	snprintf(fields, sizeof(fields),
		 "%s,\"attendees\":[{\"email\":\"me@example.com\",\"self\":true,\"responseStatus\":\"accepted\"},"
		 "{\"email\":\"room@example.com\",\"displayName\":\"Room\",\"resource\":true,\"optional\":true,\"responseStatus\":\"declined\"},"
		 "{\"email\":\"may@example.com\",\"optional\":true,\"responseStatus\":\"needsAction\"},{\"comment\":\"nobody\"}]",
		 boss);
	item = test_with(fields);
	read = test_again(item);
	event = read->event;
	CHECK(event->person_count == 4 && event->people_all == 4);
	if (event->person_count == 4) {
		CHECK(test_text_same(event->people[0].name, "Boss"));
		CHECK(event->people[0].host == 1 && event->people[0].self == 0);
		CHECK(event->people[1].self == 1 && event->people[1].host == 0 && event->people[1].answer == CE_ANSWER_YES);
		CHECK(event->people[2].part == CE_PART_ROOM && event->people[2].answer == CE_ANSWER_NO);
		CHECK(event->people[3].part == CE_PART_MAY && event->people[3].answer == CE_ANSWER_NONE);
	}
	CHECK(event->answer == CE_ANSWER_YES);
	CHECK(event->can == (TEST_INVITED | CE_CAN_ANSWER));
	CHECK((event->marks & TEST_TELLS_ALL) == TEST_TELLS);
	ce_item_free(item);
	ce_item_free(read);

	/* An invitation through a group: no row of one's own, so no answer. */
	snprintf(fields, sizeof(fields), "%s,\"attendees\":[{\"email\":\"team@example.com\"}]", boss);
	item = test_with(fields);
	CHECK(item->event->person_count == 2);
	CHECK(item->event->answer == CE_ANSWER_NONE);
	CHECK(item->event->can == TEST_INVITED);
	CHECK((item->event->marks & TEST_TELLS_ALL) == TEST_TELLS);
	ce_item_free(item);

	/* An organizer marked among the attendees is not put in front again. */
	snprintf(fields, sizeof(fields),
		 "%s,\"attendees\":[{\"email\":\"boss@example.com\",\"organizer\":true},{\"email\":\"me@example.com\",\"self\":true,\"responseStatus\":\"tentative\"}]",
		 boss);
	item = test_with(fields);
	CHECK(item->event->person_count == 2);
	CHECK(item->event->person_count == 2 && item->event->people[0].host == 1);
	CHECK(item->event->answer == CE_ANSWER_MAYBE);
	ce_item_free(item);

	/* An empty list takes no organizer. */
	snprintf(fields, sizeof(fields), "%s,\"attendees\":[]", boss);
	item = test_with(fields);
	CHECK(item->event->person_count == 0 && item->event->people_all == 0);
	CHECK(item->event->answer == CE_ANSWER_NONE);
	CHECK((item->event->marks & TEST_TELLS_ALL) == 0);
	ce_item_free(item);

	/* One's own event with only oneself takes no organizer either. */
	snprintf(fields, sizeof(fields), "%s,\"attendees\":[{\"email\":\"me@example.com\",\"self\":true}]", mine);
	item = test_with(fields);
	CHECK(item->event->person_count == 1 && item->event->people_all == 1);
	CHECK(item->event->answer == CE_ANSWER_NONE);
	CHECK(item->event->can == TEST_OWN);
	CHECK((item->event->marks & TEST_TELLS_ALL) == 0);
	ce_item_free(item);

	/* People the service left out are others, and add no number. */
	snprintf(fields, sizeof(fields), "%s,\"attendees\":[{\"email\":\"me@example.com\",\"self\":true}],\"attendeesOmitted\":true", mine);
	item = test_with(fields);
	CHECK(item->event->person_count == 1 && item->event->people_all == 1);
	CHECK(item->event->answer == CE_ANSWER_HOST);
	CHECK(item->event->can == TEST_OWN);
	CHECK((item->event->marks & TEST_TELLS_ALL) == TEST_TELLS);
	ce_item_free(item);
}

/* 250 attendees with the account last; the organizer among them or not. */
static void
test_many_people(
	void)
{
	char *attendees;
	char *json;
	size_t used;
	size_t i;
	struct ce_item *item;
	struct ce_item *read;
	struct ce_event *event;
	unsigned listed;
	unsigned last_self;
	int self;
	int host;

	/* Room for the list and the element. */
	attendees = malloc(TEST_PEOPLE_ROOM);
	CHECK(attendees != NULL);
	json = malloc(TEST_PEOPLE_ROOM + 1024U);
	CHECK(json != NULL);
	if (attendees == NULL || json == NULL) {
		free(attendees);
		free(json);
		return;
	}

	/* First the organizer is put in front, then it is one of the list. */
	for (listed = 0U; listed < 2U; listed++) {
		used = (size_t)snprintf(attendees, TEST_PEOPLE_ROOM, "[");
		for (i = 0; i < 249U - listed; i++)
			used += (size_t)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"email\":\"p%zu@example.com\"},", i);
		if (listed != 0U)
			used += (size_t)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"email\":\"boss@example.com\",\"organizer\":true},");
		(void)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"email\":\"me@example.com\",\"self\":true}]");

		snprintf(json, TEST_PEOPLE_ROOM + 1024U,
			 "{\"id\":\"p\",\"start\":{\"date\":\"2027-02-02\"},\"end\":{\"date\":\"2027-02-03\"},"
			 "\"organizer\":{\"email\":\"boss@example.com\"},\"attendees\":%s}",
			 attendees);
		item = test_item(json, NULL, NULL);
		read = test_again(item);
		event = item->event;
		CHECK(event->person_count == 200);
		CHECK(event->people_all == 250U + 1U - listed);
		self = 0;
		host = 0;
		last_self = 0U;
		for (i = 0; i < event->person_count; i++) {
			self += event->people[i].self;
			host += event->people[i].host;
			if (event->people[i].self != 0)
				last_self = (unsigned)i;
		}
		CHECK(self == 1);
		CHECK(host == 1);
		CHECK(last_self == 199U);
		CHECK(read->event->people_all == event->people_all);
		ce_item_free(item);
		ce_item_free(read);
	}

	free(attendees);
	free(json);
}

/* Reads an event with further members and checks what may be done. */
static void
test_may(
	const char *fields,
	unsigned can,
	unsigned tells)
{
	struct ce_item *item;
	struct ce_item *read;

	/* The record read back says the same. */
	item = test_with(fields);
	read = test_again(item);
	if (read->event->can != can)
		printf("  can %#x for %s\n", read->event->can, fields);
	CHECK(read->event->can == can);
	CHECK((read->event->marks & TEST_TELLS_ALL) == tells);
	ce_item_free(item);
	ce_item_free(read);
}

/* The special types, and who may do what with a locked copy or not. */
static void
test_abilities(
	void)
{
	static const char *const special[] = {
		"birthday", "fromGmail", "focusTime", "outOfOffice", "workingLocation", "somethingNew"
	};
	static const char *const own =
		"\"organizer\":{\"email\":\"me@example.com\",\"self\":true},"
		"\"attendees\":[{\"email\":\"me@example.com\",\"self\":true,\"organizer\":true},{\"email\":\"a@example.com\"}]";
	static const char *const invited =
		"\"organizer\":{\"email\":\"boss@example.com\"},"
		"\"attendees\":[{\"email\":\"boss@example.com\",\"organizer\":true},{\"email\":\"me@example.com\",\"self\":true}]";
	static const char *const alone = "\"organizer\":{\"email\":\"boss@example.com\"}";
	char fields[1024];
	size_t i;

	/* A special event is only looked at; others are still told. */
	for (i = 0; i < sizeof(special) / sizeof(special[0]); i++) {
		snprintf(fields, sizeof(fields), "%s,\"eventType\":\"%s\"", own, special[i]);
		test_may(fields, 0U, TEST_TELLS);
	}
	snprintf(fields, sizeof(fields), "%s,\"eventType\":\"default\"", own);
	test_may(fields, TEST_OWN, TEST_TELLS);

	/* One's own, invited, invited with the right to change, and alone. */
	test_may(own, TEST_OWN, TEST_TELLS);
	test_may(invited, TEST_INVITED | CE_CAN_ANSWER, TEST_TELLS);
	snprintf(fields, sizeof(fields), "%s,\"guestsCanModify\":true", invited);
	test_may(fields, TEST_OWN | CE_CAN_ANSWER, TEST_TELLS);
	test_may(alone, TEST_OWN, 0U);

	/* The same, on a locked copy. */
	snprintf(fields, sizeof(fields), "%s,\"locked\":true", own);
	test_may(fields, TEST_LOCKED, TEST_TELLS);
	snprintf(fields, sizeof(fields), "%s,\"locked\":true", invited);
	test_may(fields, TEST_LOCKED | CE_CAN_ANSWER, TEST_TELLS);
	snprintf(fields, sizeof(fields), "%s,\"guestsCanModify\":true,\"locked\":true", invited);
	test_may(fields, TEST_LOCKED | CE_CAN_ANSWER, TEST_TELLS);
	snprintf(fields, sizeof(fields), "%s,\"locked\":true", alone);
	test_may(fields, TEST_LOCKED, 0U);
}

/* Reads a description. */
static void
test_notes(
	const char *description,
	const char *notes,
	int rich)
{
	char fields[256];
	struct ce_item *item;
	struct ce_item *read;

	snprintf(fields, sizeof(fields), "\"description\":\"%s\"", description);
	item = test_with(fields);
	read = test_again(item);
	CHECK(test_text_same(read->event->notes, notes));
	CHECK(((read->event->marks & CE_NOTES_RICH) != 0) == rich);
	CHECK(((read->event->more & CE_MORE_RICH) != 0) == rich);
	ce_item_free(item);
	ce_item_free(read);
}

/* Reads reminders and checks the count of alarms and the marks of them. */
static void
test_reminders(
	const char *fields,
	unsigned alarm_count,
	unsigned marks)
{
	struct ce_item *item;
	struct ce_item *read;

	item = test_with(fields);
	read = test_again(item);
	CHECK(read->event->alarm_count == alarm_count);
	CHECK((read->event->marks & (CE_ALARM_DEFAULT | CE_ALARM_NONE)) == marks);
	ce_item_free(item);
	ce_item_free(read);
}

/* Reads the link. */
static void
test_link(
	const char *fields,
	const char *link)
{
	struct ce_item *item;

	item = test_with(fields);
	CHECK(test_text_same(item->event->link, link));
	ce_item_free(item);
}

/* The body, the alarms, the link and what an event holds more of. */
static void
test_body_alarms_links(
	void)
{
	char fields[1024];
	size_t used;
	struct ce_item *item;
	struct ce_item *read;
	int i;

	/* A '<' with no '>' after it is text; a tag makes the body HTML. */
	test_notes("a < b", "a < b", 0);
	test_notes("a > b < c", "a > b < c", 0);
	test_notes("<b>x</b>", "x", 1);
	test_notes("a\\r\\nb", "a\nb", 0);

	/* The calendar's own, twelve that pop up, the same twice, by mail only, and none told. */
	test_reminders("\"reminders\":{\"useDefault\":true}", 0U, CE_ALARM_DEFAULT);
	used = (size_t)snprintf(fields, sizeof(fields), "\"reminders\":{\"useDefault\":false,\"overrides\":[");
	for (i = 1; i <= 12; i++)
		used += (size_t)snprintf(fields + used, sizeof(fields) - used, "{\"method\":\"popup\",\"minutes\":%d},", i);
	(void)snprintf(fields + used, sizeof(fields) - used, "{\"method\":\"popup\",\"minutes\":1}]}");
	item = test_with(fields);
	CHECK(item->event->alarm_count == 10);
	CHECK(item->event->alarms[0] == 1 && item->event->alarms[9] == 10);
	ce_item_free(item);
	test_reminders("\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":5},{\"method\":\"popup\",\"minutes\":5}]}", 1U, 0U);
	test_reminders("\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"email\",\"minutes\":5}]}", 0U, CE_ALARM_NONE);
	test_reminders("\"reminders\":{\"useDefault\":false}", 0U, CE_ALARM_NONE);
	test_reminders("\"summary\":\"x\"", 0U, CE_ALARM_NONE);

	/* The video entry, then the meeting's address, then the page; secure ones only. */
	test_link("\"conferenceData\":{\"entryPoints\":[{\"entryPointType\":\"phone\",\"uri\":\"https://p\"},"
		  "{\"entryPointType\":\"video\",\"uri\":\"https://meet/v\"}]},\"hangoutLink\":\"https://h\",\"htmlLink\":\"https://e\"",
		  "https://meet/v");
	test_link("\"conferenceData\":{\"entryPoints\":[{\"entryPointType\":\"video\",\"uri\":\"http://meet/v\"}]},"
		  "\"hangoutLink\":\"https://h\",\"htmlLink\":\"https://e\"", "https://h");
	test_link("\"hangoutLink\":\"http://h\",\"htmlLink\":\"https://e\"", "https://e");
	test_link("\"htmlLink\":\"http://e\"", NULL);

	/* What the event holds that the record does not. */
	item = test_with("\"attachments\":[{\"title\":\"a\"}],\"conferenceData\":{},\"colorId\":\"4\",\"visibility\":\"confidential\","
			 "\"transparency\":\"transparent\",\"extendedProperties\":{\"private\":{\"k\":\"v\"}},\"description\":\"<i>x</i>\"");
	read = test_again(item);
	CHECK(read->event->more == (CE_MORE_ATTACHMENTS | CE_MORE_ONLINE | CE_MORE_COLOR | CE_MORE_PRIVATE | CE_MORE_SHOW |
				    CE_MORE_RICH | CE_MORE_OTHER));
	CHECK((read->event->marks & CE_PRIVATE) != 0);
	CHECK(read->event->show == CE_SHOW_FREE);
	ce_item_free(item);
	ce_item_free(read);
	item = test_with("\"status\":\"tentative\",\"visibility\":\"private\",\"hangoutLink\":\"https://h\"");
	CHECK(item->event->show == CE_SHOW_TENTATIVE);
	CHECK(item->event->more == (CE_MORE_SHOW | CE_MORE_PRIVATE | CE_MORE_ONLINE));
	ce_item_free(item);
	item = test_with("\"visibility\":\"public\",\"transparency\":\"opaque\",\"attachments\":[]");
	CHECK(item->event->show == CE_SHOW_BUSY && item->event->more == 0);
	CHECK((item->event->marks & CE_PRIVATE) == 0);
	ce_item_free(item);
}

/* Reads one entry of the calendar list. */
static int
test_calendar_read(
	const char *json,
	struct ce_calendar *calendar)
{
	struct mj_value *value;
	int error;

	value = NULL;
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	error = gc_calendar_read(value, 3, calendar);
	mj_free(value);

	/* Reports what the reader said. */
	return error;
}

/* Reads a calendar with one access role. */
static void
test_access(
	const char *role,
	int shown,
	int can_write)
{
	char json[256];
	struct ce_calendar calendar;
	int error;

	snprintf(json, sizeof(json), "{\"id\":\"c\",\"accessRole\":\"%s\"}", role);
	error = test_calendar_read(json, &calendar);
	if (shown != 0) {
		CHECK(error == 0);
		CHECK(calendar.can_write == can_write);
	} else {
		CHECK(error == ENOTSUP);
		CHECK(calendar.id == NULL);
	}
	ce_calendar_clear(&calendar);
}

/* The fields of a calendar, who may write it, and what is not shown. */
static void
test_calendar(
	void)
{
	static const char *const mine =
		"{\"id\":\"me@example.com\",\"etag\":\"\\\"1\\\"\",\"summary\":\"Me\",\"summaryOverride\":\"Mine\",\"timeZone\":\"Asia/Tokyo\","
		"\"backgroundColor\":\"#0088aA\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true,"
		"\"defaultReminders\":[{\"method\":\"popup\",\"minutes\":10},{\"method\":\"email\",\"minutes\":30},{\"method\":\"popup\",\"minutes\":60}]}";
	struct ce_calendar calendar;
	struct ce_calendar read;
	char stream[CE_STREAM_ROOM];
	char *text;
	size_t length;
	int error;

	error = test_calendar_read(mine, &calendar);
	CHECK(error == 0);
	error = ce_stream_of("me@example.com", stream);
	CHECK(error == 0);
	CHECK(test_text_same(calendar.stream, stream));
	CHECK(test_text_same(calendar.id, "me@example.com"));
	CHECK(test_text_same(calendar.name, "Mine"));
	CHECK(test_text_same(calendar.zone, "Asia/Tokyo"));
	CHECK(test_text_same(calendar.etag, "\"1\""));
	CHECK(calendar.has_color == 1 && calendar.color == 0x0088AAU);
	CHECK(calendar.first == 1 && calendar.can_write == 1 && calendar.selected == 1 && calendar.one_alarm == 0);
	CHECK(calendar.alarm_count == 2 && calendar.alarms[0] == 10 && calendar.alarms[1] == 60);
	CHECK(calendar.mode == CE_MODE_DELTA);
	CHECK(calendar.order == 3);

	/* The record of it reads back. */
	text = NULL;
	length = 0U;
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);
	if (error == 0) {
		error = ce_calendar_read(text, length, &read);
		CHECK(error == 0);
		CHECK(test_text_same(read.name, "Mine"));
		CHECK(read.alarm_count == 2 && read.one_alarm == 0);
		ce_calendar_clear(&read);
	}
	free(text);
	ce_calendar_clear(&calendar);

	/* Who may write it, and who only sees busy times. */
	test_access("owner", 1, 1);
	test_access("writer", 1, 1);
	test_access("writerWithoutPrivateAccess", 1, 1);
	test_access("reader", 1, 0);
	test_access("freeBusyReader", 0, 0);
	test_access("none", 0, 0);

	/* The name of the calendar itself, a hidden one, and a colour with no number sign. */
	error = test_calendar_read("{\"id\":\"c\",\"summary\":\"Holidays\",\"selected\":true,\"hidden\":true,\"backgroundColor\":\"0088aa\"}",
				   &calendar);
	CHECK(error == 0);
	CHECK(test_text_same(calendar.name, "Holidays"));
	CHECK(calendar.selected == 0 && calendar.has_color == 0 && calendar.first == 0);
	ce_calendar_clear(&calendar);

	/* A removed one is not shown, and one with no id is refused. */
	error = test_calendar_read("{\"id\":\"c\",\"deleted\":true,\"accessRole\":\"owner\"}", &calendar);
	CHECK(error == ENOTSUP && calendar.id == NULL);
	error = test_calendar_read("{\"summary\":\"c\"}", &calendar);
	CHECK(error == EINVAL && calendar.id == NULL);
}

/* Fields of the wrong type: only times and ids refuse. */
static void
test_types(
	void)
{
	static const char *const fields[] = {
		"\"summary\":5", "\"location\":5", "\"description\":5", "\"attendees\":{}", "\"attendees\":[\"x\"]",
		"\"attendees\":[{\"email\":5}]", "\"organizer\":\"x\"", "\"reminders\":\"x\"", "\"reminders\":{\"overrides\":{}}",
		"\"reminders\":{\"overrides\":[{\"method\":\"popup\",\"minutes\":\"soon\"}]}", "\"attachments\":\"x\"",
		"\"conferenceData\":5", "\"hangoutLink\":5", "\"htmlLink\":5", "\"colorId\":5", "\"visibility\":5",
		"\"transparency\":5", "\"status\":5", "\"eventType\":5", "\"etag\":5", "\"iCalUID\":5", "\"recurringEventId\":5",
		"\"recurrence\":\"x\"", "\"guestsCanModify\":\"x\"", "\"locked\":\"x\"", "\"extendedProperties\":5",
		"\"attendeesOmitted\":\"x\""
	};
	static const char *const refused[] = {
		"{\"start\":{\"date\":\"2027-02-02\"}}",
		"{\"id\":null,\"start\":{\"date\":\"2027-02-02\"}}",
		"{\"id\":\"\",\"start\":{\"date\":\"2027-02-02\"}}",
		"{\"id\":5,\"start\":{\"date\":\"2027-02-02\"}}",
		"{\"id\":\"r\"}",
		"{\"id\":\"r\",\"start\":null}",
		"{\"id\":\"r\",\"start\":\"x\"}",
		"{\"id\":\"r\",\"start\":{}}",
		"{\"id\":\"r\",\"start\":{\"date\":5}}",
		"{\"id\":\"r\",\"start\":{\"date\":\"2027-02-30\"}}",
		"{\"id\":\"r\",\"start\":{\"date\":\"2027-02-02T00:00:00Z\"}}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":5}}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":\"soon\"}}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":\"2027-02-30T01:00:00Z\"}}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00Z\",\"timeZone\":5}}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00Z\"},\"end\":5}",
		"{\"id\":\"r\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00Z\"},\"end\":{\"dateTime\":\"tomorrow\"}}",
		"{\"id\":\"r\",\"start\":{\"date\":\"2027-02-02\"},\"end\":{\"dateTime\":\"2027-02-02T01:00:00Z\"}}",
		"{\"id\":\"r\",\"recurringEventId\":\"m\",\"originalStartTime\":5,\"start\":{\"date\":\"2027-02-02\"}}"
	};
	char json[1024];
	char *long_id;
	size_t i;
	struct ce_item *item;

	/* A field of the wrong type is taken as missing. */
	for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
		item = test_with(fields[i]);
		CHECK(item->kind == CE_ITEM_ONE);
		CHECK(item->event->title == NULL);
		ce_item_free(item);
	}

	/* A time or an id that cannot be read refuses the element. */
	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		snprintf(json, sizeof(json), "%s", refused[i]);
		test_refused(json, NULL);
	}

	/* An id of 2,049 bytes is refused. */
	long_id = malloc(4096U);
	CHECK(long_id != NULL);
	if (long_id == NULL)
		return;
	strcpy(long_id, "{\"id\":\"");
	memset(long_id + 7, 'a', 2049U);
	strcpy(long_id + 7 + 2049, "\",\"start\":{\"date\":\"2027-02-02\"}}");
	test_refused(long_id, NULL);
	free(long_id);
}

/* Takes one member out of an object. */
static void
test_remove_member(
	struct mj_value *object,
	struct mj_value *member)
{
	struct mj_value *previous;
	struct mj_value *at;

	previous = NULL;
	for (at = object->child; at != NULL && at != member; at = at->next)
		previous = at;
	if (previous == NULL) {
		object->child = member->next;
	} else {
		previous->next = member->next;
	}
	if (object->tail == member)
		object->tail = previous;
	member->next = NULL;
	mj_free(member);
}

/* Every member of the example made null or left out: only the id and the start refuse. */
static void
test_nulls(
	void)
{
	struct gc_where where;
	struct mj_value *value;
	struct mj_value *member;
	struct ce_item *item;
	int count;
	int which;
	int mode;
	int needed;
	int same;
	int i;
	int error;

	where.stream = TEST_STREAM;
	where.zone = NULL;
	where.series_start = NULL;

	/* Counts the members of the example. */
	value = NULL;
	error = ol_json_parse(test_meeting_json, strlen(test_meeting_json), &value);
	CHECK(error == 0);
	count = 0;
	for (member = value->child; member != NULL; member = member->next)
		count++;
	mj_free(value);

	/* Takes each member out, then makes each null. */
	for (mode = 0; mode < 2; mode++) {
		for (which = 0; which < count; which++) {
			value = NULL;
			error = ol_json_parse(test_meeting_json, strlen(test_meeting_json), &value);
			CHECK(error == 0);
			member = value->child;
			for (i = 0; i < which; i++)
				member = member->next;
			needed = 0;
			same = strcmp(member->key, "id");
			if (same == 0)
				needed = 1;
			same = strcmp(member->key, "start");
			if (same == 0)
				needed = 1;
			if (mode == 0) {
				test_remove_member(value, member);
			} else {
				member->type = MJ_LITERAL;
				free(member->text);
				member->text = strdup("null");
				mj_free(member->child);
				member->child = NULL;
				member->tail = NULL;
			}
			item = NULL;
			error = gc_event_read(value, &where, &item);
			if (needed != 0) {
				CHECK(error == EINVAL);
			} else {
				CHECK(error == 0);
			}
			ce_item_free(item);
			mj_free(value);
		}
	}
}
