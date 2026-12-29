/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the joining of two waiting changes into one (core/join.c).
 *
 * The changes are made from their patches, and the patch left in the earlier
 * one is compared with what the two should send together.
 */

#include "userland/desktop/calendar/core/join.h"
#include "userland/desktop/libonline/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The times of Tuesday 5, Wednesday 6 and Thursday 7 January 2027 in Tokyo. */
#define TUESDAY "{\"start\":{\"t\":\"20270105T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270105T110000\",\"z\":\"Asia/Tokyo\"}}"
#define WEDNESDAY "{\"start\":{\"t\":\"20270106T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270106T110000\",\"z\":\"Asia/Tokyo\"}}"
#define THURSDAY "{\"start\":{\"t\":\"20270107T100000\",\"z\":\"Asia/Tokyo\"},\"end\":{\"t\":\"20270107T110000\",\"z\":\"Asia/Tokyo\"}}"

/* The rules of those days. */
#define ON_TUESDAY "[\"RRULE:FREQ=WEEKLY;BYDAY=TU\"]"
#define ON_WEDNESDAY "[\"RRULE:FREQ=WEEKLY;BYDAY=WE\"]"
#define ON_THURSDAY "[\"RRULE:FREQ=WEEKLY;BYDAY=TH\"]"
#define DAILY "[\"RRULE:FREQ=DAILY\"]"

/* A change of the title, from one to another. */
#define TITLE(to, from) "{\"v\":1,\"set\":{\"title\":\"" to "\"},\"was\":{\"title\":\"" from "\"},\"tell\":0}"

/* The patch of each op, the changed ones from title A to B. */
#define NEW_EVENT "{\"v\":1,\"stream\":\"0123456789abcdef\",\"event\":{\"title\":\"A\",\"place\":\"\",\"notes\":\"\",\"when\":" TUESDAY ",\"rules\":[],\"alarms\":[]},\"from\":\"split\",\"of\":{\"key\":\"i/0123456789abcdef/m\",\"original\":\"20270105T100000\"}}"
#define DAYS_EVENT "{\"v\":1,\"stream\":\"0123456789abcdef\",\"event\":{\"title\":\"A\",\"place\":\"\",\"notes\":\"\",\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY ",\"alarms\":[],\"dates\":[\"20270114T100000\"],\"gone\":[\"20270112T100000\"]},\"from\":\"split\",\"of\":{\"key\":\"i/0123456789abcdef/m\",\"original\":\"20270105T100000\"}}"
#define GONE_EVENT "{\"v\":1,\"stream\":\"0123456789abcdef\",\"event\":{\"title\":\"A\",\"place\":\"\",\"notes\":\"\",\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY ",\"alarms\":[],\"gone\":[\"20270112T100000\"]},\"from\":\"split\"}"
#define ONE_TURN "{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"B\"},\"was\":{\"title\":\"A\"},\"tell\":0}"
#define REMOVAL "{\"v\":1,\"was\":{\"title\":\"A\"},\"tell\":0}"
#define ONE_REMOVAL "{\"v\":1,\"original\":\"20270119T100000\",\"tell\":0}"
#define ANSWER "{\"v\":1,\"answer\":\"yes\",\"tell\":1}"

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static void test_change(struct ol_change *change, unsigned op, const char *patch);
static char *test_written(const struct mj_value *value);
static void test_joined(unsigned op, const char *earlier, unsigned later_op, const char *later, const char *expected, int line);
static void test_apart(struct ol_change *earlier, const struct ol_change *later, int line);
static void test_pairs(void);
static void test_new(void);
static void test_values(void);
static void test_times(void);
static void test_tell(void);
static void test_refused(void);
static void test_days(void);

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	/* Runs the parts one after another. */
	test_pairs();
	test_new();
	test_values();
	test_times();
	test_tell();
	test_refused();
	test_days();

	if (failures != 0) {
		printf("calendar-join: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("calendar-join: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;
	failures++;
	if (failures <= 40)
		printf("FAIL line %d: %s\n", line, text);
}

/* Makes a change of an op from its patch. */
static void
test_change(
	struct ol_change *change,
	unsigned op,
	const char *patch)
{
	int error;

	memset(change, 0, sizeof(*change));
	change->op = op;
	change->base = strdup("etag-1");
	error = ol_json_parse(patch, strlen(patch), &change->patch);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
}

/* Writes a value as text. */
static char *
test_written(
	const struct mj_value *value)
{
	char *text;
	size_t length;
	int error;

	text = NULL;
	error = ol_json_write(value, &text, &length);
	CHECK(error == 0);
	if (error != 0)
		exit(1);
	return text;
}

/* Joins two changes and compares the patch with what is expected. */
static void
test_joined(
	unsigned op,
	const char *earlier,
	unsigned later_op,
	const char *later,
	const char *expected,
	int line)
{
	struct ol_change first;
	struct ol_change second;
	struct mj_value *wanted;
	char *got_text;
	char *wanted_text;
	int joined;
	int same;

	test_change(&first, op, earlier);
	test_change(&second, later_op, later);
	joined = ce_change_join(&first, &second);
	test_check(joined == 1, line, "not joined");
	wanted = NULL;
	CHECK(ol_json_parse(expected, strlen(expected), &wanted) == 0);
	got_text = test_written(first.patch);
	wanted_text = test_written(wanted);
	same = strcmp(got_text, wanted_text) == 0;
	test_check(same, line, got_text);
	CHECK(first.op == op);
	CHECK(first.base != NULL && strcmp(first.base, "etag-1") == 0);
	free(got_text);
	free(wanted_text);
	mj_free(wanted);
	ol_change_clear(&first);
	ol_change_clear(&second);
}

/* Checks that two changes stay two and the earlier one as it was. */
static void
test_apart(
	struct ol_change *earlier,
	const struct ol_change *later,
	int line)
{
	char *before;
	char *after;
	char *base;
	unsigned op;
	int joined;

	before = NULL;
	if (earlier->patch != NULL)
		before = test_written(earlier->patch);
	base = earlier->base;
	op = earlier->op;
	joined = ce_change_join(earlier, later);
	test_check(joined == 0, line, "joined");
	CHECK(earlier->op == op);
	CHECK(earlier->base == base);
	after = NULL;
	if (earlier->patch != NULL)
		after = test_written(earlier->patch);
	CHECK((before == NULL && after == NULL) || (before != NULL && after != NULL && strcmp(before, after) == 0));
	free(before);
	free(after);
}

/* Which pairs of ops join (C1). */
static void
test_pairs(void)
{
	static const char *const patches[] = {
		NEW_EVENT,
		TITLE("B", "A"),
		ONE_TURN,
		REMOVAL,
		ONE_REMOVAL,
		ANSWER
	};
	struct ol_change first;
	struct ol_change second;
	unsigned earlier;
	unsigned later;
	int wanted;
	int joined;

	for (earlier = 1; earlier <= 6; earlier++) {
		for (later = 1; later <= 6; later++) {
			test_change(&first, earlier, patches[earlier - 1]);
			test_change(&second, later, patches[later - 1]);
			wanted = (earlier == CE_OP_CREATE && later == CE_OP_CHANGE) ||
				 (earlier == CE_OP_CHANGE && later == CE_OP_CHANGE) ||
				 (earlier == CE_OP_CHANGE_ONE && later == CE_OP_CHANGE_ONE);
			if (wanted != 0) {
				joined = ce_change_join(&first, &second);
				CHECK(joined == 1);
			} else {
				test_apart(&first, &second, __LINE__);
			}
			ol_change_clear(&first);
			ol_change_clear(&second);
		}
	}

	/* Two turns stay two changes. */
	test_change(&first, CE_OP_CHANGE_ONE, ONE_TURN);
	test_change(&second, CE_OP_CHANGE_ONE, "{\"v\":1,\"original\":\"20270126T100000\",\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"A\"},\"tell\":0}");
	test_apart(&first, &second, __LINE__);
	ol_change_clear(&first);
	ol_change_clear(&second);
}

/* A change put into a creation (C2). */
static void
test_new(void)
{
	test_joined(CE_OP_CREATE, NEW_EVENT, CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"title\":\"C\",\"when\":" WEDNESDAY "},\"was\":{\"title\":\"A\",\"when\":" TUESDAY "},\"tell\":0}",
		"{\"v\":1,\"stream\":\"0123456789abcdef\",\"event\":{\"title\":\"C\",\"place\":\"\",\"notes\":\"\",\"when\":" WEDNESDAY ",\"rules\":[],\"alarms\":[]},"
		"\"from\":\"split\",\"of\":{\"key\":\"i/0123456789abcdef/m\",\"original\":\"20270105T100000\"}}",
		__LINE__);
}

/* Values of two changes (C3, C4). */
static void
test_values(void)
{
	test_joined(CE_OP_CHANGE, TITLE("B", "A"), CE_OP_CHANGE, TITLE("C", "B"), TITLE("C", "A"), __LINE__);
	test_joined(CE_OP_CHANGE, TITLE("B", "A"), CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"place\":\"Q\"},\"was\":{\"place\":\"P\"},\"tell\":0}",
		"{\"v\":1,\"set\":{\"title\":\"B\",\"place\":\"Q\"},\"was\":{\"title\":\"A\",\"place\":\"P\"},\"tell\":0}",
		__LINE__);

	/* A value the earlier change did not know stays unknown. */
	test_joined(CE_OP_CHANGE, "{\"v\":1,\"set\":{\"title\":\"B\"},\"was\":{},\"tell\":0}", CE_OP_CHANGE, TITLE("C", "B"),
		"{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{},\"tell\":0}", __LINE__);

	/* Back to where it was: nothing left to send, and the change stays. */
	test_joined(CE_OP_CHANGE, TITLE("B", "A"), CE_OP_CHANGE, TITLE("A", "B"), "{\"v\":1,\"set\":{},\"was\":{},\"tell\":0}", __LINE__);

	/* One turn joins the same way. */
	test_joined(CE_OP_CHANGE_ONE, ONE_TURN, CE_OP_CHANGE_ONE,
		"{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"B\"},\"tell\":0}",
		"{\"v\":1,\"original\":\"20270119T100000\",\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"A\"},\"tell\":0}",
		__LINE__);
}

/* The times and the rules go together (C5). */
static void
test_times(void)
{
	const char *to_wednesday;

	to_wednesday = "{\"v\":1,\"set\":{\"when\":" WEDNESDAY ",\"rules\":" ON_WEDNESDAY "},\"was\":{\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY "},\"tell\":0}";
	test_joined(CE_OP_CHANGE, to_wednesday, CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY "},\"was\":{\"when\":" WEDNESDAY ",\"rules\":" ON_WEDNESDAY "},\"tell\":0}",
		"{\"v\":1,\"set\":{},\"was\":{},\"tell\":0}", __LINE__);
	test_joined(CE_OP_CHANGE, to_wednesday, CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"when\":" THURSDAY ",\"rules\":" ON_THURSDAY "},\"was\":{\"when\":" WEDNESDAY ",\"rules\":" ON_WEDNESDAY "},\"tell\":0}",
		"{\"v\":1,\"set\":{\"when\":" THURSDAY ",\"rules\":" ON_THURSDAY "},\"was\":{\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY "},\"tell\":0}",
		__LINE__);

	/* The time is back and the rule is not: both stay. */
	test_joined(CE_OP_CHANGE, to_wednesday, CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"when\":" TUESDAY ",\"rules\":" DAILY "},\"was\":{\"when\":" WEDNESDAY ",\"rules\":" ON_WEDNESDAY "},\"tell\":0}",
		"{\"v\":1,\"set\":{\"when\":" TUESDAY ",\"rules\":" DAILY "},\"was\":{\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY "},\"tell\":0}",
		__LINE__);

	/* A time alone that is back goes. */
	test_joined(CE_OP_CHANGE, "{\"v\":1,\"set\":{\"when\":" WEDNESDAY "},\"was\":{\"when\":" TUESDAY "},\"tell\":0}", CE_OP_CHANGE,
		"{\"v\":1,\"set\":{\"when\":" TUESDAY "},\"was\":{\"when\":" WEDNESDAY "},\"tell\":0}",
		"{\"v\":1,\"set\":{},\"was\":{},\"tell\":0}", __LINE__);
}

/* Telling others once is enough (C6). */
static void
test_tell(void)
{
	static const char *const told[] = {
		"{\"v\":1,\"set\":{\"title\":\"B\"},\"was\":{\"title\":\"A\"},\"tell\":1}",
		"{\"v\":1,\"set\":{\"title\":\"B\"},\"was\":{\"title\":\"A\"},\"tell\":0}"
	};
	static const char *const then[] = {
		"{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"B\"},\"tell\":0}",
		"{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"B\"},\"tell\":1}"
	};

	test_joined(CE_OP_CHANGE, told[0], CE_OP_CHANGE, then[0], "{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"A\"},\"tell\":1}", __LINE__);
	test_joined(CE_OP_CHANGE, told[1], CE_OP_CHANGE, then[1], "{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"A\"},\"tell\":1}", __LINE__);
	test_joined(CE_OP_CHANGE, told[1], CE_OP_CHANGE, then[0], "{\"v\":1,\"set\":{\"title\":\"C\"},\"was\":{\"title\":\"A\"},\"tell\":0}", __LINE__);
}

/* What stays apart (C7, C8). */
static void
test_refused(void)
{
	static const char *const cuts[] = {
		"{\"v\":1,\"part\":1,\"cut\":\"20270119T100000\",\"set\":{\"rules\":[]},\"was\":{\"rules\":[]},\"tell\":0}",
		"{\"v\":1,\"cut\":\"20270119T100000\",\"set\":{\"rules\":[]},\"was\":{\"rules\":[]},\"tell\":0}"
	};
	struct ol_change first;
	struct ol_change second;
	char *notes;
	char *patch;
	size_t at;
	size_t room;

	/* A change that waits for another one, on either side. */
	test_change(&first, CE_OP_CHANGE, TITLE("B", "A"));
	test_change(&second, CE_OP_CHANGE, TITLE("C", "B"));
	strcpy(first.after[0], "11111111-2222-4333-8444-555555555555");
	test_apart(&first, &second, __LINE__);
	first.after[0][0] = '\0';
	strcpy(second.after[0], "11111111-2222-4333-8444-555555555555");
	test_apart(&first, &second, __LINE__);
	second.after[0][0] = '\0';

	/* A change that may have got through already. */
	first.unsure = 1;
	test_apart(&first, &second, __LINE__);
	ol_change_clear(&first);
	ol_change_clear(&second);

	/* A cut, earlier or later. */
	for (at = 0; at < sizeof(cuts) / sizeof(cuts[0]); at++) {
		test_change(&first, CE_OP_CHANGE, cuts[at]);
		test_change(&second, CE_OP_CHANGE, TITLE("C", "B"));
		test_apart(&first, &second, __LINE__);
		test_apart(&second, &first, __LINE__);
		ol_change_clear(&first);
		ol_change_clear(&second);
	}

	/* Too large together. */
	notes = malloc(40001);
	room = 40200;
	patch = malloc(room);
	CHECK(notes != NULL && patch != NULL);
	if (notes == NULL || patch == NULL)
		exit(1);
	memset(notes, 'a', 40000);
	notes[40000] = '\0';
	snprintf(patch, room, "{\"v\":1,\"set\":{\"notes\":\"%s\"},\"was\":{\"notes\":\"x\"},\"tell\":0}", notes);
	test_change(&first, CE_OP_CHANGE, patch);
	snprintf(patch, room, "{\"v\":1,\"set\":{\"place\":\"%.30000s\"},\"was\":{\"place\":\"x\"},\"tell\":0}", notes);
	test_change(&second, CE_OP_CHANGE, patch);
	test_apart(&first, &second, __LINE__);
	ol_change_clear(&first);
	ol_change_clear(&second);
	free(notes);
	free(patch);

	/* Patches that cannot be read. */
	test_change(&first, CE_OP_CHANGE, "{\"v\":1,\"set\":[],\"was\":{},\"tell\":0}");
	test_change(&second, CE_OP_CHANGE, TITLE("C", "B"));
	test_apart(&first, &second, __LINE__);
	test_apart(&second, &first, __LINE__);
	mj_free(first.patch);
	first.patch = NULL;
	test_apart(&first, &second, __LINE__);
	test_apart(&second, &first, __LINE__);
	ol_change_clear(&first);
	ol_change_clear(&second);
}

/* A creation with added or removed days keeps its times as they are. */
static void
test_days(void)
{
	static const char *const creations[] = { DAYS_EVENT, GONE_EVENT };
	static const char *const moves[] = {
		"{\"v\":1,\"set\":{\"when\":" WEDNESDAY "},\"was\":{\"when\":" TUESDAY "},\"tell\":0}",
		"{\"v\":1,\"set\":{\"rules\":" DAILY "},\"was\":{\"rules\":" ON_TUESDAY "},\"tell\":0}"
	};
	struct ol_change first;
	struct ol_change second;
	size_t creation;
	size_t move;

	/* A title joins, and the days stay. */
	test_joined(CE_OP_CREATE, DAYS_EVENT, CE_OP_CHANGE, TITLE("C", "A"),
		"{\"v\":1,\"stream\":\"0123456789abcdef\",\"event\":{\"title\":\"C\",\"place\":\"\",\"notes\":\"\",\"when\":" TUESDAY ",\"rules\":" ON_TUESDAY ",\"alarms\":[],"
		"\"dates\":[\"20270114T100000\"],\"gone\":[\"20270112T100000\"]},\"from\":\"split\",\"of\":{\"key\":\"i/0123456789abcdef/m\",\"original\":\"20270105T100000\"}}",
		__LINE__);

	/* A time or a rule would leave the days behind: the two stay two. */
	for (creation = 0; creation < sizeof(creations) / sizeof(creations[0]); creation++) {
		for (move = 0; move < sizeof(moves) / sizeof(moves[0]); move++) {
			test_change(&first, CE_OP_CREATE, creations[creation]);
			test_change(&second, CE_OP_CHANGE, moves[move]);
			test_apart(&first, &second, __LINE__);
			ol_change_clear(&first);
			ol_change_clear(&second);
		}
	}
}
