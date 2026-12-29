/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Microsoft Graph's recurrence as an RRULE line
 * (calendarsync/graph-rule.c) and of the small parts of a URL
 * (libonline/link.c).
 *
 * Every expected line is written by hand from RFC 5545 and Graph's
 * description of a recurrence: each pattern with each end is read, written
 * back and read again, ends by date are held to the day in zones west and
 * east of UTC, and what no line says is refused.
 */

#include "userland/desktop/calendarsync/graph-rule.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/link.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One pattern of the service: its JSON and the parts its line has after the end. */
struct test_pattern {
	const char *json;
	const char *frequency;
	const char *tail;
};

/* One end of the service: its JSON and the part of the line it gives. */
struct test_end {
	const char *json;
	const char *day_long;
	const char *timed;
};

/* The last turn a series gives. */
struct test_last {
	struct ce_time clock;
	unsigned count;
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_read(const char *json, const struct ce_zone *zone, int all_day, char *line, size_t room);
static void test_line(const char *json, const struct ce_zone *zone, int all_day, const char *expected, int line_number);
static void test_refuses(const char *json, int line_number);
static void test_combinations(void);
static void test_round(const char *json, const char *expected, int all_day);
static int test_remember(void *context, const struct ce_turn *turn);
static void test_last_turn(const char *json, const char *zone_name, const struct ce_time *start, int year, int month, int day);
static void test_zones(void);
static void test_unsupported(void);
static void test_types(void);
static void test_room(void);
static int test_write(const char *rule_value, const struct ce_time *start, int all_day, const struct ce_zone *zone, const char *zone_name, struct mj_value **recurrence);
static const char *test_member(struct mj_value *recurrence, const char *object, const char *key);
static void test_write_until(const char *rule_value, const char *zone_name, const char *expected, int line_number);
static void test_writes(void);
static void test_write_refuses(void);
static void test_link(void);

#define TEST_LINE(json, zone, all_day, expected) test_line(json, zone, all_day, expected, __LINE__)
#define TEST_REFUSES(json) test_refuses(json, __LINE__)

/* A pattern and a range that are good, for the cases that change one of them. */
#define TEST_DAILY "\"pattern\":{\"type\":\"daily\",\"interval\":1}"
#define TEST_WEEKLY "\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"monday\"]}"
#define TEST_NO_END "\"range\":{\"type\":\"noEnd\",\"startDate\":\"2026-12-08\"}"

/* The six patterns. */
static const struct test_pattern test_patterns[] = {
	{ "{\"type\":\"daily\",\"interval\":1}", "DAILY", "" },
	{ "{\"type\":\"weekly\",\"interval\":2,\"daysOfWeek\":[\"wednesday\",\"monday\"],\"firstDayOfWeek\":\"monday\"}",
	  "WEEKLY", ";INTERVAL=2;BYDAY=MO,WE" },
	{ "{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":15}", "MONTHLY", ";BYMONTHDAY=15" },
	{ "{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"index\":\"second\"}", "MONTHLY", ";BYDAY=2TU" },
	{ "{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":3,\"dayOfMonth\":5}", "YEARLY", ";BYMONTH=3;BYMONTHDAY=5" },
	{ "{\"type\":\"relativeYearly\",\"interval\":3,\"month\":11,\"daysOfWeek\":[\"friday\",\"thursday\"],\"index\":\"last\"}",
	  "YEARLY", ";INTERVAL=3;BYMONTH=11;BYDAY=TH,FR;BYSETPOS=-1" }
};

/* The three ends; 23:59:59 of 2027-06-30 in Tokyo is 14:59:59 UTC. */
static const struct test_end test_ends[] = {
	{ "{\"type\":\"noEnd\",\"startDate\":\"2026-12-08\",\"endDate\":\"0001-01-01\",\"numberOfOccurrences\":0}", "", "" },
	{ "{\"type\":\"numbered\",\"startDate\":\"2026-12-08\",\"numberOfOccurrences\":10}", ";COUNT=10", ";COUNT=10" },
	{ "{\"type\":\"endDate\",\"startDate\":\"2026-12-08\",\"endDate\":\"2027-06-30\",\"recurrenceTimeZone\":\"Tokyo Standard Time\"}",
	  ";UNTIL=20270630", ";UNTIL=20270630T145959Z" }
};

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	test_combinations();
	test_zones();
	test_unsupported();
	test_types();
	test_room();
	test_writes();
	test_write_refuses();
	test_link();

	/* Tells how the run went. */
	if (failures != 0) {
		printf("calendarsync-graph-rule: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendarsync-graph-rule: PASS\n");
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

/* Reads a recurrence from its JSON text into a line. */
static int
test_read(
	const char *json,
	const struct ce_zone *zone,
	int all_day,
	char *line,
	size_t room)
{
	struct mj_value *value;
	int error;

	/* Parses the text as the service sends it. */
	value = NULL;
	error = ol_json_parse(json, strlen(json), &value);
	CHECK(error == 0);
	if (error != 0)
		return error;

	error = cg_rule_read(value, zone, all_day, line, room);
	mj_free(value);

	/* Reports what the reader said. */
	return error;
}

/* Checks the line a recurrence gives. */
static void
test_line(
	const char *json,
	const struct ce_zone *zone,
	int all_day,
	const char *expected,
	int line_number)
{
	char line[512];
	int error;
	int same;

	line[0] = '\0';
	error = test_read(json, zone, all_day, line, sizeof(line));
	test_check(error == 0, line_number, "the recurrence is read");

	same = strcmp(line, expected);
	if (same != 0)
		printf("  got \"%s\" for \"%s\"\n", line, expected);
	test_check(same == 0, line_number, "the line is the expected one");
}

/* Checks that no line says a recurrence. */
static void
test_refuses(
	const char *json,
	int line_number)
{
	char line[512];
	int error;

	line[0] = '\0';
	error = test_read(json, ce_zone_utc(), 0, line, sizeof(line));
	if (error != ENOTSUP)
		printf("  got %d \"%s\" for %s\n", error, line, json);
	test_check(error == ENOTSUP, line_number, "the recurrence is refused");
}

/* Reads each pattern with each end, day-long and timed, writes it back and reads it again. */
static void
test_combinations(
	void)
{
	char json[768];
	char expected[256];
	size_t pattern;
	size_t end;
	int all_day;
	const char *part;

	/* Every pattern with every end, first timed, then day-long. */
	for (pattern = 0; pattern < sizeof(test_patterns) / sizeof(test_patterns[0]); pattern++) {
		for (end = 0; end < sizeof(test_ends) / sizeof(test_ends[0]); end++) {
			for (all_day = 0; all_day < 2; all_day++) {
				snprintf(json, sizeof(json), "{\"pattern\":%s,\"range\":%s}", test_patterns[pattern].json, test_ends[end].json);
				part = test_ends[end].timed;
				if (all_day != 0)
					part = test_ends[end].day_long;
				snprintf(expected, sizeof(expected), "RRULE:FREQ=%s%s%s", test_patterns[pattern].frequency, part, test_patterns[pattern].tail);
				test_round(json, expected, all_day);
			}
		}
	}

	/* The example of a meeting on the second Tuesday. */
	TEST_LINE("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"index\":\"second\"},"
		  "\"range\":{\"type\":\"endDate\",\"startDate\":\"2026-12-08\",\"endDate\":\"2027-06-30\",\"recurrenceTimeZone\":\"Tokyo Standard Time\"}}",
		  ce_zone_named("Asia/Tokyo"), 0, "RRULE:FREQ=MONTHLY;UNTIL=20270630T145959Z;BYDAY=2TU");

	/* A week that starts on Sunday when the service does not say. */
	TEST_LINE("{" TEST_WEEKLY "," TEST_NO_END "}", ce_zone_utc(), 0, "RRULE:FREQ=WEEKLY;WKST=SU;BYDAY=MO");

	/* A week of two days in order of the week; a day named twice is said once. */
	TEST_LINE("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"saturday\",\"sunday\",\"saturday\"],\"firstDayOfWeek\":\"saturday\"}," TEST_NO_END "}",
		  ce_zone_utc(), 0, "RRULE:FREQ=WEEKLY;WKST=SA;BYDAY=SU,SA");

	/* The index is the first when the service does not say. */
	TEST_LINE("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"friday\"]}," TEST_NO_END "}",
		  ce_zone_utc(), 0, "RRULE:FREQ=MONTHLY;BYDAY=1FR");
	TEST_LINE("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"friday\"],\"index\":\"fourth\"}," TEST_NO_END "}",
		  ce_zone_utc(), 0, "RRULE:FREQ=MONTHLY;BYDAY=4FR");
	TEST_LINE("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"friday\"],\"index\":\"third\"}," TEST_NO_END "}",
		  ce_zone_utc(), 0, "RRULE:FREQ=MONTHLY;BYDAY=3FR");

	/* The largest numbers that are kept. */
	TEST_LINE("{\"pattern\":{\"type\":\"daily\",\"interval\":999},\"range\":{\"type\":\"numbered\",\"numberOfOccurrences\":9999}}",
		  ce_zone_utc(), 0, "RRULE:FREQ=DAILY;COUNT=9999;INTERVAL=999");
	TEST_LINE("{\"pattern\":{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":31}," TEST_NO_END "}",
		  ce_zone_utc(), 0, "RRULE:FREQ=MONTHLY;BYMONTHDAY=31");
}

/* Reads a recurrence, writes the line back and reads it once more. */
static void
test_round(
	const char *json,
	const char *expected,
	int all_day)
{
	const struct ce_zone *zone;
	const char *zone_name;
	struct mj_value *written;
	struct ce_time start;
	struct ce_rule rule;
	char line[512];
	char again[512];
	char *text;
	int error;
	int same;

	zone = ce_zone_named("Asia/Tokyo");
	zone_name = "Tokyo Standard Time";
	if (all_day != 0) {
		zone = NULL;
		zone_name = NULL;
	}

	memset(&start, 0, sizeof(start));
	start.year = 2026;
	start.month = 12;
	start.day = 8;
	if (all_day == 0)
		start.hour = 10;

	/* Reads the service's recurrence. */
	line[0] = '\0';
	error = test_read(json, zone, all_day, line, sizeof(line));
	CHECK(error == 0);
	same = strcmp(line, expected);
	if (same != 0)
		printf("  got \"%s\" for \"%s\"\n", line, expected);
	CHECK(same == 0);
	if (same != 0)
		return;

	/* Writes the rule back as the service takes it. */
	error = ce_rule_read(line + 6, &start, all_day, &rule);
	CHECK(error == 0);
	CHECK(rule.strange == 0);
	written = NULL;
	error = cg_rule_write(&rule, &start, all_day, zone, zone_name, &written);
	CHECK(error == 0);
	if (error != 0)
		return;

	/* The written recurrence reads to the same line. */
	text = NULL;
	error = ol_json_write(written, &text, NULL);
	CHECK(error == 0);
	mj_free(written);
	if (error != 0)
		return;
	again[0] = '\0';
	error = test_read(text, zone, all_day, again, sizeof(again));
	CHECK(error == 0);
	same = strcmp(again, expected);
	if (same != 0)
		printf("  got \"%s\" back from %s\n", again, text);
	CHECK(same == 0);
	free(text);
}

/* Keeps the clock of the last turn given. */
static int
test_remember(
	void *context,
	const struct ce_turn *turn)
{
	struct test_last *last;

	last = context;
	last->clock = turn->clock;
	last->count++;

	/* Goes on to the next turn. */
	return 0;
}

/* Spreads the line of a recurrence and checks the day of the last turn. */
static void
test_last_turn(
	const char *json,
	const char *zone_name,
	const struct ce_time *start,
	int year,
	int month,
	int day)
{
	const struct ce_zone *zone;
	struct ce_repeat repeat;
	struct ce_rule rule;
	struct test_last last;
	char line[512];
	int error;

	zone = ce_zone_named(zone_name);
	CHECK(zone != NULL);
	error = test_read(json, zone, 0, line, sizeof(line));
	CHECK(error == 0);
	if (error != 0)
		return;
	error = ce_rule_read(line + 6, start, 0, &rule);
	CHECK(error == 0);

	memset(&repeat, 0, sizeof(repeat));
	repeat.start = *start;
	repeat.zone = zone;
	repeat.rules = &rule;
	repeat.rule_count = 1;

	/* Gives every turn of two years around the start. */
	memset(&last, 0, sizeof(last));
	error = ce_repeat_each(&repeat, ce_days(2026, 1, 1) * 86400, ce_days(2029, 1, 1) * 86400, NULL, test_remember, &last, NULL);
	CHECK(error == 0);
	CHECK(last.count > 0);
	CHECK(last.clock.year == year);
	CHECK(last.clock.month == month);
	CHECK(last.clock.day == day);
}

/* Holds an end by date to its day, west and east of UTC and at the edges of summer time. */
static void
test_zones(
	void)
{
	struct ce_time start;
	const char *spring;
	const char *autumn;
	const char *tokyo;

	/* New York changes to summer time on 2027-03-14 and back on 2027-11-07. */
	spring = "{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-03-14\",\"recurrenceTimeZone\":\"Eastern Standard Time\"}}";
	autumn = "{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-11-07\",\"recurrenceTimeZone\":\"Eastern Standard Time\"}}";
	tokyo = "{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-06-30\",\"recurrenceTimeZone\":\"Tokyo Standard Time\"}}";

	TEST_LINE(spring, ce_zone_named("America/New_York"), 0, "RRULE:FREQ=DAILY;UNTIL=20270315T035959Z");
	TEST_LINE(autumn, ce_zone_named("America/New_York"), 0, "RRULE:FREQ=DAILY;UNTIL=20271108T045959Z");

	memset(&start, 0, sizeof(start));
	start.year = 2027;
	start.month = 3;
	start.day = 1;
	start.hour = 23;
	start.minute = 30;
	test_last_turn(spring, "America/New_York", &start, 2027, 3, 14);

	start.month = 11;
	test_last_turn(autumn, "America/New_York", &start, 2027, 11, 7);

	start.month = 6;
	start.hour = 0;
	test_last_turn(tokyo, "Asia/Tokyo", &start, 2027, 6, 30);

	/* A zone nobody knows is the event's; none at all is UTC. */
	TEST_LINE("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-03-14\",\"recurrenceTimeZone\":\"Nowhere Standard Time\"}}",
		  ce_zone_named("America/New_York"), 0, "RRULE:FREQ=DAILY;UNTIL=20270315T035959Z");
	TEST_LINE("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-03-14\"}}",
		  ce_zone_named("America/New_York"), 0, "RRULE:FREQ=DAILY;UNTIL=20270315T035959Z");
	TEST_LINE("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-03-14\"}}",
		  NULL, 0, "RRULE:FREQ=DAILY;UNTIL=20270314T235959Z");

	/* The range's zone comes before the event's. */
	TEST_LINE(tokyo, ce_zone_named("America/New_York"), 0, "RRULE:FREQ=DAILY;UNTIL=20270630T145959Z");
}

/* Refuses what no line says. */
static void
test_unsupported(
	void)
{
	/* Types that are not known, and what is missing. */
	TEST_REFUSES("{\"pattern\":{\"type\":\"hourly\",\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"sometimes\"}}");
	TEST_REFUSES("{" TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY "}");
	TEST_REFUSES("{\"pattern\":{\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{}}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"daily\"}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[]}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteMonthly\",\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteYearly\",\"interval\":1,\"dayOfMonth\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"relativeYearly\",\"interval\":1,\"daysOfWeek\":[\"monday\"]}," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"numbered\"}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\"}}");

	/* Numbers and words out of their range. */
	TEST_REFUSES("{\"pattern\":{\"type\":\"daily\",\"interval\":0}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"daily\",\"interval\":1000}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":0}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":32}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":13,\"dayOfMonth\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":0,\"dayOfMonth\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"funday\"]}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"monday\"],\"index\":\"fifth\"}," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"numbered\",\"numberOfOccurrences\":0}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"numbered\",\"numberOfOccurrences\":10000}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-02-30\"}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"20270630\"}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-6-30\"}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-06-30T00:00\"}}");
}

/* Refuses values of the wrong JSON type. */
static void
test_types(
	void)
{
	TEST_REFUSES("{\"pattern\":{\"type\":\"daily\",\"interval\":\"2\"}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"daily\",\"interval\":1.5}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":{\"a\":\"monday\"}}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":\"monday\"}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[1]}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"monday\"],\"firstDayOfWeek\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteMonthly\",\"interval\":1,\"dayOfMonth\":\"15\"}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":\"3\",\"dayOfMonth\":1}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":\"relativeMonthly\",\"interval\":1,\"daysOfWeek\":[\"monday\"],\"index\":2}," TEST_NO_END "}");
	TEST_REFUSES("{\"pattern\":{\"type\":5,\"interval\":1}," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"numbered\",\"numberOfOccurrences\":\"10\"}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":20270630}}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":{\"type\":\"endDate\",\"endDate\":\"2027-06-30\",\"recurrenceTimeZone\":5}}");
	TEST_REFUSES("{\"pattern\":[]," TEST_NO_END "}");
	TEST_REFUSES("{" TEST_DAILY ",\"range\":\"noEnd\"}");
	TEST_REFUSES("[]");
}

/* Says EMSGSIZE when the line does not fit. */
static void
test_room(
	void)
{
	const char *json;
	char line[64];
	size_t length;
	int error;

	json = "{" TEST_DAILY "," TEST_NO_END "}";
	length = strlen("RRULE:FREQ=DAILY");

	error = test_read(json, ce_zone_utc(), 0, line, length + 1U);
	CHECK(error == 0);
	error = test_read(json, ce_zone_utc(), 0, line, length);
	CHECK(error == EMSGSIZE);
	error = test_read(json, ce_zone_utc(), 0, line, 7U);
	CHECK(error == EMSGSIZE);
	error = test_read(json, ce_zone_utc(), 0, line, 3U);
	CHECK(error == EMSGSIZE);
	error = test_read(json, ce_zone_utc(), 0, line, 0U);
	CHECK(error == EMSGSIZE);
}

/* Writes a rule given as an RRULE value. */
static int
test_write(
	const char *rule_value,
	const struct ce_time *start,
	int all_day,
	const struct ce_zone *zone,
	const char *zone_name,
	struct mj_value **recurrence)
{
	struct ce_rule rule;
	int error;

	error = ce_rule_read(rule_value, start, all_day, &rule);
	CHECK(error == 0);
	*recurrence = NULL;
	error = cg_rule_write(&rule, start, all_day, zone, zone_name, recurrence);

	/* Reports what the writer said. */
	return error;
}

/* Gives a string member of the pattern or the range, or "" when there is none. */
static const char *
test_member(
	struct mj_value *recurrence,
	const char *object,
	const char *key)
{
	struct mj_value *part;
	struct mj_value *value;

	part = ol_json_object(recurrence, object);
	if (part == NULL)
		return "";
	value = mj_get(part, key);
	if (value == NULL || value->text == NULL)
		return "";

	/* Succeeded: the member's text. */
	return value->text;
}

/* Checks the last day written for a weekly rule that ends at a time. */
static void
test_write_until(
	const char *rule_value,
	const char *zone_name,
	const char *expected,
	int line_number)
{
	const struct ce_zone *zone;
	struct mj_value *written;
	struct ce_time start;
	const char *end_date;
	int error;
	int same;

	zone = ce_zone_of_windows(zone_name);
	CHECK(zone != NULL);
	memset(&start, 0, sizeof(start));
	start.year = 2027;
	start.month = 1;
	start.day = 4;
	start.hour = 10;

	error = test_write(rule_value, &start, 0, zone, zone_name, &written);
	test_check(error == 0, line_number, "the rule is written");
	if (error != 0)
		return;

	end_date = test_member(written, "range", "endDate");
	same = strcmp(end_date, expected);
	if (same != 0)
		printf("  got \"%s\" for \"%s\"\n", end_date, expected);
	test_check(same == 0, line_number, "the last day is the expected one");
	mj_free(written);
}

/* Writes ends, and the days a rule takes from its start. */
static void
test_writes(
	void)
{
	struct mj_value *written;
	struct mj_value *days;
	struct ce_time start;
	int error;
	int same;

	/* 00:59:59 UTC is 09:59:59 in Tokyo, before the 10:00 start: the day before is the last. */
	test_write_until("FREQ=WEEKLY;UNTIL=20270630T005959Z;BYDAY=MO", "Tokyo Standard Time", "2027-06-29", __LINE__);
	test_write_until("FREQ=WEEKLY;UNTIL=20270630T010000Z;BYDAY=MO", "Tokyo Standard Time", "2027-06-30", __LINE__);
	test_write_until("FREQ=WEEKLY;UNTIL=20270630T020000Z;BYDAY=MO", "Tokyo Standard Time", "2027-06-30", __LINE__);
	test_write_until("FREQ=WEEKLY;UNTIL=20270701T035959Z;BYDAY=MO", "Eastern Standard Time", "2027-06-30", __LINE__);
	test_write_until("FREQ=WEEKLY;UNTIL=20270630T095959;BYDAY=MO", "Tokyo Standard Time", "2027-06-29", __LINE__);
	test_write_until("FREQ=WEEKLY;UNTIL=20270630;BYDAY=MO", "Tokyo Standard Time", "2027-06-30", __LINE__);

	/* 2027-01-04 is a Monday. */
	memset(&start, 0, sizeof(start));
	start.year = 2027;
	start.month = 1;
	start.day = 4;
	start.hour = 10;

	error = test_write("FREQ=WEEKLY", &start, 0, ce_zone_named("Asia/Tokyo"), "Tokyo Standard Time", &written);
	CHECK(error == 0);
	if (error == 0) {
		same = strcmp(test_member(written, "pattern", "type"), "weekly");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "firstDayOfWeek"), "monday");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "interval"), "1");
		CHECK(same == 0);
		days = ol_json_array(ol_json_object(written, "pattern"), "daysOfWeek");
		CHECK(days != NULL && days->child != NULL && days->child->next == NULL);
		if (days != NULL && days->child != NULL) {
			same = strcmp(days->child->text, "monday");
			CHECK(same == 0);
		}

		same = strcmp(test_member(written, "range", "type"), "noEnd");
		CHECK(same == 0);
		same = strcmp(test_member(written, "range", "startDate"), "2027-01-04");
		CHECK(same == 0);
		same = strcmp(test_member(written, "range", "recurrenceTimeZone"), "Tokyo Standard Time");
		CHECK(same == 0);
		CHECK(mj_get(ol_json_object(written, "range"), "endDate") == NULL);
		mj_free(written);
	}

	error = test_write("FREQ=MONTHLY", &start, 0, ce_zone_utc(), "UTC", &written);
	CHECK(error == 0);
	if (error == 0) {
		same = strcmp(test_member(written, "pattern", "type"), "absoluteMonthly");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "dayOfMonth"), "4");
		CHECK(same == 0);
		mj_free(written);
	}

	/* A day-long series says no zone. */
	start.hour = 0;
	error = test_write("FREQ=YEARLY;COUNT=3", &start, 1, NULL, NULL, &written);
	CHECK(error == 0);
	if (error == 0) {
		same = strcmp(test_member(written, "pattern", "type"), "absoluteYearly");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "month"), "1");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "dayOfMonth"), "4");
		CHECK(same == 0);
		same = strcmp(test_member(written, "range", "type"), "numbered");
		CHECK(same == 0);
		same = strcmp(test_member(written, "range", "numberOfOccurrences"), "3");
		CHECK(same == 0);
		CHECK(mj_get(ol_json_object(written, "range"), "recurrenceTimeZone") == NULL);
		mj_free(written);
	}

	/* One weekday picked by BYSETPOS is a relative month too. */
	error = test_write("FREQ=MONTHLY;BYDAY=MO;BYSETPOS=2", &start, 1, NULL, NULL, &written);
	CHECK(error == 0);
	if (error == 0) {
		same = strcmp(test_member(written, "pattern", "type"), "relativeMonthly");
		CHECK(same == 0);
		same = strcmp(test_member(written, "pattern", "index"), "second");
		CHECK(same == 0);
		mj_free(written);
	}
}

/* Refuses rules none of the six patterns says. */
static void
test_write_refuses(
	void)
{
	static const char *const rules[] = {
		"FREQ=YEARLY;BYWEEKNO=20", "FREQ=YEARLY;BYYEARDAY=100", "FREQ=MONTHLY;BYMONTHDAY=-1",
		"FREQ=YEARLY;BYMONTH=1,2", "FREQ=MONTHLY;BYMONTHDAY=1,15", "FREQ=MONTHLY;BYDAY=5TU",
		"FREQ=HOURLY", "FREQ=DAILY;BYDAY=MO", "FREQ=DAILY;BYMONTH=1", "FREQ=WEEKLY;BYMONTH=1",
		"FREQ=WEEKLY;BYDAY=MO,TU;BYSETPOS=1", "FREQ=MONTHLY;BYDAY=MO", "FREQ=MONTHLY;BYDAY=1MO,2TU",
		"FREQ=MONTHLY;BYDAY=MO;BYSETPOS=5", "FREQ=MONTHLY;BYDAY=MO;BYSETPOS=1,2", "FREQ=MONTHLY;BYDAY=1MO;BYSETPOS=1",
		"FREQ=MONTHLY;BYMONTH=3", "FREQ=MONTHLY;BYDAY=MO;BYMONTHDAY=1;BYSETPOS=1", "FREQ=YEARLY;BYDAY=2TU",
		"FREQ=YEARLY;BYMONTHDAY=15", "FREQ=DAILY;INTERVAL=1000", "FREQ=DAILY;COUNT=10000"
	};
	struct mj_value *written;
	struct ce_time start;
	size_t i;
	int error;

	memset(&start, 0, sizeof(start));
	start.year = 2027;
	start.month = 1;
	start.day = 4;
	start.hour = 10;

	/* Each rule alone is refused and leaves nothing behind. */
	for (i = 0; i < sizeof(rules) / sizeof(rules[0]); i++) {
		error = test_write(rules[i], &start, 0, ce_zone_utc(), "UTC", &written);
		if (error != ENOTSUP)
			printf("  got %d for %s\n", error, rules[i]);
		CHECK(error == ENOTSUP);
		CHECK(written == NULL);
	}
}

/* Encodes text for a URL and tells whether a link stays on the same server. */
static void
test_link(
	void)
{
	static const char *const same_links[] = {
		"https://127.0.0.1:4433/v1.0/me/events?$skip=10", "https://127.0.0.1:4433?x=1"
	};
	static const char *const other_links[] = {
		"http://127.0.0.1:4433/x", "https://127.0.0.1:4434/x", "https://127.0.0.1:443/x",
		"https://127.0.0.1:4433.evil/x", "https://127.0.0.1:4433@evil/x", "https://127.0.0.1:4433/a b",
		"https://127.0.0.1:4433/a\tb", "https://127.0.0.1:4433/\x80", "https://127.0.0.1:4433",
		"https://127.0.0.1:4433#x", "/v1.0/me", ""
	};
	const char *base;
	char encoded[64];
	char *long_link;
	size_t prefix;
	size_t i;
	int error;
	int same;

	base = "https://127.0.0.1:4433/v1.0";

	error = ol_link_encode("a b/\xc3\xa9%", encoded, sizeof(encoded));
	CHECK(error == 0);
	same = strcmp(encoded, "a%20b%2F%C3%A9%25");
	CHECK(same == 0);
	error = ol_link_encode("AZaz09-._~", encoded, sizeof(encoded));
	CHECK(error == 0);
	same = strcmp(encoded, "AZaz09-._~");
	CHECK(same == 0);
	error = ol_link_encode("a b/\xc3\xa9%", encoded, 5U);
	CHECK(error == EMSGSIZE);
	error = ol_link_encode("", encoded, 1U);
	CHECK(error == 0 && encoded[0] == '\0');
	error = ol_link_encode("", encoded, 0U);
	CHECK(error == EMSGSIZE);

	/* Links that stay on the server. */
	for (i = 0; i < sizeof(same_links) / sizeof(same_links[0]); i++)
		CHECK(ol_link_same_server(same_links[i], base) == 1);

	/* Links that do not, or cannot be asked. */
	for (i = 0; i < sizeof(other_links) / sizeof(other_links[0]); i++)
		CHECK(ol_link_same_server(other_links[i], base) == 0);

	CHECK(ol_link_same_server("https://127.0.0.1:4433/x", "no-scheme") == 0);
	CHECK(ol_link_same_server("https:///x", "https://") == 0);

	/* A link of 16 KiB is asked; one byte more, or 17,000, is not. */
	long_link = malloc(20000U);
	CHECK(long_link != NULL);
	if (long_link == NULL)
		return;
	prefix = strlen("https://127.0.0.1:4433/");
	memset(long_link, 'a', 20000U);
	memcpy(long_link, "https://127.0.0.1:4433/", prefix);
	long_link[16384] = '\0';
	CHECK(ol_link_same_server(long_link, base) == 1);
	long_link[16384] = 'a';
	long_link[16385] = '\0';
	CHECK(ol_link_same_server(long_link, base) == 0);
	long_link[16385] = 'a';
	long_link[17000] = '\0';
	CHECK(ol_link_same_server(long_link, base) == 0);
	free(long_link);
}
