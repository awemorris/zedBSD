/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reader of Microsoft Graph's events and calendars
 * (calendarsync/graph-event.c).
 *
 * The expected records are written by hand from the shape of Graph's event
 * and calendar resources: the example of a meeting, a weekly series with its
 * turns put together and listed, zones, people and what may be done, the
 * things a record says it holds more of, fields of wrong types, and the
 * colours of calendars.
 */

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The account's address in every test. */
#define TEST_ME "me@example.com"

/* The stream of the calendar the events lie in. */
#define TEST_STREAM "0123456789abcdef"

/* The moment of 2026-12-29 10:00 in Tokyo. */
#define TEST_TOKYO_TEN 1798506000LL

/* Every mark of what a change tells. */
#define TEST_TELLS (CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM)

/* What an event of one's own allows, and what an invitation allows. */
#define TEST_OWN (CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM)
#define TEST_INVITED (CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE)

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
static int test_read(const char *json, const struct ce_when *series_start, struct ce_item **item);
static struct ce_item *test_item(const char *json, const struct ce_when *series_start);
static struct ce_item *test_again(const struct ce_item *item);
static void test_clock(const struct ce_when *when, int year, int month, int day, int hour, int minute);
static void test_example(void);
static int test_remember(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_series(void);
static void test_head(const char *json, const char *id, const char *master, int removed, int series);
static void test_zone(const char *label, const char *utc_start, const char *zone_name, int hour, int day, int can_when);
static void test_zones(void);
static void test_all_day(void);
static void test_turn_names(void);
static struct ce_item *test_meeting(const char *organizer_fields, const char *attendees, const char *extra);
static void test_people(void);
static void test_many_people(void);
static struct ce_item *test_with(const char *fields);
static void test_show(const char *word, unsigned show, unsigned more);
static void test_link(const char *fields, const char *link);
static void test_more(void);
static void test_refused_field(const char *json, int refused, const struct ce_when *series_start);
static void test_types(void);
static void test_remove_member(struct mj_value *object, struct mj_value *member);
static void test_nulls(void);
static void test_color(const char *fields, int has_color, unsigned color);
static void test_calendar(void);
static struct ce_item *test_master(const char *fields, const char *removed);
static void test_line(const char *fields, const char *removed, const char *line);
static void test_removed_days(void);
static void test_removed_many(void);

/* The meeting of the description: ten in Tokyo, run by the account. */
static const char test_meeting_json[] =
	"{\"id\":\"AAMkOne\",\"@odata.etag\":\"W/\\\"E1\\\"\",\"type\":\"singleInstance\",\"subject\":\"Plan\",\"iCalUId\":\"U1\",\"isAllDay\":false,"
	"\"start\":{\"dateTime\":\"2026-12-29T01:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2026-12-29T02:00:00.0000000\",\"timeZone\":\"UTC\"},"
	"\"originalStartTimeZone\":\"Tokyo Standard Time\",\"originalEndTimeZone\":\"Tokyo Standard Time\",\"location\":{\"displayName\":\"Room 1\"},"
	"\"body\":{\"contentType\":\"html\",\"content\":\"<html><body>Agenda</body></html>\"},\"isReminderOn\":true,\"reminderMinutesBeforeStart\":15,"
	"\"isOrganizer\":true,\"responseStatus\":{\"response\":\"organizer\"},\"organizer\":{\"emailAddress\":{\"name\":\"Me\",\"address\":\"me@example.com\"}},"
	"\"attendees\":[{\"type\":\"required\",\"status\":{\"response\":\"accepted\"},\"emailAddress\":{\"name\":\"Aiko\",\"address\":\"aiko@example.com\"}}],"
	"\"showAs\":\"busy\",\"sensitivity\":\"normal\",\"hasAttachments\":false,\"categories\":[],\"isOnlineMeeting\":false,"
	"\"webLink\":\"https://outlook.office365.com/owa/?itemid=1\"}";

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	test_example();
	test_series();
	test_zones();
	test_all_day();
	test_turn_names();
	test_people();
	test_many_people();
	test_more();
	test_types();
	test_nulls();
	test_calendar();
	test_removed_days();
	test_removed_many();

	/* Tells how the run went. */
	if (failures != 0) {
		printf("calendarsync-graph-event: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendarsync-graph-event: PASS\n");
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

	if (one == NULL || other == NULL)
		return one == other;
	same = strcmp(one, other);

	/* Succeeded: says whether the bytes are. */
	return same == 0;
}

/* Reads one element from its JSON text. */
static int
test_read(
	const char *json,
	const struct ce_when *series_start,
	struct ce_item **item)
{
	struct cg_where where;
	struct mj_value *value;
	int error;

	*item = NULL;
	value = NULL;
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	if (error != 0)
		return error;

	where.stream = TEST_STREAM;
	where.address = TEST_ME;
	where.series_start = series_start;
	error = cg_event_read(value, &where, item);
	mj_free(value);

	/* Reports what the reader said. */
	return error;
}

/* Reads an element that must be read; never NULL after a failed check. */
static struct ce_item *
test_item(
	const char *json,
	const struct ce_when *series_start)
{
	struct ce_item *item;
	int error;

	error = test_read(json, series_start, &item);
	if (error != 0)
		printf("  error %d for %s\n", error, json);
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
	CHECK(when->clock.year == year);
	CHECK(when->clock.month == month);
	CHECK(when->clock.day == day);
	CHECK(when->clock.hour == hour);
	CHECK(when->clock.minute == minute);
}

/* Reads the example and its record, and compares the fields. */
static void
test_example(
	void)
{
	struct ce_item *item;
	struct ce_item *read;
	struct ce_item *both[2];
	struct ce_event *event;
	int i;

	item = test_item(test_meeting_json, NULL);
	read = test_again(item);
	both[0] = item;
	both[1] = read;

	/* The item and the record read back say the same. */
	for (i = 0; i < 2; i++) {
		event = both[i]->event;
		CHECK(both[i]->kind == CE_ITEM_ONE);
		CHECK(test_text_same(event->id, "AAMkOne"));
		CHECK(test_text_same(event->etag, "W/\"E1\""));
		CHECK(test_text_same(event->uid, "U1"));
		CHECK(test_text_same(event->title, "Plan"));
		CHECK(test_text_same(event->place, "Room 1"));
		CHECK(test_text_same(event->notes, "Agenda"));
		CHECK(test_text_same(event->link, "https://outlook.office365.com/owa/?itemid=1"));
		test_clock(&event->start, 2026, 12, 29, 10, 0);
		test_clock(&event->end, 2026, 12, 29, 11, 0);
		CHECK(test_text_same(event->start.zone_name, "Asia/Tokyo"));
		CHECK(event->start.instant == TEST_TOKYO_TEN);
		CHECK(event->end.instant == TEST_TOKYO_TEN + 3600);
		CHECK(event->alarm_count == 1 && event->alarms[0] == 15);
		CHECK(event->answer == CE_ANSWER_HOST);
		CHECK(event->can == TEST_OWN);
		CHECK((event->marks & TEST_TELLS) == TEST_TELLS);
		CHECK((event->marks & (CE_NOTES_RICH | CE_PRIVATE | CE_ALARM_NONE)) == 0);
		CHECK(event->more == 0);
		CHECK(event->show == CE_SHOW_BUSY);
		CHECK(event->person_count == 2);
		CHECK(event->people_all == 2);
		if (event->person_count == 2) {
			CHECK(test_text_same(event->people[0].mail, "me@example.com"));
			CHECK(event->people[0].self == 1 && event->people[0].host == 1);
			CHECK(test_text_same(event->people[1].name, "Aiko"));
			CHECK(event->people[1].self == 0 && event->people[1].host == 0);
			CHECK(event->people[1].answer == CE_ANSWER_YES);
			CHECK(event->people[1].part == CE_PART_MUST);
		}
	}

	ce_item_free(item);
	ce_item_free(read);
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
	turns = context;
	if (turns->count < 8 && event->title != NULL) {
		snprintf(turns->titles[turns->count], sizeof(turns->titles[0]), "%s", event->title);
		turns->clocks[turns->count] = turn->clock;
		turns->count++;
	}

	/* Goes on. */
	return 0;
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
	struct cg_head head;
	int error;

	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	error = cg_event_head(value, &head);
	CHECK(error == 0);
	CHECK(test_text_same(head.id, id));
	CHECK(test_text_same(head.master, master));
	CHECK(head.removed == removed);
	CHECK(head.series == series);
	mj_free(value);
}

/* Reads a weekly series, its turns, a moved turn and a cancelled one, and lists them. */
static void
test_series(
	void)
{
	static const char *const elements[] = {
		"{\"id\":\"M1\",\"type\":\"seriesMaster\",\"subject\":\"Standup\",\"isOrganizer\":true,"
		"\"start\":{\"dateTime\":\"2027-01-05T01:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T01:30:00.0000000\",\"timeZone\":\"UTC\"},"
		"\"originalStartTimeZone\":\"Tokyo Standard Time\",\"body\":{\"contentType\":\"text\",\"content\":\"a\\r\\nb\"},"
		"\"recurrence\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"firstDayOfWeek\":\"sunday\"},"
		"\"range\":{\"type\":\"noEnd\",\"startDate\":\"2027-01-05\"}}}",
		"{\"id\":\"T1\",\"type\":\"occurrence\",\"seriesMasterId\":\"M1\",\"originalStart\":\"2027-01-12T01:00:00Z\","
		"\"start\":{\"dateTime\":\"2027-01-12T01:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-12T01:30:00.0000000\",\"timeZone\":\"UTC\"},"
		"\"originalStartTimeZone\":\"Tokyo Standard Time\",\"subject\":\"not kept\"}",
		"{\"id\":\"T2\",\"type\":\"occurrence\",\"seriesMasterId\":\"M1\",\"originalStart\":\"2027-01-19T01:00:00Z\","
		"\"start\":{\"dateTime\":\"2027-01-19T01:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-19T01:30:00.0000000\",\"timeZone\":\"UTC\"},"
		"\"originalStartTimeZone\":\"Tokyo Standard Time\"}",
		"{\"id\":\"T3\",\"type\":\"occurrence\",\"seriesMasterId\":\"M1\",\"originalStart\":\"2027-01-26T01:00:00Z\","
		"\"start\":{\"dateTime\":\"2027-01-26T01:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-26T01:30:00.0000000\",\"timeZone\":\"UTC\"},"
		"\"originalStartTimeZone\":\"Tokyo Standard Time\"}",
		"{\"id\":\"E1\",\"type\":\"exception\",\"seriesMasterId\":\"M1\",\"originalStart\":\"2027-02-02T01:00:00Z\",\"subject\":\"Moved\",\"isOrganizer\":true,"
		"\"start\":{\"dateTime\":\"2027-02-04T05:00:00.0000000\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-04T05:30:00.0000000\",\"timeZone\":\"UTC\"},"
		"\"originalStartTimeZone\":\"Tokyo Standard Time\"}",
		"{\"id\":\"C1\",\"type\":\"occurrence\",\"isCancelled\":true,\"seriesMasterId\":\"M1\",\"originalStart\":\"2027-01-19T01:00:00Z\"}"
	};
	static const char *const removed = "{\"id\":\"X\",\"@removed\":{\"reason\":\"deleted\"}}";
	struct ce_item *items[6];
	struct ce_item *read[6];
	struct ce_item *gone;
	struct ce_group *group;
	struct test_turns turns;
	int error;
	int i;

	items[0] = test_item(elements[0], NULL);
	for (i = 1; i < 6; i++)
		items[i] = test_item(elements[i], &items[0]->event->start);

	CHECK(items[0]->kind == CE_ITEM_SERIES);
	CHECK(items[0]->spread == 1 && items[0]->partly == 0 && items[0]->rule_count == 1);
	if (items[0]->rule_count == 1)
		CHECK(test_text_same(items[0]->rules[0], "RRULE:FREQ=WEEKLY;WKST=SU;BYDAY=TU"));
	CHECK(test_text_same(items[0]->event->notes, "a\nb"));
	CHECK(items[1]->kind == CE_ITEM_TURN);
	CHECK(items[1]->event->title == NULL);
	CHECK(test_text_same(items[1]->series, "i/" TEST_STREAM "/M1"));
	CHECK(test_text_same(items[1]->event->original, "20270112T100000"));
	CHECK(items[1]->event->can == (TEST_OWN & ~CE_CAN_NOTES));
	CHECK(items[4]->kind == CE_ITEM_CHANGE);
	CHECK(test_text_same(items[4]->event->original, "20270202T100000"));
	CHECK(items[5]->kind == CE_ITEM_GONE);
	CHECK(test_text_same(items[5]->event->original, "20270119T100000"));
	CHECK(test_text_same(items[5]->series, "i/" TEST_STREAM "/M1"));

	/* The records say the same as the items. */
	for (i = 0; i < 6; i++)
		read[i] = test_again(items[i]);

	group = NULL;
	error = ce_items_group((const struct ce_item *const *)read, 6U, &group);
	CHECK(error == 0);
	if (error == 0) {
		memset(&turns, 0, sizeof(turns));
		error = ce_group_each(group, 1798729200LL, 1803826800LL, ce_zone_named("Asia/Tokyo"), test_remember, &turns, NULL);
		CHECK(error == 0);
		CHECK(turns.count == 3);
		if (turns.count == 3) {
			CHECK(test_text_same(turns.titles[0], "Standup"));
			CHECK(turns.clocks[0].day == 12 && turns.clocks[0].hour == 10);
			CHECK(test_text_same(turns.titles[1], "Standup"));
			CHECK(turns.clocks[1].day == 26 && turns.clocks[1].hour == 10);
			CHECK(test_text_same(turns.titles[2], "Moved"));
			CHECK(turns.clocks[2].month == 2 && turns.clocks[2].day == 4 && turns.clocks[2].hour == 14);
		}
		ce_group_free(group);
	}

	/* The head of each element, and of one the service has no more. */
	test_head(elements[4], "E1", "M1", 0, 0);
	test_head(elements[0], "M1", NULL, 0, 1);
	test_head(removed, "X", NULL, 1, 0);
	gone = NULL;
	CHECK(test_read(removed, NULL, &gone) == EINVAL);
	CHECK(gone == NULL);

	for (i = 0; i < 6; i++) {
		ce_item_free(items[i]);
		ce_item_free(read[i]);
	}
}

/* Reads an hour that starts at a UTC time in a zone named by the service. */
static void
test_zone(
	const char *label,
	const char *utc_start,
	const char *zone_name,
	int hour,
	int day,
	int can_when)
{
	char json[768];
	char stamp[40];
	struct ce_item *item;
	struct ce_item *read;
	int64_t instant;
	int nanoseconds;
	int error;

	snprintf(json, sizeof(json),
		 "{\"id\":\"Z\",\"isOrganizer\":true,\"start\":{\"dateTime\":\"%s\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"%s\",\"timeZone\":\"UTC\"},"
		 "\"originalStartTimeZone\":\"%s\",\"body\":{\"content\":\"x\"}}",
		 utc_start, utc_start, label);
	item = test_item(json, NULL);
	read = test_again(item);

	snprintf(stamp, sizeof(stamp), "%.19sZ", utc_start);
	instant = 0;
	error = ol_json_time(stamp, &instant, &nanoseconds);
	CHECK(error == 0);
	CHECK(test_text_same(read->event->start.zone_name, zone_name));
	CHECK(read->event->start.clock.hour == hour);
	CHECK(read->event->start.clock.day == day);
	CHECK(read->event->start.instant == instant);
	CHECK(((read->event->can & CE_CAN_WHEN) != 0) == can_when);

	ce_item_free(item);
	ce_item_free(read);
}

/* The six kinds of zone. */
static void
test_zones(
	void)
{
	char long_name[140];
	struct ce_item *item;

	test_zone("Tokyo Standard Time", "2026-12-29T01:00:00.0000000", "Asia/Tokyo", 10, 29, 1);
	test_zone("Eastern Standard Time", "2027-03-13T15:00:00.0000000", "America/New_York", 10, 13, 1);
	test_zone("Eastern Standard Time", "2027-03-15T14:00:00.0000000", "America/New_York", 10, 15, 1);
	test_zone("UTC", "2026-12-29T01:00:00.0000000", "UTC", 1, 29, 1);
	test_zone("tzone://Microsoft/Custom", "2026-12-29T01:00:00.0000000", "tzone://Microsoft/Custom", 1, 29, 0);
	test_zone("Nowhere Standard Time", "2026-12-29T01:00:00.0000000", "Nowhere Standard Time", 1, 29, 0);
	test_zone("", "2026-12-29T01:00:00.0000000", "UTC", 1, 29, 1);
	memset(long_name, 'x', sizeof(long_name));
	long_name[128] = '\0';
	test_zone(long_name, "2026-12-29T01:00:00.0000000", "UTC", 1, 29, 1);

	/* A start told in another zone is counted on that clock; one nobody knows is refused. */
	item = test_item("{\"id\":\"Z\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00\",\"timeZone\":\"Tokyo Standard Time\"},"
			 "\"end\":{\"dateTime\":\"2026-12-29T11:00:00\",\"timeZone\":\"Tokyo Standard Time\"}}", NULL);
	CHECK(item->event->start.instant == TEST_TOKYO_TEN);
	ce_item_free(item);
	test_refused_field("{\"id\":\"Z\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00\",\"timeZone\":\"Nowhere Standard Time\"},"
			   "\"end\":{\"dateTime\":\"2026-12-29T11:00:00\",\"timeZone\":\"UTC\"}}", 1, NULL);

	/* An end before the start is the start. */
	item = test_item("{\"id\":\"Z\",\"start\":{\"dateTime\":\"2026-12-29T10:00:00\",\"timeZone\":\"UTC\"},"
			 "\"end\":{\"dateTime\":\"2026-12-29T09:00:00\",\"timeZone\":\"UTC\"}}", NULL);
	CHECK(item->event->end.instant == item->event->start.instant);
	ce_item_free(item);
}

/* One day and three days of whole days. */
static void
test_all_day(
	void)
{
	struct ce_item *item;
	struct ce_item *read;

	item = test_item("{\"id\":\"D\",\"isAllDay\":true,\"originalStartTimeZone\":\"Tokyo Standard Time\","
			 "\"start\":{\"dateTime\":\"2026-12-29T00:00:00.0000000\",\"timeZone\":\"UTC\"},"
			 "\"end\":{\"dateTime\":\"2026-12-30T00:00:00.0000000\",\"timeZone\":\"UTC\"}}", NULL);
	read = test_again(item);
	CHECK(read->event->start.all_day == 1 && read->event->end.all_day == 1);
	CHECK(read->event->start.clock.day == 29 && read->event->end.clock.day == 30);
	ce_item_free(item);
	ce_item_free(read);

	item = test_item("{\"id\":\"D\",\"isAllDay\":true,"
			 "\"start\":{\"dateTime\":\"2026-12-29T00:00:00.0000000\",\"timeZone\":\"UTC\"},"
			 "\"end\":{\"dateTime\":\"2027-01-01T00:00:00.0000000\",\"timeZone\":\"UTC\"}}", NULL);
	read = test_again(item);
	CHECK(read->event->start.clock.day == 29);
	CHECK(read->event->end.clock.year == 2027 && read->event->end.clock.day == 1);
	ce_item_free(item);
	ce_item_free(read);
}

/* The names of turns come from the series' clock. */
static void
test_turn_names(
	void)
{
	struct ce_item *item;
	struct ce_item *tokyo;
	struct ce_item *custom;
	struct ce_item *day;

	tokyo = test_item("{\"id\":\"M\",\"type\":\"seriesMaster\",\"originalStartTimeZone\":\"Tokyo Standard Time\","
			  "\"start\":{\"dateTime\":\"2027-01-05T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T02:00:00\",\"timeZone\":\"UTC\"},"
			  "\"recurrence\":{\"pattern\":{\"type\":\"daily\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}}", NULL);
	custom = test_item("{\"id\":\"M\",\"type\":\"seriesMaster\",\"originalStartTimeZone\":\"tzone://Microsoft/Custom\","
			   "\"start\":{\"dateTime\":\"2027-01-05T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T02:00:00\",\"timeZone\":\"UTC\"},"
			   "\"recurrence\":{\"pattern\":{\"type\":\"daily\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}}", NULL);
	day = test_item("{\"id\":\"M\",\"type\":\"seriesMaster\",\"isAllDay\":true,"
			"\"start\":{\"dateTime\":\"2027-01-05T00:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-06T00:00:00\",\"timeZone\":\"UTC\"},"
			"\"recurrence\":{\"pattern\":{\"type\":\"daily\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}}", NULL);

	/* A changed turn in another zone is named on the series' clock. */
	item = test_item("{\"id\":\"E\",\"type\":\"exception\",\"seriesMasterId\":\"M\",\"originalStart\":\"2027-02-02T01:00:00Z\","
			 "\"originalStartTimeZone\":\"Eastern Standard Time\",\"isOrganizer\":true,"
			 "\"start\":{\"dateTime\":\"2027-02-02T14:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-02T15:00:00\",\"timeZone\":\"UTC\"}}",
			 &tokyo->event->start);
	CHECK(test_text_same(item->event->original, "20270202T100000"));
	CHECK(test_text_same(item->event->start.zone_name, "America/New_York"));
	ce_item_free(item);

	/* Without the master, the turn's own zone names it. */
	item = test_item("{\"id\":\"E\",\"type\":\"exception\",\"seriesMasterId\":\"M\",\"originalStart\":\"2027-02-02T01:00:00Z\","
			 "\"originalStartTimeZone\":\"Tokyo Standard Time\","
			 "\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"}}",
			 NULL);
	CHECK(test_text_same(item->event->original, "20270202T100000"));
	ce_item_free(item);

	/* A series in a zone nobody knows runs on UTC, and its turns cannot be moved. */
	item = test_item("{\"id\":\"E\",\"type\":\"exception\",\"seriesMasterId\":\"M\",\"originalStart\":\"2027-02-02T01:00:00Z\",\"isOrganizer\":true,"
			 "\"originalStartTimeZone\":\"Tokyo Standard Time\","
			 "\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"}}",
			 &custom->event->start);
	CHECK(test_text_same(item->event->original, "20270202T010000"));
	CHECK((item->event->can & CE_CAN_WHEN) == 0);
	ce_item_free(item);

	/* A turn of whole days: midnight UTC names its date, else the series' zone's date. */
	item = test_item("{\"id\":\"E\",\"type\":\"occurrence\",\"seriesMasterId\":\"M\",\"originalStart\":\"2027-02-02T00:00:00Z\",\"isAllDay\":true,"
			 "\"start\":{\"dateTime\":\"2027-02-02T00:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-03T00:00:00\",\"timeZone\":\"UTC\"}}",
			 &day->event->start);
	CHECK(test_text_same(item->event->original, "20270202"));
	ce_item_free(item);
	item = test_item("{\"id\":\"E\",\"type\":\"occurrence\",\"seriesMasterId\":\"M\",\"originalStart\":\"2027-02-01T15:00:00Z\",\"isAllDay\":true,"
			 "\"originalStartTimeZone\":\"Tokyo Standard Time\","
			 "\"start\":{\"dateTime\":\"2027-02-02T00:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-03T00:00:00\",\"timeZone\":\"UTC\"}}",
			 &day->event->start);
	CHECK(test_text_same(item->event->original, "20270202"));
	ce_item_free(item);

	/* A spread turn without originalStart is named by its start; a changed one is refused. */
	item = test_item("{\"id\":\"T\",\"type\":\"occurrence\",\"seriesMasterId\":\"M\","
			 "\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"}}",
			 &tokyo->event->start);
	CHECK(test_text_same(item->event->original, "20270202T100000"));
	ce_item_free(item);
	test_refused_field("{\"id\":\"E\",\"type\":\"exception\",\"seriesMasterId\":\"M\","
			   "\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"}}",
			   1, &tokyo->event->start);

	/* A series whose rule no line says is shown in part and cannot be moved. */
	item = test_item("{\"id\":\"S\",\"type\":\"seriesMaster\",\"isOrganizer\":true,\"originalStartTimeZone\":\"UTC\","
			 "\"start\":{\"dateTime\":\"2027-01-05T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T02:00:00\",\"timeZone\":\"UTC\"},"
			 "\"body\":{\"content\":\"x\"},\"recurrence\":{\"pattern\":{\"type\":\"hourly\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}}", NULL);
	CHECK(item->spread == 1 && item->partly == 1 && item->rule_count == 0);
	CHECK(item->event->can == (TEST_OWN & ~CE_CAN_WHEN));
	ce_item_free(item);

	ce_item_free(tokyo);
	ce_item_free(custom);
	ce_item_free(day);
}

/* Reads a meeting with the given organizer, attendees and further members. */
static struct ce_item *
test_meeting(
	const char *organizer_fields,
	const char *attendees,
	const char *extra)
{
	char json[2048];
	struct ce_item *item;

	snprintf(json, sizeof(json),
		 "{\"id\":\"P\",\"originalStartTimeZone\":\"UTC\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},"
		 "\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"},\"body\":{\"contentType\":\"html\",\"content\":\"x\"},%s,"
		 "\"attendees\":%s%s}",
		 organizer_fields, attendees, extra);
	item = test_item(json, NULL);

	/* Succeeded: the item of the meeting. */
	return item;
}

/* Who runs, who is invited and who may do what. */
static void
test_people(
	void)
{
	static const char *const boss = "\"isOrganizer\":false,\"organizer\":{\"emailAddress\":{\"name\":\"Boss\",\"address\":\"boss@example.com\"}},"
		"\"responseStatus\":{\"response\":\"accepted\"}";
	static const char *const mine = "\"isOrganizer\":true,\"organizer\":{\"emailAddress\":{\"name\":\"Me\",\"address\":\"me@example.com\"}},"
		"\"responseStatus\":{\"response\":\"organizer\"}";
	static const char *const two =
		"[{\"type\":\"optional\",\"status\":{\"response\":\"tentativelyAccepted\"},\"emailAddress\":{\"name\":\"Me\",\"address\":\"ME@Example.COM\"}},"
		"{\"type\":\"resource\",\"status\":{\"response\":\"declined\"},\"emailAddress\":{\"name\":\"Room\",\"address\":\"room@example.com\"}}]";
	struct ce_item *item;
	struct ce_event *event;

	/* Invited, among others: the address is matched without minding case. */
	item = test_meeting(boss, two, "");
	event = item->event;
	CHECK(event->person_count == 3 && event->people_all == 3);
	if (event->person_count == 3) {
		CHECK(event->people[0].host == 1 && event->people[0].self == 0);
		CHECK(test_text_same(event->people[0].name, "Boss"));
		CHECK(event->people[1].self == 1 && event->people[1].host == 0);
		CHECK(event->people[1].part == CE_PART_MAY && event->people[1].answer == CE_ANSWER_MAYBE);
		CHECK(event->people[2].part == CE_PART_ROOM && event->people[2].answer == CE_ANSWER_NO);
	}
	CHECK(event->answer == CE_ANSWER_YES);
	CHECK(event->can == TEST_INVITED);
	CHECK((event->marks & TEST_TELLS) == TEST_TELLS);
	ce_item_free(item);

	/* A one-to-one invitation: the only attendee is me, the organizer another. */
	item = test_meeting(boss, "[{\"emailAddress\":{\"name\":\"Me\",\"address\":\"me@example.com\"}}]", "");
	CHECK(item->event->person_count == 2);
	CHECK(item->event->answer == CE_ANSWER_YES);
	CHECK(item->event->can == TEST_INVITED);
	CHECK((item->event->marks & TEST_TELLS) == TEST_TELLS);
	ce_item_free(item);

	/* Invited under another address: no one is me, and others are told. */
	item = test_meeting(boss, "[{\"emailAddress\":{\"name\":\"Alias\",\"address\":\"alias@example.com\"}}]", "");
	CHECK(item->event->person_count == 2);
	CHECK(item->event->person_count == 2 && item->event->people[0].self == 0 && item->event->people[1].self == 0);
	CHECK(item->event->can == TEST_INVITED);
	CHECK((item->event->marks & TEST_TELLS) == TEST_TELLS);
	ce_item_free(item);

	/* A shared calendar's event of someone else, with no one invited. */
	item = test_meeting(boss, "[]", "");
	CHECK(item->event->person_count == 0 && item->event->people_all == 0);
	CHECK(item->event->answer == CE_ANSWER_NONE);
	CHECK(item->event->can == TEST_OWN);
	CHECK((item->event->marks & TEST_TELLS) == 0);
	ce_item_free(item);

	/* An event of one's own alone. */
	item = test_meeting(mine, "[]", "");
	CHECK(item->event->person_count == 0);
	CHECK(item->event->answer == CE_ANSWER_NONE);
	CHECK(item->event->can == TEST_OWN);
	CHECK((item->event->marks & TEST_TELLS) == 0);
	ce_item_free(item);

	/* Run by the account under another address. */
	item = test_meeting("\"isOrganizer\":true,\"organizer\":{\"emailAddress\":{\"name\":\"Me\",\"address\":\"other@example.com\"}}",
			    "[{\"emailAddress\":{\"name\":\"Aiko\",\"address\":\"aiko@example.com\"}}]", "");
	CHECK(item->event->person_count == 2);
	CHECK(item->event->person_count == 2 && item->event->people[0].self == 1 && item->event->people[0].host == 1);
	CHECK(item->event->answer == CE_ANSWER_HOST);
	CHECK(item->event->can == TEST_OWN);
	ce_item_free(item);

	/* A cancelled event can only be removed. */
	item = test_meeting(boss, two, ",\"isCancelled\":true");
	CHECK(item->kind == CE_ITEM_ONE);
	CHECK(item->event->can == CE_CAN_DELETE);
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
	int self;
	int host;

	attendees = malloc(TEST_PEOPLE_ROOM);
	CHECK(attendees != NULL);
	json = malloc(TEST_PEOPLE_ROOM + 1024U);
	CHECK(json != NULL);
	if (attendees == NULL || json == NULL) {
		free(attendees);
		free(json);
		return;
	}

	for (listed = 0U; listed < 2U; listed++) {
		used = (size_t)snprintf(attendees, TEST_PEOPLE_ROOM, "[");
		for (i = 0; i < 249U - listed; i++) {
			used += (size_t)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"emailAddress\":{\"name\":\"P%zu\",\"address\":\"p%zu@example.com\"}},",
						 i, i);
		}
		if (listed != 0U)
			used += (size_t)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"emailAddress\":{\"name\":\"B\",\"address\":\"boss@example.com\"}},");
		(void)snprintf(attendees + used, TEST_PEOPLE_ROOM - used, "{\"emailAddress\":{\"name\":\"Me\",\"address\":\"me@example.com\"}}]");

		snprintf(json, TEST_PEOPLE_ROOM + 1024U,
			 "{\"id\":\"P\",\"originalStartTimeZone\":\"UTC\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},"
			 "\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"},\"isOrganizer\":false,"
			 "\"organizer\":{\"emailAddress\":{\"name\":\"B\",\"address\":\"boss@example.com\"}},\"attendees\":%s}",
			 attendees);
		item = test_item(json, NULL);
		read = test_again(item);
		event = item->event;
		CHECK(event->person_count == 200);
		CHECK(event->people_all == 251U - listed);
		self = 0;
		host = 0;
		for (i = 0; i < event->person_count; i++) {
			self += event->people[i].self;
			host += event->people[i].host;
		}
		CHECK(self == 1);
		CHECK(host == 1);
		CHECK(read->event->people_all == event->people_all);
		ce_item_free(item);
		ce_item_free(read);
	}

	free(attendees);
	free(json);
}

/* Reads an event of one's own with further members. */
static struct ce_item *
test_with(
	const char *fields)
{
	char json[2048];
	struct ce_item *item;

	snprintf(json, sizeof(json),
		 "{\"id\":\"W\",\"isOrganizer\":true,\"originalStartTimeZone\":\"UTC\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":\"UTC\"},"
		 "\"end\":{\"dateTime\":\"2027-02-02T02:00:00\",\"timeZone\":\"UTC\"},%s}",
		 fields);
	item = test_item(json, NULL);

	/* Succeeded: the item. */
	return item;
}

/* Reads one word of showAs. */
static void
test_show(
	const char *word,
	unsigned show,
	unsigned more)
{
	char fields[128];
	struct ce_item *item;
	struct ce_item *read;

	snprintf(fields, sizeof(fields), "\"showAs\":\"%s\",\"body\":{\"content\":\"\"}", word);
	item = test_with(fields);
	read = test_again(item);
	CHECK(read->event->show == show);
	CHECK(read->event->more == more);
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

/* What a record holds more of, how the time shows, links and alarms. */
static void
test_more(
	void)
{
	struct ce_item *item;
	struct ce_item *read;

	item = test_with("\"hasAttachments\":true,\"isOnlineMeeting\":true,\"categories\":[\"Red\"],\"sensitivity\":\"confidential\","
			 "\"showAs\":\"free\",\"body\":{\"contentType\":\"html\",\"content\":\"<b>bold</b>\"},\"isReminderOn\":false,"
			 "\"reminderMinutesBeforeStart\":15");
	read = test_again(item);
	CHECK(read->event->more == (CE_MORE_ATTACHMENTS | CE_MORE_ONLINE | CE_MORE_CATEGORIES | CE_MORE_PRIVATE | CE_MORE_SHOW | CE_MORE_RICH));
	CHECK((read->event->marks & CE_PRIVATE) != 0);
	CHECK((read->event->marks & CE_NOTES_RICH) != 0);
	CHECK((read->event->marks & CE_ALARM_NONE) != 0);
	CHECK(read->event->alarm_count == 0);
	CHECK(read->event->can == (TEST_OWN & ~CE_CAN_NOTES));
	CHECK(test_text_same(read->event->notes, "bold"));
	ce_item_free(item);
	ce_item_free(read);

	/* A body that did not come cannot be written back. */
	item = test_with("\"isReminderOn\":true,\"reminderMinutesBeforeStart\":0");
	CHECK(item->event->can == (TEST_OWN & ~CE_CAN_NOTES));
	CHECK(item->event->alarm_count == 1 && item->event->alarms[0] == 0);
	ce_item_free(item);

	test_show("free", CE_SHOW_FREE, CE_MORE_SHOW);
	test_show("tentative", CE_SHOW_TENTATIVE, CE_MORE_SHOW);
	test_show("oof", CE_SHOW_AWAY, CE_MORE_SHOW);
	test_show("workingElsewhere", CE_SHOW_ELSEWHERE, CE_MORE_SHOW);
	test_show("busy", CE_SHOW_BUSY, 0U);
	test_show("unknown", CE_SHOW_BUSY, 0U);

	test_link("\"onlineMeeting\":{\"joinUrl\":\"https://teams/j\"},\"webLink\":\"https://outlook/w\"", "https://teams/j");
	test_link("\"webLink\":\"https://outlook/w\"", "https://outlook/w");
	test_link("\"onlineMeeting\":{\"joinUrl\":\"http://teams/j\"},\"webLink\":\"https://outlook/w\"", "https://outlook/w");
	test_link("\"webLink\":\"http://outlook/w\"", NULL);
}

/* Reads an element that is refused or read. */
static void
test_refused_field(
	const char *json,
	int refused,
	const struct ce_when *series_start)
{
	struct ce_item *item;
	int error;

	error = test_read(json, series_start, &item);
	if (refused != 0) {
		if (error != EINVAL)
			printf("  got %d for %s\n", error, json);
		CHECK(error == EINVAL);
		CHECK(item == NULL);
	} else {
		if (error != 0)
			printf("  got %d for %s\n", error, json);
		CHECK(error == 0);
	}
	ce_item_free(item);
}

/* Thirty fields of the wrong type: only times and ids refuse. */
static void
test_types(
	void)
{
	static const char *const fields[] = {
		"\"subject\":5", "\"location\":\"x\"", "\"location\":{\"displayName\":5}", "\"body\":\"x\"",
		"\"body\":{\"content\":5}", "\"attendees\":{}", "\"attendees\":[\"x\"]", "\"attendees\":[{\"emailAddress\":5}]",
		"\"organizer\":\"x\"", "\"responseStatus\":5", "\"showAs\":5", "\"sensitivity\":5",
		"\"hasAttachments\":\"x\"", "\"categories\":\"x\"", "\"isOnlineMeeting\":\"x\"", "\"onlineMeeting\":\"x\"",
		"\"webLink\":5", "\"isReminderOn\":\"x\"", "\"isReminderOn\":true,\"reminderMinutesBeforeStart\":\"x\"",
		"\"originalStartTimeZone\":5", "\"originalEndTimeZone\":5", "\"isAllDay\":\"x\"", "\"isOrganizer\":\"x\"",
		"\"isCancelled\":\"x\"", "\"type\":5", "\"iCalUId\":5", "\"@odata.etag\":5", "\"seriesMasterId\":5",
		"\"recurrence\":\"x\"", "\"type\":\"seriesMaster\",\"recurrence\":\"x\""
	};
	static const char *const refused[] = {
		"{\"id\":5,\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":\"x\",\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":5},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-30T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-02 01:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\",\"timeZone\":5},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":5}",
		"{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"tomorrow\"}}",
		"{\"id\":\"R\",\"type\":\"exception\",\"seriesMasterId\":\"M\",\"originalStart\":5,"
		"\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}",
		"{\"id\":\"R\",\"type\":\"exception\",\"seriesMasterId\":\"M\",\"originalStart\":\"soon\","
		"\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}"
	};
	char json[1024];
	char *long_id;
	size_t i;

	for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
		snprintf(json, sizeof(json),
			 "{\"id\":\"R\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"},%s}",
			 fields[i]);
		test_refused_field(json, 0, NULL);
	}
	for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
		test_refused_field(refused[i], 1, NULL);

	/* An id of 2,049 bytes is refused. */
	long_id = malloc(4096U);
	CHECK(long_id != NULL);
	if (long_id == NULL)
		return;
	strcpy(long_id, "{\"id\":\"");
	memset(long_id + 7, 'a', 2049U);
	strcpy(long_id + 7 + 2049, "\",\"start\":{\"dateTime\":\"2027-02-02T01:00:00\"},\"end\":{\"dateTime\":\"2027-02-02T02:00:00\"}}");
	test_refused_field(long_id, 1, NULL);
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

/* Every member of the example made null or left out: nothing crashes, and only times and ids refuse. */
static void
test_nulls(
	void)
{
	struct cg_where where;
	struct mj_value *value;
	struct mj_value *member;
	struct ce_item *item;
	int count;
	int which;
	int mode;
	int i;
	int error;
	int may_refuse;

	where.stream = TEST_STREAM;
	where.address = TEST_ME;
	where.series_start = NULL;

	error = ol_json_parse(test_meeting_json, strlen(test_meeting_json), &value);
	CHECK(error == 0);
	count = 0;
	for (member = value->child; member != NULL; member = member->next)
		count++;
	mj_free(value);

	for (mode = 0; mode < 2; mode++) {
		for (which = 0; which < count; which++) {
			error = ol_json_parse(test_meeting_json, strlen(test_meeting_json), &value);
			CHECK(error == 0);
			member = value->child;
			for (i = 0; i < which; i++)
				member = member->next;
			may_refuse = 0;
			if (strcmp(member->key, "id") == 0 || strcmp(member->key, "start") == 0 || strcmp(member->key, "end") == 0)
				may_refuse = 1;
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
			error = cg_event_read(value, &where, &item);
			if (may_refuse != 0) {
				CHECK(error == 0 || error == EINVAL);
			} else {
				CHECK(error == 0);
			}
			ce_item_free(item);
			mj_free(value);
		}
	}
}

/* Reads the colour of a calendar's element. */
static void
test_color(
	const char *fields,
	int has_color,
	unsigned color)
{
	struct ce_calendar calendar;
	struct mj_value *value;
	char json[256];
	int error;

	snprintf(json, sizeof(json), "{\"id\":\"C\",\"name\":\"N\",%s}", fields);
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	error = cg_calendar_read(value, 3, &calendar);
	CHECK(error == 0);
	CHECK(calendar.has_color == has_color);
	if (has_color != 0)
		CHECK(calendar.color == color);
	ce_calendar_clear(&calendar);
	mj_free(value);
}

/* The list of calendars. */
static void
test_calendar(
	void)
{
	static const char *const work =
		"{\"id\":\"AAMkCal\",\"name\":\"Work\",\"changeKey\":\"K1\",\"isDefaultCalendar\":true,\"canEdit\":true,\"hexColor\":\"\",\"color\":\"lightTeal\"}";
	static const char *const nameless = "{\"name\":\"N\"}";
	struct ce_calendar calendar;
	struct ce_calendar read;
	struct mj_value *value;
	char stream[CE_STREAM_ROOM];
	char *text;
	char *long_json;
	size_t length;
	int error;

	error = ol_json_parse(work, strlen(work), &value);
	CHECK(error == 0);
	error = cg_calendar_read(value, 2, &calendar);
	CHECK(error == 0);
	CHECK(test_text_same(calendar.id, "AAMkCal"));
	CHECK(test_text_same(calendar.name, "Work"));
	CHECK(test_text_same(calendar.etag, "K1"));
	CHECK(calendar.first == 1 && calendar.can_write == 1 && calendar.selected == 1 && calendar.one_alarm == 1);
	CHECK(calendar.mode == CE_MODE_DELTA);
	CHECK(calendar.order == 2);
	CHECK(calendar.has_color == 1 && calendar.color == 0x2BA7A0U);
	error = ce_stream_of("AAMkCal", stream);
	CHECK(error == 0);
	CHECK(test_text_same(calendar.stream, stream));
	mj_free(value);

	text = NULL;
	length = 0U;
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);
	error = ce_calendar_read(text, length, &read);
	CHECK(error == 0);
	CHECK(read.color == calendar.color && read.first == 1 && read.can_write == 1);
	ce_calendar_clear(&read);
	ce_calendar_clear(&calendar);
	free(text);

	test_color("\"hexColor\":\"#1a2B3c\"", 1, 0x1A2B3CU);
	test_color("\"hexColor\":\"1a2b3c\",\"color\":\"lightRed\"", 1, 0x1A2B3CU);
	test_color("\"hexColor\":\"\",\"color\":\"lightBlue\"", 1, 0x4F9BE8U);
	test_color("\"hexColor\":\"\",\"color\":\"auto\"", 0, 0U);
	test_color("\"color\":\"lightGreen\"", 1, 0x4CAF6AU);
	test_color("\"color\":\"lightOrange\"", 1, 0xE8913AU);
	test_color("\"color\":\"lightGray\"", 1, 0x8A8F98U);
	test_color("\"color\":\"lightYellow\"", 1, 0xC9A227U);
	test_color("\"color\":\"lightPink\"", 1, 0xD9659DU);
	test_color("\"color\":\"lightBrown\"", 1, 0x9A6B4FU);
	test_color("\"color\":\"lightRed\"", 1, 0xD9534FU);
	test_color("\"canEdit\":false", 0, 0U);

	error = ol_json_parse(nameless, strlen(nameless), &value);
	CHECK(error == 0);
	error = cg_calendar_read(value, 0, &calendar);
	CHECK(error == EINVAL);
	CHECK(calendar.id == NULL && calendar.name == NULL);
	mj_free(value);

	long_json = malloc(4096U);
	CHECK(long_json != NULL);
	if (long_json == NULL)
		return;
	strcpy(long_json, "{\"id\":\"");
	memset(long_json + 7, 'a', 2049U);
	strcpy(long_json + 7 + 2049, "\"}");
	error = ol_json_parse(long_json, strlen(long_json), &value);
	CHECK(error == 0);
	error = cg_calendar_read(value, 0, &calendar);
	CHECK(error == EINVAL);
	CHECK(calendar.id == NULL);
	mj_free(value);
	free(long_json);
}

/* Reads the master of a series, daily unless its fields say; removed: the text of its removed turns, or NULL. */
static struct ce_item *
test_master(
	const char *fields,
	const char *removed)
{
	const char *rule;
	const char *member;
	struct ce_item *item;
	char *json;
	size_t room;

	rule = ",\"recurrence\":{\"pattern\":{\"type\":\"daily\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}";
	if (strstr(fields, "\"recurrence\"") != NULL)
		rule = "";
	member = ",\"cancelledOccurrences\":";
	if (removed == NULL) {
		member = "";
		removed = "";
	}
	room = strlen(fields) + strlen(rule) + strlen(member) + strlen(removed) + 64U;
	json = malloc(room);
	CHECK(json != NULL);
	if (json == NULL)
		exit(2);
	(void)snprintf(json, room, "{\"id\":\"M\",\"type\":\"seriesMaster\",%s%s%s%s}", fields, rule, member, removed);
	item = test_item(json, NULL);
	free(json);

	/* Succeeded: the master. */
	return item;
}

/* The line of removed days a master gives, after its rule; NULL: none. */
static void
test_line(
	const char *fields,
	const char *removed,
	const char *line)
{
	struct ce_item *item;
	struct ce_item *read;
	int same;

	item = test_master(fields, removed);
	read = test_again(item);
	if (line == NULL) {
		CHECK(read->rule_count == 1);
	} else {
		CHECK(read->rule_count == 2);
		if (read->rule_count == 2) {
			same = test_text_same(read->rules[1], line);
			CHECK(same);
			if (same == 0)
				printf("  got %s\n", read->rules[1]);
		}
	}
	ce_item_free(item);
	ce_item_free(read);
}

/* Ten in Tokyo, eight in Tokyo, nine in New York, and a series of days. */
#define TEST_TEN "\"originalStartTimeZone\":\"Tokyo Standard Time\"," \
	"\"start\":{\"dateTime\":\"2027-01-12T01:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-12T02:00:00\",\"timeZone\":\"UTC\"}"
#define TEST_EIGHT "\"originalStartTimeZone\":\"Tokyo Standard Time\"," \
	"\"start\":{\"dateTime\":\"2027-01-04T23:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-05T00:00:00\",\"timeZone\":\"UTC\"}"
#define TEST_NEW_YORK "\"originalStartTimeZone\":\"Eastern Standard Time\"," \
	"\"start\":{\"dateTime\":\"2027-03-07T14:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-03-07T15:00:00\",\"timeZone\":\"UTC\"}"
#define TEST_DAYS "\"isAllDay\":true," \
	"\"start\":{\"dateTime\":\"2027-01-12T00:00:00\",\"timeZone\":\"UTC\"},\"end\":{\"dateTime\":\"2027-01-13T00:00:00\",\"timeZone\":\"UTC\"}"

/* The turns the master says were removed, as one line of the series. */
static void
test_removed_days(
	void)
{
	struct ce_item *item;

	/* On the clock of the series, in the order of time, each once. */
	test_line(TEST_TEN, "[\"OID.M.2027-02-09\",\"OID.M.2027-01-26\",\"OID.M.2027-02-09\"]",
		  "EXDATE:20270126T100000,20270209T100000");
	test_line(TEST_EIGHT, "[\"OID.M.2027-02-09\"]", "EXDATE:20270209T080000");
	test_line(TEST_NEW_YORK, "[\"OID.M.2027-03-07\",\"OID.M.2027-03-21\"]", "EXDATE:20270307T090000,20270321T090000");
	test_line(TEST_DAYS, "[\"OID.M.2027-01-19\"]", "EXDATE;VALUE=DATE:20270119");

	/* Entries of another shape say nothing; an id may hold dots. */
	test_line(TEST_TEN, "[\"OID.M.2027-2-9\",\"nothing\",7,null,\"OID.M.2027-01-19T10\",\"OID.M.2027/02/09\",\"2027-02-09\",\"OID.M.2027-13-02\",\"OID.M.x.2027-02-02\"]",
		  "EXDATE:20270202T100000");
	test_line(TEST_TEN, "[\"OID.M.\",\"OID.M.20270209\"]", NULL);

	/* None told, none. */
	test_line(TEST_TEN, NULL, NULL);
	test_line(TEST_TEN, "[]", NULL);
	test_line(TEST_TEN, "null", NULL);
	test_line(TEST_TEN, "\"OID.M.2027-02-09\"", NULL);

	/* A rule that cannot be told has no lines at all. */
	item = test_master(TEST_TEN ",\"recurrence\":{\"pattern\":{\"type\":\"lunar\",\"interval\":1},\"range\":{\"type\":\"noEnd\"}}",
			   "[\"OID.M.2027-02-09\"]");
	CHECK(item->partly == 1);
	CHECK(item->rule_count == 0);
	ce_item_free(item);
}

/* More removed days than a series keeps: the newest stay. */
static void
test_removed_many(
	void)
{
	const struct ce_item *items[1];
	struct ce_item *item;
	struct ce_item *read;
	struct ce_group *group;
	const char *line;
	char name[CE_NAME_ROOM];
	char *list;
	size_t used;
	size_t names;
	size_t length;
	size_t at;
	int64_t first;
	int year;
	int month;
	int day;
	int order;
	int error;

	/* 6,000 days from 1 January 2027, the last told first. */
	first = ce_days(2027, 1, 1);
	list = malloc(6000U * 24U + 3U);
	CHECK(list != NULL);
	if (list == NULL)
		exit(2);
	list[0] = '[';
	used = 1U;
	for (at = 0U; at < 6000U; at++) {
		ce_days_date(first + 5999 - (int64_t)at, &year, &month, &day);
		used += (size_t)snprintf(list + used, 24U, "%s\"OID.M.%04d-%02d-%02d\"", at == 0U ? "" : ",", year, month, day);
	}
	list[used++] = ']';
	list[used] = '\0';
	item = test_master(TEST_TEN, list);
	free(list);
	read = test_again(item);
	CHECK(read->rule_count == 2);
	if (read->rule_count == 2) {
		/* The oldest of those kept is the 1,001st day. */
		line = read->rules[1];
		ce_days_date(first + 1000, &year, &month, &day);
		(void)snprintf(name, sizeof(name), "%04d%02d%02dT100000", year, month, day);
		order = strncmp(line, "EXDATE:", 7U);
		CHECK(order == 0);
		order = strncmp(line + 7, name, strlen(name));
		CHECK(order == 0);
		ce_days_date(first + 5999, &year, &month, &day);
		(void)snprintf(name, sizeof(name), "%04d%02d%02dT100000", year, month, day);
		length = strlen(line);
		order = strcmp(line + length - strlen(name), name);
		CHECK(order == 0);
		names = 1U;
		for (at = 0U; at < length; at++) {
			if (line[at] == ',')
				names++;
		}
		CHECK(names == 5000U);
	}

	/* The group of it removes them all. */
	items[0] = read;
	group = NULL;
	error = ce_items_group(items, 1U, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->gone_count == 5000U);
		ce_group_free(group);
	}
	ce_item_free(item);
	ce_item_free(read);
}
