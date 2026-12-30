/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks Calendar's page for the changes that could not be made: the words
 * and choices made of each refused change (trouble.c), from changes built
 * by hand with every reason word, and only the fields that differ as rows.
 *
 *     calendar-sheet-host-test
 *
 * The system's zone is Asia/Tokyo.  Prints "PASS name" or "FAIL name" for
 * each check and ends with "calendar-sheet: PASS" or
 * "calendar-sheet: FAIL (N)".
 */

#include "userland/desktop/libkeiland/ui/ui.c"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendar/trouble.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The account the changes are of. */
#define TEST_ACCOUNT	"0123456789abcdef0123456789abcdef"

/* The checks that failed. */
static int test_failures;

/* A reason word, and what a change of a whole event's title refused with it is. */
static const struct {
	const char *word;
	unsigned kind;
} test_words[] = {
	{ "refused", CAL_TROUBLE_OTHER },
	{ "name", CAL_TROUBLE_OTHER },
	{ "long", CAL_TROUBLE_OTHER },
	{ "large", CAL_TROUBLE_OTHER },
	{ "read_only", CAL_TROUBLE_OTHER },
	{ "gone", CAL_TROUBLE_OTHER },
	{ "source", CAL_TROUBLE_OTHER },
	{ "conflict", CAL_TROUBLE_CHANGED },
	{ "needs", CAL_TROUBLE_SEND },
	{ "returned", CAL_TROUBLE_SEND },
	{ "unknown", CAL_TROUBLE_UNKNOWN },
	{ "unreadable", CAL_TROUBLE_DISCARD },
	{ "damaged", CAL_TROUBLE_DISCARD },
	{ "address", CAL_TROUBLE_OTHER },
	{ "crossing", CAL_TROUBLE_OTHER },
	{ "rule", CAL_TROUBLE_OTHER },
	{ "not_invited", CAL_TROUBLE_OTHER },
	{ "unsafe", CAL_TROUBLE_OTHER },
	{ "stalled", CAL_TROUBLE_OTHER },
	{ "failing", CAL_TROUBLE_OTHER },
	{ "busy", CAL_TROUBLE_OTHER },
	{ "locked", CAL_TROUBLE_OTHER },
	{ "disk", CAL_TROUBLE_OTHER },
	{ "full", CAL_TROUBLE_OTHER },
	{ "sign_in", CAL_TROUBLE_OTHER },
	{ "denied", CAL_TROUBLE_OTHER },
	{ "offline", CAL_TROUBLE_OTHER },
	{ "newer", CAL_TROUBLE_OTHER },
	{ "mount", CAL_TROUBLE_OTHER },
	{ "crowded", CAL_TROUBLE_OTHER },
	{ "service", CAL_TROUBLE_OTHER },
	{ "mystery", CAL_TROUBLE_OTHER }
};

int main(void);
static void test_expect(const char *name, int good);
static struct ce_group *test_group(const char *title, const char *zone, int hour);
static void test_text(char **field, const char *text);
static void test_refused(struct ca_refused *refused, const char *word, struct ce_group *theirs, struct ce_group *mine);
static void test_refused_clear(struct ca_refused *refused);
static const struct cal_trouble_row *test_row(const struct cal_trouble *trouble, const char *label);
static void test_case_words(void);
static void test_case_variants(void);
static void test_case_rows(void);
static void test_case_times(void);

/* Runs every case. */
int
main(void)
{
	(void)setenv("TZ", "Asia/Tokyo", 1);
	(void)ce_zone_system_again();

	/* The words and choices, then the rows of the two sides. */
	test_case_words();
	test_case_variants();
	test_case_rows();
	test_case_times();

	if (test_failures != 0) {
		printf("calendar-sheet: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendar-sheet: PASS\n");
	return 0;
}

/* The view's log, printed. */
void
cal_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	(void)printf("CALENDAR ");
	(void)vprintf(format, arguments);
	(void)printf("\n");
	va_end(arguments);
}

/* The appearance asked: dark when DARK is set. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	if (getenv("DARK") != NULL)
		return KL_APPEARANCE_DARK;

	return KL_APPEARANCE_LIGHT;
}

/* Prints a check's result and counts a failure. */
static void
test_expect(
	const char *name,
	int good)
{
	if (good) {
		printf("PASS %s\n", name);
		return;
	}
	printf("FAIL %s\n", name);
	test_failures++;
}

/* Makes a one-hour event of 8 October 2026 in a zone, starting at an hour. */
static struct ce_group *
test_group(
	const char *title,
	const char *zone,
	int hour)
{
	struct ce_group *group;
	struct ce_event *event;

	group = ce_group_new();
	if (group == NULL)
		exit(2);
	event = group->master;
	test_text(&event->title, title);
	event->start.clock.year = 2026;
	event->start.clock.month = 10;
	event->start.clock.day = 8;
	event->start.clock.hour = hour;
	event->start.zone = ce_zone_named(zone);
	if (event->start.zone == NULL)
		exit(2);
	(void)snprintf(event->start.zone_name, sizeof(event->start.zone_name), "%s", zone);
	event->end = event->start;
	event->end.clock.hour = hour + 1;
	event->marks |= CE_ALARM_NONE;

	/* Succeeded: the caller frees it. */
	return group;
}

/* Sets a text of an event. */
static void
test_text(
	char **field,
	const char *text)
{
	int error;

	error = ce_event_text(field, text);
	if (error != 0)
		exit(2);
}

/* Fills a refused change of a whole event's title, refused with a word. */
static void
test_refused(
	struct ca_refused *refused,
	const char *word,
	struct ce_group *theirs,
	struct ce_group *mine)
{
	memset(refused, 0, sizeof(*refused));
	refused->seq = 7U;
	refused->op = CE_OP_CHANGE;
	refused->fields = CE_F_TITLE;
	(void)snprintf(refused->error, sizeof(refused->error), "%s", word);
	refused->title = strdup("Plan");
	refused->calendar = 0U;
	refused->theirs = theirs;
	refused->mine = mine;
}

/* Frees what a refused change holds. */
static void
test_refused_clear(
	struct ca_refused *refused)
{
	free(refused->title);
	free(refused->detail);
	ce_group_free(refused->theirs);
	ce_group_free(refused->mine);
}

/* Finds a row by its label. */
static const struct cal_trouble_row *
test_row(
	const struct cal_trouble *trouble,
	const char *label)
{
	size_t at;
	int order;

	for (at = 0U; at < trouble->row_count; at++) {
		order = strcmp(trouble->rows[at].label, label);
		if (order == 0)
			return &trouble->rows[at];
	}

	return NULL;
}

/* Every reason word of the table, and one it does not know. */
static void
test_case_words(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	char name[64];
	size_t at;
	int error;
	int good;

	for (at = 0U; at < sizeof(test_words) / sizeof(test_words[0]); at++) {
		test_refused(&refused, test_words[at].word, test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
		error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
		good = error == 0 && trouble.kind == test_words[at].kind && trouble.seq == 7U && trouble.creates == 0;
		if (good)
			good = strcmp(trouble.word, test_words[at].word) == 0 && strcmp(trouble.account, TEST_ACCOUNT) == 0 &&
			       strcmp(trouble.calendar, "Work") == 0 && strcmp(trouble.title, "Plan") == 0 && trouble.reason[0] != '\0';
		(void)snprintf(name, sizeof(name), "T1 the word %s", test_words[at].word);
		test_expect(name, good);
		cal_trouble_clear(&trouble);
		test_refused_clear(&refused);
	}

	/* A word's reason and next step are its own, an unknown one the fallback's. */
	test_refused(&refused, "returned", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T1 the reason and next step", error == 0 && strcmp(trouble.reason, "This change was made while the account was removed.") == 0 &&
		    strcmp(trouble.next, "Choose whether to send or discard it.") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* The ops, parts and gone events that choose other rows of the table. */
static void
test_case_variants(void)
{
	static const struct {
		const char *name;
		const char *word;
		unsigned op;
		int part;
		int gone;
		unsigned kind;
		int creates;
		int remakes;
	} cases[] = {
		{ "T1 needs cutting a series", "needs", CE_OP_CHANGE, 1, 0, CAL_TROUBLE_SPLIT, 0, 0 },
		{ "T1 needs a creation", "needs", CE_OP_CREATE, 0, 0, CAL_TROUBLE_SEND, 1, 0 },
		{ "T1 needs a turn", "needs", CE_OP_CHANGE_ONE, 0, 0, CAL_TROUBLE_SEND, 0, 0 },
		{ "T1 needs a removal", "needs", CE_OP_DELETE, 0, 0, CAL_TROUBLE_OTHER, 0, 0 },
		{ "T1 gone", "conflict", CE_OP_CHANGE, 0, 1, CAL_TROUBLE_DELETED, 0, 1 },
		{ "T1 a removal of a gone event", "conflict", CE_OP_DELETE, 0, 1, CAL_TROUBLE_DELETED, 0, 0 },
		{ "T1 a removal", "conflict", CE_OP_DELETE, 0, 0, CAL_TROUBLE_REMOVAL, 0, 0 },
		{ "T1 a turn's removal", "conflict", CE_OP_DELETE_ONE, 0, 0, CAL_TROUBLE_REMOVAL, 0, 0 },
		{ "T1 an answer's conflict", "conflict", CE_OP_ANSWER, 0, 0, CAL_TROUBLE_OTHER, 0, 0 },
		{ "T1 a creation's conflict", "conflict", CE_OP_CREATE, 0, 0, CAL_TROUBLE_OTHER, 1, 0 },
		{ "T1 an unknown creation", "unknown", CE_OP_CREATE, 0, 0, CAL_TROUBLE_UNKNOWN, 1, 0 }
	};
	struct ca_refused refused;
	struct cal_trouble trouble;
	size_t at;
	int error;

	for (at = 0U; at < sizeof(cases) / sizeof(cases[0]); at++) {
		test_refused(&refused, cases[at].word, test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
		refused.op = cases[at].op;
		refused.part = cases[at].part;
		refused.gone = cases[at].gone;
		error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
		test_expect(cases[at].name, error == 0 && trouble.kind == cases[at].kind && trouble.creates == cases[at].creates && trouble.remakes == cases[at].remakes);
		cal_trouble_clear(&trouble);
		test_refused_clear(&refused);
	}

	/* A gone event in a calendar that is gone too cannot be made again. */
	test_refused(&refused, "conflict", NULL, test_group("Mine", "Asia/Tokyo", 10));
	refused.gone = 1;
	refused.calendar = SIZE_MAX;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "", &trouble);
	test_expect("T1 no calendar to make it in", error == 0 && trouble.kind == CAL_TROUBLE_DELETED && trouble.remakes == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* The changed turns that making a series again leaves out, and the service's details. */
	test_refused(&refused, "conflict", NULL, test_group("Mine", "Asia/Tokyo", 10));
	refused.gone = 1;
	refused.mine->changes = calloc(2U, sizeof(*refused.mine->changes));
	if (refused.mine->changes == NULL)
		exit(2);
	refused.mine->changes[0] = ce_event_new();
	refused.mine->changes[1] = ce_event_new();
	refused.mine->change_count = 2U;
	refused.detail = strdup("{\"time\":1,\"status\":412,\"code\":\"ErrorIrresolvableConflict\",\"text\":\"Changed.\",\"request\":\"r-1\",\"attempts\":1}");
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T1 lost turns and details", error == 0 && trouble.lost == 2U && trouble.detail != NULL && strstr(trouble.detail, "ErrorIrresolvableConflict") != NULL);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* Only the changed fields that differ are rows. */
static void
test_case_rows(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	const struct cal_trouble_row *row;
	int error;

	/* The title differs, the place does not; the notes differ but were not changed. */
	test_refused(&refused, "conflict", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 10));
	refused.fields = CE_F_TITLE | CE_F_PLACE;
	test_text(&refused.theirs->master->place, "Room");
	test_text(&refused.mine->master->place, "Room");
	test_text(&refused.theirs->master->notes, "Their notes");
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	row = test_row(&trouble, "Title");
	test_expect("T2 only the title is a row", error == 0 && trouble.kind == CAL_TROUBLE_CHANGED && trouble.row_count == 1U && row != NULL &&
		    strcmp(row->mine, "Mine") == 0 && strcmp(row->theirs, "Theirs") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* Every field differing, in the order of the table. */
	test_refused(&refused, "conflict", test_group("Theirs", "Asia/Tokyo", 10), test_group("Mine", "Asia/Tokyo", 14));
	refused.fields = CE_F_TITLE | CE_F_PLACE | CE_F_NOTES | CE_F_WHEN | CE_F_RULE | CE_F_ALARMS;
	test_text(&refused.theirs->master->place, "Room");
	test_text(&refused.mine->master->place, "Hall");
	test_text(&refused.theirs->master->notes, "Old notes");
	test_text(&refused.mine->master->notes, "New notes");
	refused.mine->master->marks &= ~CE_ALARM_NONE;
	refused.mine->master->alarms[0] = 10;
	refused.mine->master->alarm_count = 1U;
	refused.mine->rule_count = 1U;
	test_text(&refused.mine->rule_text[0], "FREQ=WEEKLY;BYDAY=TH");
	(void)ce_rule_read("FREQ=WEEKLY;BYDAY=TH", &refused.mine->master->start.clock, 0, &refused.mine->rules[0]);
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T2 six rows in order", error == 0 && trouble.row_count == 6U && strcmp(trouble.rows[0].label, "Title") == 0 &&
		    strcmp(trouble.rows[1].label, "When") == 0 && strcmp(trouble.rows[2].label, "Repeat") == 0 && strcmp(trouble.rows[3].label, "Alert") == 0 &&
		    strcmp(trouble.rows[4].label, "Location") == 0 && strcmp(trouble.rows[5].label, "Details") == 0);
	row = test_row(&trouble, "Repeat");
	test_expect("T2 the repeat's words", row != NULL && strcmp(row->mine, "Every week") == 0 && strcmp(row->theirs, "Never") == 0);
	row = test_row(&trouble, "Alert");
	test_expect("T2 the alert's words", row != NULL && strcmp(row->mine, "10 minutes before") == 0 && strcmp(row->theirs, "None") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* Nothing the form shows differs: others joined. */
	test_refused(&refused, "conflict", test_group("Same", "Asia/Tokyo", 10), test_group("Same", "Asia/Tokyo", 10));
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T2 nothing differs", error == 0 && trouble.kind == CAL_TROUBLE_JOINED && trouble.row_count == 0U);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}

/* The same moment in two zones is no difference; another moment is. */
static void
test_case_times(void)
{
	struct ca_refused refused;
	struct cal_trouble trouble;
	const struct cal_trouble_row *row;
	int error;

	/* 10:00 in Tokyo is 01:00 UTC. */
	test_refused(&refused, "conflict", test_group("Same", "UTC", 1), test_group("Same", "Asia/Tokyo", 10));
	refused.fields = CE_F_WHEN;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	test_expect("T3 the same moment", error == 0 && trouble.kind == CAL_TROUBLE_JOINED && trouble.row_count == 0U);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);

	/* 10:00 UTC is 19:00 in Tokyo, where the words are shown. */
	test_refused(&refused, "conflict", test_group("Same", "UTC", 10), test_group("Same", "Asia/Tokyo", 10));
	refused.fields = CE_F_WHEN;
	error = cal_trouble_make(&refused, TEST_ACCOUNT, "Work", &trouble);
	row = test_row(&trouble, "When");
	test_expect("T3 another moment", error == 0 && trouble.kind == CAL_TROUBLE_CHANGED && row != NULL &&
		    strcmp(row->mine, "Thursday 8 October 2026\n10:00 to 11:00") == 0 && strcmp(row->theirs, "Thursday 8 October 2026\n19:00 to 20:00") == 0);
	cal_trouble_clear(&trouble);
	test_refused_clear(&refused);
}
