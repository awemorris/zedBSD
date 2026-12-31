/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the series put together from accounts' items
 * (core/item-group.c).
 *
 * Items are read from their records, put together, and the turns of the group
 * are listed with ce_group_each and compared with the moments and titles
 * worked out by hand.
 */

#include "userland/desktop/calendar/core/item.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The range the turns are listed over. */
#define TEST_FROM 1798000000LL
#define TEST_TO 1809000000LL

/* The most items a case takes, and the most turns it keeps. */
#define TEST_ITEM_MAX 8
#define TEST_HIT_MAX 16

/* 10:00 on 5, 20 January and 2 February 2027 in Tokyo (15:00 on the 20th). */
#define TEST_JAN_05 1799110800LL
#define TEST_JAN_20 1800424800LL
#define TEST_FEB_02 1801530000LL

/* 10:00 on 5 and 12 January 2027 at +05:30. */
#define TEST_OFFICE_05 1799123400LL
#define TEST_OFFICE_12 1799728200LL

/* The turns a group showed, in order. */
struct test_hits {
	size_t count;
	int64_t instant[TEST_HIT_MAX];
	char name[TEST_HIT_MAX][CE_NAME_ROOM];
	char title[TEST_HIT_MAX][32];
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/* A time of Tokyo as the record writes it. */
#define TOKYO(clock) "{\"t\":\"" clock "\",\"z\":\"Asia/Tokyo\"}"

/* The beginning of a record of the series and of its turns. */
#define SERIES "{\"v\":1,\"kind\":\"series\",\"id\":\"s1\",\"uid\":\"u1\",\"title\":\"Standup\",\"can\":[\"change\",\"delete\"]," \
	"\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000")
#define CHANGE(id, original, title, start, end) "{\"v\":1,\"kind\":\"change\",\"id\":\"" id "\",\"series\":\"i/x/s1\",\"original\":\"" original "\"," \
	"\"title\":\"" title "\",\"start\":" TOKYO(start) ",\"end\":" TOKYO(end) "}"
#define GONE(id, original) "{\"v\":1,\"kind\":\"gone\",\"id\":\"" id "\",\"series\":\"i/x/s1\",\"original\":\"" original "\"}"
#define TURN(id, original, end) "{\"v\":1,\"kind\":\"turn\",\"id\":\"" id "\",\"series\":\"i/x/s1\",\"original\":\"" original "\"," \
	"\"start\":" TOKYO(original) ",\"end\":" TOKYO(end) "}"

/* The zone of the office, which only the record defines. */
#define OFFICE_ZONES "\"zones\":\"BEGIN:VTIMEZONE\\r\\nTZID:Office Time\\r\\nBEGIN:STANDARD\\r\\nDTSTART:19700101T000000\\r\\n" \
	"TZOFFSETFROM:+0530\\r\\nTZOFFSETTO:+0530\\r\\nEND:STANDARD\\r\\nEND:VTIMEZONE\\r\\n\""
#define OFFICE_SERIES "{\"v\":1,\"kind\":\"series\",\"id\":\"s2\",\"can\":[\"change\"]," \
	"\"start\":{\"t\":\"20270105T043000\",\"z\":\"Office Time\",\"u\":1799123400}," \
	"\"end\":{\"t\":\"20270105T053000\",\"z\":\"Office Time\",\"u\":1799127000}," \
	"\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=2\"]"
#define OFFICE_TURN(id, original, start, seconds) "{\"v\":1,\"kind\":\"turn\",\"id\":\"" id "\",\"series\":\"i/x/s2\",\"original\":\"" original "\"," \
	"\"start\":{\"t\":\"" start "\",\"z\":\"Office Time\",\"u\":" seconds "}}"

static void test_check(int ok, int line, const char *text);
static int test_make(const char *const *texts, size_t count, struct ce_group **group);
static void test_list(const struct ce_group *group, struct test_hits *hits);
static int test_hit(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_example(void);
static void test_one(void);
static void test_spread(void);
static void test_removed_days(void);
static void test_names(void);
static void test_without_master(void);
static void test_strange(void);
static void test_own_zone(void);
static void test_raw(void);
static void test_many_turns(void);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_example();
	test_one();
	test_spread();
	test_removed_days();
	test_names();
	test_without_master();
	test_strange();
	test_own_zone();
	test_raw();
	test_many_turns();

	/* Reports the failures. */
	if (failures != 0) {
		printf("calendar-item-group: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-item-group: PASS\n");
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

/*
 * Reads the records, puts them together and frees the items, checking that
 * putting them together did not change them.
 */
static int
test_make(
	const char *const *texts,
	size_t count,
	struct ce_group **group)
{
	struct ce_item *items[TEST_ITEM_MAX];
	const struct ce_item *given[TEST_ITEM_MAX];
	char *before[TEST_ITEM_MAX];
	char *after;
	size_t length;
	size_t at;
	int order;
	int error;
	int result;

	/* Reads the records and writes each down as it is. */
	for (at = 0; at < count; at++) {
		items[at] = NULL;
		before[at] = NULL;
		error = ce_item_read(texts[at], strlen(texts[at]), &items[at]);
		CHECK(error == 0);
		if (error != 0)
			return error;
		given[at] = items[at];
		error = ce_item_write(items[at], &before[at], &length);
		CHECK(error == 0);
	}

	result = ce_items_group(given, count, group);

	/* The items are as they were, and may go. */
	for (at = 0; at < count; at++) {
		after = NULL;
		error = ce_item_write(items[at], &after, &length);
		CHECK(error == 0);
		if (after != NULL && before[at] != NULL) {
			order = strcmp(before[at], after);
			CHECK(order == 0);
		}
		free(after);
		free(before[at]);
		ce_item_free(items[at]);
	}

	/* Succeeded: reports what putting them together gave. */
	return result;
}

/* Lists the turns of a group over the range. */
static void
test_list(
	const struct ce_group *group,
	struct test_hits *hits)
{
	unsigned partly;
	int error;

	memset(hits, 0, sizeof(*hits));
	error = ce_group_each(group, TEST_FROM, TEST_TO, ce_zone_utc(), test_hit, hits, &partly);
	CHECK(error == 0);
}

/* Keeps one turn that the walk gave. */
static int
test_hit(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_hits *hits;
	const char *title;

	(void)end;
	hits = context;
	title = event->title;
	if (title == NULL)
		title = "";

	/* Counts the turns past the room without keeping them. */
	if (hits->count < TEST_HIT_MAX) {
		hits->instant[hits->count] = turn->instant;
		memcpy(hits->name[hits->count], turn->name, CE_NAME_ROOM);
		snprintf(hits->title[hits->count], sizeof(hits->title[0]), "%s", title);
	}
	hits->count++;

	/* Succeeded: the walk goes on. */
	return 0;
}

/* The series of the description: a moved turn and two that are gone. */
static void
test_example(void)
{
	static const char *const forward[] = {
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\",\"EXDATE;TZID=Asia/Tokyo:20270112T100000\"]}",
		CHANGE("c1", "20270119T100000", "Moved", "20270120T150000", "20270120T160000"),
		GONE("g1", "20270126T100000")
	};
	static const char *const backward[] = {
		GONE("g1", "20270126T100000"),
		CHANGE("c1", "20270119T100000", "Moved", "20270120T150000", "20270120T160000"),
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\",\"EXDATE;TZID=Asia/Tokyo:20270112T100000\"]}"
	};
	const char *const *orders[2];
	struct ce_group *group;
	struct test_hits hits;
	size_t order;
	int error;

	orders[0] = forward;
	orders[1] = backward;

	/* The order of the items does not matter. */
	for (order = 0; order < 2; order++) {
		group = NULL;
		error = test_make(orders[order], 3, &group);
		CHECK(error == 0);
		if (error != 0)
			continue;
		CHECK(group->gone_count == 2);
		CHECK(group->change_count == 1);
		CHECK(group->rule_count == 1);
		CHECK(group->partly == 0);
		CHECK(group->spread == 0);
		CHECK(group->master->can == (CE_CAN_CHANGE | CE_CAN_DELETE));
		test_list(group, &hits);
		CHECK(hits.count == 3);
		if (hits.count == 3) {
			CHECK(hits.instant[0] == TEST_JAN_05);
			CHECK(strcmp(hits.title[0], "Standup") == 0);
			CHECK(hits.instant[1] == TEST_JAN_20);
			CHECK(strcmp(hits.title[1], "Moved") == 0);
			CHECK(hits.instant[2] == TEST_FEB_02);
			CHECK(strcmp(hits.title[2], "Standup") == 0);
		}
		ce_group_free(group);
	}
}

/* A single event, and a whole-day series. */
static void
test_one(void)
{
	static const char *const one[] = {
		"{\"v\":1,\"kind\":\"one\",\"id\":\"o1\",\"title\":\"Trip\",\"can\":[\"change\",\"when\"],\"start\":" TOKYO("20270105T100000") "}"
	};
	static const char *const days[] = {
		"{\"v\":1,\"kind\":\"series\",\"id\":\"d1\",\"start\":{\"t\":\"20270105\"},\"end\":{\"t\":\"20270106\"},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=3\",\"EXDATE;VALUE=DATE:20270112\"]}"
	};
	struct ce_group *group;
	struct test_hits hits;
	int error;

	group = NULL;
	error = test_make(one, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->rule_count == 0);
		CHECK(group->spread == 0);
		CHECK(group->partly == 0);
		CHECK(group->master->can == (CE_CAN_CHANGE | CE_CAN_WHEN));
		test_list(group, &hits);
		CHECK(hits.count == 1);
		CHECK(hits.instant[0] == TEST_JAN_05);
		ce_group_free(group);
	}

	group = NULL;
	error = test_make(days, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->gone_count == 1);
		test_list(group, &hits);
		CHECK(hits.count == 2);
		if (hits.count == 2) {
			CHECK(strcmp(hits.name[0], "20270105") == 0);
			CHECK(strcmp(hits.name[1], "20270119") == 0);
		}
		ce_group_free(group);
	}
}

/* The turns a service spread. */
static void
test_spread(void)
{
	static const char *const spread[] = {
		SERIES ",\"turns\":1,\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\"]}",
		TURN("t1", "20270105T100000", "20270105T110000"),
		TURN("t2", "20270112T100000", "20270112T110000"),
		TURN("t3", "20270119T100000", "20270119T110000"),
		CHANGE("c1", "20270112T100000", "Moved", "20270112T100000", "20270112T110000"),
		GONE("g1", "20270119T100000")
	};
	static const char *const walked[] = {
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\"]}",
		TURN("t1", "20270105T100000", "20270105T110000"),
		TURN("t2", "20270112T100000", "20270112T110000"),
		TURN("t3", "20270119T100000", "20270119T110000"),
		CHANGE("c1", "20270112T100000", "Moved", "20270112T100000", "20270112T110000"),
		GONE("g1", "20270119T100000")
	};
	static const char *const empty[] = {
		SERIES ",\"turns\":1,\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\"]}"
	};
	struct ce_group *group;
	struct test_hits hits;
	int error;

	/* Spread: the one turn left and the changed one. */
	group = NULL;
	error = test_make(spread, 6, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->spread == 1);
		CHECK(group->turn_count == 1);
		CHECK(group->change_count == 1);
		CHECK(group->rule_count == 1);
		if (group->turn_count == 1)
			CHECK(strcmp(group->turns[0]->title, "Standup") == 0);
		CHECK(group->master->can == (CE_CAN_CHANGE | CE_CAN_DELETE));
		test_list(group, &hits);
		CHECK(hits.count == 2);
		if (hits.count == 2) {
			CHECK(strcmp(hits.name[0], "20270105T100000") == 0);
			CHECK(strcmp(hits.title[1], "Moved") == 0);
		}
		ce_group_free(group);
	}

	/* Not spread: the turns left over are not used, the rules are walked. */
	group = NULL;
	error = test_make(walked, 6, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->spread == 0);
		CHECK(group->turn_count == 0);
		test_list(group, &hits);
		CHECK(hits.count == 4);
		if (hits.count == 4) {
			CHECK(strcmp(hits.name[0], "20270105T100000") == 0);
			CHECK(strcmp(hits.name[1], "20270112T100000") == 0);
			CHECK(strcmp(hits.title[1], "Moved") == 0);
			CHECK(strcmp(hits.name[2], "20270126T100000") == 0);
			CHECK(strcmp(hits.name[3], "20270202T100000") == 0);
		}
		ce_group_free(group);
	}

	/* Spread, with no turn arrived yet. */
	group = NULL;
	error = test_make(empty, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->spread == 1);
		CHECK(group->master->can == (CE_CAN_CHANGE | CE_CAN_DELETE));
		CHECK(group->partly == 0);
		test_list(group, &hits);
		CHECK(hits.count == 0);
		ce_group_free(group);
	}
}

/* Removed days named by the lines of the rule, beside turns that are there. */
static void
test_removed_days(
	void)
{
#define REMOVED_DAYS "\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\"," \
	"\"EXDATE:20270112T100000,20270119T100000,20270126T100000,20270202T100000\"]}"
	static const char *const spread[] = {
		SERIES ",\"turns\":1," REMOVED_DAYS,
		TURN("t1", "20270105T100000", "20270105T110000"),
		TURN("t2", "20270112T100000", "20270112T110000"),
		CHANGE("c1", "20270119T100000", "Moved", "20270119T100000", "20270119T110000"),
		TURN("t3", "20270126T100000", "20270126T110000"),
		GONE("g1", "20270126T100000")
	};
	static const char *const walked[] = {
		SERIES "," REMOVED_DAYS,
		TURN("t1", "20270105T100000", "20270105T110000"),
		TURN("t2", "20270112T100000", "20270112T110000"),
		CHANGE("c1", "20270119T100000", "Moved", "20270119T100000", "20270119T110000")
	};
	static const char *const days[] = {
		"{\"v\":1,\"kind\":\"series\",\"id\":\"s1\",\"uid\":\"u1\",\"title\":\"Cleaning\","
		"\"start\":{\"t\":\"20270105\"},\"end\":{\"t\":\"20270106\"},\"turns\":1,"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=5\",\"EXDATE;VALUE=DATE:20270112,20270119\"]}",
		"{\"v\":1,\"kind\":\"turn\",\"id\":\"t2\",\"series\":\"i/x/s1\",\"original\":\"20270119\","
		"\"start\":{\"t\":\"20270119\"},\"end\":{\"t\":\"20270120\"}}"
	};
	struct ce_group *group;
	struct test_hits hits;
	int error;

	/* Spread: a turn that is there holds over the line; one removed by itself does not come back. */
	group = NULL;
	error = test_make(spread, 6, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->gone_count == 2);
		if (group->gone_count == 2) {
			CHECK(strcmp(group->gone[0], "20270202T100000") == 0);
			CHECK(strcmp(group->gone[1], "20270126T100000") == 0);
		}
		test_list(group, &hits);
		CHECK(hits.count == 3);
		if (hits.count == 3) {
			CHECK(strcmp(hits.name[0], "20270105T100000") == 0);
			CHECK(strcmp(hits.name[1], "20270112T100000") == 0);
			CHECK(strcmp(hits.name[2], "20270119T100000") == 0);
			CHECK(strcmp(hits.title[2], "Moved") == 0);
		}
		ce_group_free(group);
	}

	/* Not spread: the lines hold, the records of turns are old. */
	group = NULL;
	error = test_make(walked, 4, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->gone_count == 4);
		test_list(group, &hits);
		CHECK(hits.count == 1);
		if (hits.count == 1)
			CHECK(strcmp(hits.name[0], "20270105T100000") == 0);
		ce_group_free(group);
	}

	/* A series of days. */
	group = NULL;
	error = test_make(days, 2, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->gone_count == 1);
		if (group->gone_count == 1)
			CHECK(strcmp(group->gone[0], "20270112") == 0);
		test_list(group, &hits);
		CHECK(hits.count == 1);
		if (hits.count == 1)
			CHECK(strcmp(hits.name[0], "20270119") == 0);
		ce_group_free(group);
	}
#undef REMOVED_DAYS
}

/* Items of the same turn. */
static void
test_names(void)
{
	static const char *const twice[] = {
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=2\"]}",
		CHANGE("c1", "20270105T100000", "First", "20270105T100000", "20270105T110000"),
		CHANGE("c2", "20270105T100000", "Second", "20270105T100000", "20270105T110000")
	};
	static const char *const removed[] = {
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=2\"]}",
		CHANGE("c1", "20270105T100000", "First", "20270105T100000", "20270105T110000"),
		GONE("g1", "20270105T100000"),
		GONE("g2", "20270105T100000")
	};
	struct ce_group *group;
	int error;

	/* The first of two changes holds. */
	group = NULL;
	error = test_make(twice, 3, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->change_count == 1);
		if (group->change_count == 1)
			CHECK(strcmp(group->changes[0]->title, "First") == 0);
		ce_group_free(group);
	}

	/* A removed turn wins over a change, and is named once. */
	group = NULL;
	error = test_make(removed, 4, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->change_count == 0);
		CHECK(group->gone_count == 1);
		ce_group_free(group);
	}
}

/* Turns whose master is not there. */
static void
test_without_master(void)
{
	static const char *const change[] = {
		CHANGE("c1", "20270105T100000", "Alone", "20270105T100000", "20270105T110000")
	};
	static const char *const turns[] = {
		TURN("t1", "20270105T100000", "20270105T110000"),
		TURN("t2", "20270112T100000", "20270112T110000")
	};
	static const char *const gone[] = {
		GONE("g1", "20270105T100000")
	};
	const struct ce_item *missing[1];
	struct ce_group *group;
	struct test_hits hits;
	int error;

	/* One turn alone is a group of its own, only looked at. */
	group = NULL;
	error = test_make(change, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->master->can == 0);
		CHECK(group->rule_count == 0);
		test_list(group, &hits);
		CHECK(hits.count == 1);
		CHECK(hits.instant[0] == TEST_JAN_05);
		ce_group_free(group);
	}

	/* Two have nothing to hold them together; a removed one shows nothing. */
	group = (struct ce_group *)&failures;
	error = test_make(turns, 2, &group);
	CHECK(error == EINVAL);
	CHECK(group == NULL);
	group = (struct ce_group *)&failures;
	error = test_make(gone, 1, &group);
	CHECK(error == ENOENT);
	CHECK(group == NULL);

	/* Missing arguments. */
	group = (struct ce_group *)&failures;
	missing[0] = NULL;
	error = ce_items_group(missing, 0, &group);
	CHECK(error == EINVAL);
	CHECK(group == NULL);
	error = ce_items_group(missing, 1, &group);
	CHECK(error == EINVAL);
	CHECK(group == NULL);
	error = ce_items_group(NULL, 1, &group);
	CHECK(error == EINVAL);
	CHECK(group == NULL);
	error = ce_items_group(missing, 1, NULL);
	CHECK(error == EINVAL);
}

/* Rules that cannot be read in full. */
static void
test_strange(void)
{
	static const char *const exrule[] = {
		SERIES ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU\",\"EXRULE:FREQ=DAILY\"]}"
	};
	static const char *const junk[] = {
		SERIES ",\"rules\":[\"RRULE:JUNK\"]}"
	};
	static const char *const none[] = {
		SERIES ",\"partly\":1}"
	};
	struct ce_group *group;
	struct test_hits hits;
	int error;

	group = NULL;
	error = test_make(exrule, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK((group->partly & CE_PARTLY_STRANGE) != 0);
		ce_group_free(group);
	}

	group = NULL;
	error = test_make(junk, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK((group->partly & CE_PARTLY_STRANGE) != 0);
		ce_group_free(group);
	}

	/* A series with no rule and no date shows once and is only looked at. */
	group = NULL;
	error = test_make(none, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK((group->partly & CE_PARTLY_STRANGE) != 0);
		CHECK(group->master->can == 0);
		test_list(group, &hits);
		CHECK(hits.count == 1);
		ce_group_free(group);
	}
}

/* A zone that only the record defines, and one nobody defines. */
static void
test_own_zone(void)
{
	static const char *const defined[] = {
		OFFICE_SERIES "," OFFICE_ZONES "}"
	};
	static const char *const unknown[] = {
		OFFICE_SERIES "}"
	};
	static const char *const turns[] = {
		OFFICE_SERIES ",\"turns\":1}",
		OFFICE_TURN("t1", "20270105T100000", "20270105T043000", "1799123400"),
		OFFICE_TURN("t2", "20270112T100000", "20270112T043000", "1799728200")
	};
	static const char *const quoted[] = {
		"{\"v\":1,\"kind\":\"series\",\"id\":\"q1\",\"start\":{\"t\":\"20270105T043000\",\"z\":\"Say \\\"Office\\\"\",\"u\":1799123400},"
		"\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=2\"]}"
	};
	struct ce_group *group;
	struct test_hits hits;
	int error;

	/* Walked on the clock of the zone the record defines. */
	group = NULL;
	error = test_make(defined, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->master->start.clock.hour == 10);
		CHECK(group->master->start.clock.minute == 0);
		CHECK(group->master->start.zone != NULL);
		CHECK(group->partly == 0);
		test_list(group, &hits);
		CHECK(hits.count == 2);
		if (hits.count == 2) {
			CHECK(hits.instant[0] == TEST_OFFICE_05);
			CHECK(hits.instant[1] == TEST_OFFICE_12);
			CHECK(strcmp(hits.name[0], "20270105T100000") == 0);
			CHECK(strcmp(hits.name[1], "20270112T100000") == 0);
		}
		ce_group_free(group);
	}

	/* Without the definition the rules cannot be walked. */
	group = NULL;
	error = test_make(unknown, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->rule_count == 0);
		CHECK(group->master->can == 0);
		CHECK((group->partly & CE_PARTLY_STRANGE) != 0);
		test_list(group, &hits);
		CHECK(hits.count == 1);
		CHECK(hits.instant[0] == TEST_OFFICE_05);
		ce_group_free(group);
	}

	/* Spread turns stand at their moments. */
	group = NULL;
	error = test_make(turns, 3, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->master->can == CE_CAN_CHANGE);
		test_list(group, &hits);
		CHECK(hits.count == 2);
		if (hits.count == 2) {
			CHECK(hits.instant[0] == TEST_OFFICE_05);
			CHECK(hits.instant[1] == TEST_OFFICE_12);
		}
		ce_group_free(group);
	}

	/* A name that cannot be quoted in a file is left out of it. */
	group = NULL;
	error = test_make(quoted, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		test_list(group, &hits);
		CHECK(hits.count == 1);
		CHECK(hits.instant[0] == TEST_OFFICE_05);
		ce_group_free(group);
	}
}

/* The whole calendar object a service gives. */
static void
test_raw(void)
{
	static const char raw[] =
		"\"raw\":\"BEGIN:VCALENDAR\\r\\nVERSION:2.0\\r\\n"
		"BEGIN:VEVENT\\r\\nUID:a\\r\\nDTSTART:20270105T100000Z\\r\\nDTEND:20270105T110000Z\\r\\nSUMMARY:A\\r\\nEND:VEVENT\\r\\n"
		"BEGIN:VEVENT\\r\\nUID:b\\r\\nDTSTART:20270106T100000Z\\r\\nDTEND:20270106T110000Z\\r\\nRRULE:FREQ=DAILY;COUNT=2\\r\\n"
		"SUMMARY:B\\r\\nATTENDEE:mailto:Me@Example.org\\r\\nEND:VEVENT\\r\\n"
		"BEGIN:VEVENT\\r\\nUID:b\\r\\nRECURRENCE-ID:20270107T100000Z\\r\\nDTSTART:20270107T120000Z\\r\\nDTEND:20270107T130000Z\\r\\n"
		"SUMMARY:B\\r\\nATTENDEE:mailto:me@example.org\\r\\nEND:VEVENT\\r\\n"
		"END:VCALENDAR\\r\\n\"";
	char text[2048];
	const char *texts[1];
	const char *wrong[1];
	struct ce_group *group;
	struct ce_event *events[2];
	struct test_hits hits;
	size_t at;
	size_t person;
	int error;
	int same;

	/* The series of the same uid; id, can and the rest come from the record. */
	snprintf(text, sizeof(text),
		 "{\"v\":1,\"kind\":\"series\",\"id\":\"x1\",\"uid\":\"b\",\"title\":\"Old\",\"can\":[\"delete\"],\"tells\":[\"delete\"],\"answer\":\"yes\","
		 "\"people\":[{\"mail\":\"me@example.org\",\"self\":1}],\"start\":" TOKYO("20270105T100000") ",%s}", raw);
	texts[0] = text;
	group = NULL;
	error = test_make(texts, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(group->spread == 0);
		CHECK(group->change_count == 1);
		CHECK(strcmp(group->master->title, "B") == 0);
		events[0] = group->master;
		events[1] = group->master;
		if (group->change_count == 1)
			events[1] = group->changes[0];
		for (at = 0; at < 2; at++) {
			CHECK(strcmp(events[at]->id, "x1") == 0);
			CHECK(events[at]->can == CE_CAN_DELETE);
			CHECK((events[at]->marks & CE_TELLS_DELETE) != 0);
			CHECK((events[at]->marks & CE_ALARM_NONE) != 0);
			CHECK((events[at]->marks & CE_ALARM_UNWRITTEN) == 0);
			CHECK(events[at]->answer == CE_ANSWER_YES);
			CHECK(events[at]->person_count == 1);
			for (person = 0; person < events[at]->person_count; person++) {
				same = strcasecmp(events[at]->people[person].mail, "me@example.org");
				CHECK(same == 0);
				CHECK(events[at]->people[person].self == 1);
			}
		}
		test_list(group, &hits);
		CHECK(hits.count == 2);
		ce_group_free(group);
	}

	/* A uid the object does not hold takes the first series. */
	snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"x1\",\"uid\":\"zzz\",\"title\":\"Old\",\"start\":" TOKYO("20270105T100000") ",%s}", raw);
	group = NULL;
	error = test_make(texts, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(strcmp(group->master->title, "A") == 0);
		ce_group_free(group);
	}

	/* What is not a calendar leaves the record, only looked at. */
	wrong[0] = "{\"v\":1,\"kind\":\"series\",\"id\":\"x1\",\"title\":\"Old\",\"can\":[\"delete\"],\"start\":" TOKYO("20270105T100000") ","
		"\"rules\":[\"RRULE:FREQ=DAILY;COUNT=2\"],\"raw\":\"not a calendar\"}";
	group = NULL;
	error = test_make(wrong, 1, &group);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(strcmp(group->master->title, "Old") == 0);
		CHECK(group->master->can == 0);
		CHECK(group->rule_count == 1);
		ce_group_free(group);
	}
}

/* More spread turns than a group keeps. */
static void
test_many_turns(void)
{
	static const char master[] = SERIES ",\"turns\":1}";
	struct ce_item **items;
	const struct ce_item **given;
	struct ce_group *group;
	struct test_hits hits;
	struct ce_time clock;
	char text[512];
	char name[CE_NAME_ROOM];
	size_t count;
	size_t at;
	int error;

	count = 10002;
	items = calloc(count, sizeof(*items));
	given = calloc(count, sizeof(*given));
	CHECK(items != NULL);
	CHECK(given != NULL);
	if (items == NULL || given == NULL)
		return;

	error = ce_item_read(master, strlen(master), &items[0]);
	CHECK(error == 0);

	/* A turn a minute, from midnight of 5 January. */
	for (at = 1; at < count; at++) {
		memset(&clock, 0, sizeof(clock));
		clock.year = 2027;
		clock.month = 1;
		clock.day = 5;
		ce_clock_add(&clock, 0, (int64_t)(at - 1) * 60);
		error = ce_name_of(&clock, 0, name);
		CHECK(error == 0);
		snprintf(text, sizeof(text),
			 "{\"v\":1,\"kind\":\"turn\",\"id\":\"t%u\",\"series\":\"i/x/s1\",\"original\":\"%s\",\"start\":{\"t\":\"%s\",\"z\":\"Asia/Tokyo\"}}",
			 (unsigned)at, name, name);
		error = ce_item_read(text, strlen(text), &items[at]);
		CHECK(error == 0);
	}
	for (at = 0; at < count; at++)
		given[at] = items[at];

	group = NULL;
	error = ce_items_group(given, count, &group);
	CHECK(error == 0);

	/* The items go before the group is walked. */
	for (at = 0; at < count; at++)
		ce_item_free(items[at]);
	free(items);
	free(given);

	if (error == 0) {
		CHECK(group->turn_count == 10000);
		CHECK((group->partly & CE_PARTLY_LIMIT) != 0);
		test_list(group, &hits);
		CHECK(hits.count == 10000);
		ce_group_free(group);
	}
}
