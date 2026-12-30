/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of one CalDAV object read into a record of Calendar's table
 * (calendarsync/caldav-item.c): the series it holds, the lines of its
 * repetition, who is in it, what may be done, and damaged objects.
 */

#include "userland/desktop/calendarsync/caldav-item.h"

#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The range the turns of the tests are walked in: 2026-01-01 to 2026-03-01 UTC. */
#define FROM	1767225600LL
#define TO	1772323200LL

/* The number of checks that failed. */
static int failures;

/* The account's user, with one mail, at a server that sends invitations. */
static const char *const self_mails[] = { "me@example.com" };
static const struct cd_self self_scheduling = { self_mails, 1, 1 };

/* What one walk over a series saw, one line per turn. */
struct seen {
	char text[4096];
	size_t used;
};

static void check(int good, const char *what, int line);
static struct ce_item *read_item(const char *text, const struct cd_self *self, int line);
static int see(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void walk_group(const struct ce_group *group, struct seen *seen);
static void walk_text(const char *text, struct seen *seen);
static struct ce_item *round_trip(const struct ce_item *item, int line);
static void walk_item(const struct ce_item *item, struct seen *seen);
static void test_series(void);
static void test_lines(void);
static void compare_free(const struct ce_item *item, const char *change, int line);
static const struct ce_person *person_of(const struct ce_event *event, const char *mail);
static void test_people(void);
static void test_abilities(void);
static void test_odd(void);
static void refused(const char *text, size_t length, int wanted, int line);
static void test_large(void);
static void test_damaged(void);
static void damaged(const char *text, size_t length);
static char *described(const char *rule, size_t bytes, size_t *length);
static void ability_case(int organizer, int agent, int in_turn, int scheduling, unsigned can, unsigned tells, int line);
static void test_one_object(const char *text, unsigned kind, const char *turns, int line);

/*
 * Runs the tests and tells the result.
 */
int
main(void)
{
	/* I1: a single event, a weekly series and a whole day. */
	test_series();

	/* I2: the lines of a repetition. */
	test_lines();

	/* I3: who is in the event. */
	test_people();

	/* I4: what may be done, and whom it tells. */
	test_abilities();

	/* I5: objects with no master, no event or two events, and broken ones. */
	test_odd();

	/* I6: an object too large to keep. */
	test_large();

	/* I7: damaged objects. */
	test_damaged();

	/* The last line tells the result. */
	if (failures != 0) {
		printf("calendarsync-caldav-item: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-caldav-item: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and tells the line of a failed one. */
static void
check(
	int good,
	const char *what,
	int line)
{
	/* A check that holds says nothing. */
	if (good)
		return;

	failures++;
	printf("line %d: %s\n", line, what);
}

/* Reads an object that must be good. */
static struct ce_item *
read_item(
	const char *text,
	const struct cd_self *self,
	int line)
{
	struct ce_item *item;
	int error;

	/* Reads it with a fixed id and version. */
	item = NULL;
	error = cd_item_read(text, strlen(text), "/cal/1.ics", "\"etag-1\"", self, &item);
	if (error != 0)
		printf("error %d\n", error);
	check(error == 0 && item != NULL, "a good object is read", line);

	/* Succeeded: NULL when it was refused. */
	return item;
}

/* Writes one turn of a walk down. */
static int
see(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct seen *seen;
	int count;

	seen = context;
	count = snprintf(seen->text + seen->used, sizeof(seen->text) - seen->used, "%s %lld %lld %s|",
			 turn->name, (long long)turn->instant, (long long)end, event->title != NULL ? event->title : "");
	if (count > 0)
		seen->used += (size_t)count;

	/* The walk goes on. */
	return 0;
}

/* Writes down every turn of a series in the range of the tests. */
static void
walk_group(
	const struct ce_group *group,
	struct seen *seen)
{
	unsigned partly;
	int error;

	memset(seen, 0, sizeof(*seen));
	error = ce_group_each(group, FROM, TO, ce_zone_utc(), see, seen, &partly);
	check(error == 0, "the series is walked", __LINE__);
}

/* Walks the first series of a text as the reader of files reads it. */
static void
walk_text(
	const char *text,
	struct seen *seen)
{
	struct ce_ics *ics;
	struct ce_group **groups;
	size_t count;
	int error;

	ics = NULL;
	error = ce_ics_read(text, strlen(text), &ics);
	check(error == 0, "the text is a calendar", __LINE__);
	if (error != 0)
		return;
	groups = NULL;
	count = 0;
	error = ce_ics_groups(ics, &groups, &count);
	check(error == 0 && count != 0, "it holds a series", __LINE__);
	if (error == 0 && count != 0)
		walk_group(groups[0], seen);
	ce_groups_free(groups, count);
	ce_ics_free(ics);
}

/* Writes a record and reads it back, as the table does. */
static struct ce_item *
round_trip(
	const struct ce_item *item,
	int line)
{
	struct ce_item *back;
	char *record;
	size_t length;
	int error;

	record = NULL;
	length = 0;
	error = ce_item_write(item, &record, &length);
	if (error != 0)
		printf("error %d\n", error);
	check(error == 0, "the record is written", line);
	if (error != 0)
		return NULL;
	back = NULL;
	error = ce_item_read(record, length, &back);
	check(error == 0, "the record is read back", line);
	free(record);

	/* Succeeded: NULL when it could not be read. */
	return back;
}

/* Walks the series an item alone makes, as the application does. */
static void
walk_item(
	const struct ce_item *item,
	struct seen *seen)
{
	struct ce_group *group;
	const struct ce_item *one;
	int error;

	group = NULL;
	one = item;
	error = ce_items_group(&one, 1, &group);
	check(error == 0, "the items make a series", __LINE__);
	if (error != 0)
		return;
	walk_group(group, seen);
	ce_group_free(group);
}

/* Reads one object, sends it through the table and compares its turns. */
static void
test_one_object(
	const char *text,
	unsigned kind,
	const char *turns,
	int line)
{
	struct ce_item *item;
	struct ce_item *back;
	struct seen direct;
	struct seen through;

	item = read_item(text, &self_scheduling, line);
	if (item == NULL)
		return;
	check(item->kind == kind, "the kind", line);
	check(item->raw != NULL && strcmp(item->raw, text) == 0, "the whole object, byte for byte", line);
	check(item->event->id != NULL && strcmp(item->event->id, "/cal/1.ics") == 0, "the id", line);
	check(item->event->etag != NULL && strcmp(item->event->etag, "\"etag-1\"") == 0, "the version", line);

	/* The same turns as the reader of files gives, and the ones expected. */
	back = round_trip(item, line);
	if (back != NULL) {
		walk_text(text, &direct);
		walk_item(back, &through);
		if (strcmp(through.text, turns) != 0)
			printf("got %s\n", through.text);
		check(strcmp(through.text, turns) == 0, "the turns", line);
		check(strcmp(through.text, direct.text) == 0, "as the reader of files", line);
		ce_item_free(back);
	}
	ce_item_free(item);
}

/*
 * I1: a single event, a weekly series with a removed and a moved turn in a
 * zone of its own, and a whole day.
 */
static void
test_series(void)
{
	static const char single[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:single@example.com\r\nDTSTART:20260110T090000Z\r\nDTEND:20260110T100000Z\r\n"
		"SUMMARY:Once\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char weekly[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Office Time\r\n"
		"BEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0300\r\nTZOFFSETTO:+0300\r\nEND:STANDARD\r\n"
		"END:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:weekly@example.com\r\nDTSTART;TZID=Office Time:20260105T100000\r\n"
		"DURATION:PT1H\r\nRRULE:FREQ=WEEKLY;COUNT=5\r\nEXDATE;TZID=Office Time:20260119T100000\r\n"
		"SUMMARY:Weekly\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:weekly@example.com\r\nRECURRENCE-ID;TZID=Office Time:20260126T100000\r\n"
		"DTSTART;TZID=Office Time:20260127T140000\r\nDTEND;TZID=Office Time:20260127T150000\r\n"
		"SUMMARY:Moved\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char day[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:day@example.com\r\nDTSTART;VALUE=DATE:20260111\r\nDTEND;VALUE=DATE:20260112\r\n"
		"SUMMARY:Holiday\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";

	/* 2026-01-10 09:00 UTC is 1768035600, one hour long. */
	test_one_object(single, CE_ITEM_ONE, "20260110T090000 1768035600 1768039200 Once|", __LINE__);

	/*
	 * The clock of the zone is three hours ahead of UTC: 10:00 is 07:00 UTC.
	 * Five Mondays from 01-05, the third removed and the fourth moved.
	 */
	test_one_object(weekly, CE_ITEM_SERIES,
			"20260105T100000 1767596400 1767600000 Weekly|"
			"20260112T100000 1768201200 1768204800 Weekly|"
			"20260126T100000 1769511600 1769515200 Moved|"
			"20260202T100000 1770015600 1770019200 Weekly|",
			__LINE__);

	/* A whole day is shown from midnight to midnight where it is shown. */
	test_one_object(day, CE_ITEM_ONE, "20260111 1768089600 1768176000 Holiday|", __LINE__);
}

/* A change of the item must be able to be sent as it is. */
static void
compare_free(
	const struct ce_item *item,
	const char *change,
	int line)
{
	struct mj_value *patch;
	struct mj_value *left;
	struct mj_value *fields;
	unsigned answer;
	int error;

	patch = NULL;
	error = ol_json_parse(change, strlen(change), &patch);
	check(error == 0, "the change is JSON", line);
	if (error != 0)
		return;
	left = NULL;
	fields = NULL;
	answer = CE_CLASH;
	error = ce_compare(item, patch, &answer, &left, &fields);
	check(error == 0 && answer == CE_FREE, "the change is free", line);
	mj_free(left);
	mj_free(fields);
	mj_free(patch);
}

/* I2: the lines with their parameters, their folding undone, and the changes compare takes. */
static void
test_lines(void)
{
	static const char text[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:rules@example.com\r\nDTSTART;TZID=Europe/Paris:20260105T100000\r\n"
		"DTEND;TZID=Europe/Paris:20260105T110000\r\nSUMMARY:Rules\r\n"
		"rrule:FREQ=WEEKLY;\r\n BYDAY=MO\r\n"
		"EXDATE;TZID=Europe/Paris:20260119T100000,\r\n\t20260126T100000\r\n"
		"RDATE;VALUE=DATE-TIME;TZID=Europe/Paris:20260108T100000\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nDESCRIPTION:x\r\nEND:VALARM\r\n"
		"END:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:rules@example.com\r\nRECURRENCE-ID;TZID=Europe/Paris:20260112T100000\r\n"
		"DTSTART;TZID=Europe/Paris:20260112T120000\r\nEXDATE:20260112T100000\r\nSUMMARY:Turn\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct ce_item *item;
	struct ce_item *back;

	item = read_item(text, &self_scheduling, __LINE__);
	if (item == NULL)
		return;
	check(item->kind == CE_ITEM_SERIES, "a series", __LINE__);
	check(item->partly == 0, "not told in part", __LINE__);
	check(item->rule_count == 3, "three lines", __LINE__);
	if (item->rule_count == 3) {
		check(strcmp(item->rules[0], "RRULE:FREQ=WEEKLY;BYDAY=MO") == 0, "the rule", __LINE__);
		check(strcmp(item->rules[1], "EXDATE;TZID=Europe/Paris:20260119T100000,20260126T100000") == 0, "the removed days", __LINE__);
		check(strcmp(item->rules[2], "RDATE;VALUE=DATE-TIME;TZID=Europe/Paris:20260108T100000") == 0, "the added day", __LINE__);
	}

	/* The record's own lines compare as the ones a change was made from. */
	back = round_trip(item, __LINE__);
	if (back != NULL) {
		compare_free(back, "{\"set\":{\"title\":\"New\"},\"was\":{\"title\":\"Rules\"}}", __LINE__);
		compare_free(back, "{\"set\":{\"rules\":[\"RRULE:FREQ=DAILY\"]},\"was\":{\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=MO\"]}}", __LINE__);
		ce_item_free(back);
	}
	ce_item_free(item);
}

/* The person of that address, or NULL. */
static const struct ce_person *
person_of(
	const struct ce_event *event,
	const char *mail)
{
	size_t at;

	for (at = 0; at < event->person_count; at++) {
		if (event->people[at].mail != NULL && strcmp(event->people[at].mail, mail) == 0)
			return &event->people[at];
	}

	/* Nobody of that address. */
	return NULL;
}

/* One event of one meeting with the lines given, its people and answer. */
#define MEETING(lines) \
	"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n" \
	"BEGIN:VEVENT\r\nUID:meeting@example.com\r\nDTSTART:20260110T090000Z\r\nDTEND:20260110T100000Z\r\nSUMMARY:M\r\n" \
	lines \
	"END:VEVENT\r\nEND:VCALENDAR\r\n"

/* I3: the user among the people, under any case and any of the user's addresses. */
static void
test_people(void)
{
	static const char *const two_mails[] = { "me@example.com", "me@work.example" };
	static const struct cd_self two = { two_mails, 2, 1 };
	static const char upper[] = MEETING(
		"ORGANIZER;CN=Boss:MAILTO:Boss@Example.COM\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED:MAILTO:ME@Example.com\r\n");
	static const char second[] = MEETING(
		"ORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE;PARTSTAT=TENTATIVE:mailto:me@work.example\r\n");
	static const char declined[] = MEETING(
		"ORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE;PARTSTAT=DECLINED:mailto:me@example.com\r\n");
	static const char open[] = MEETING(
		"ORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@example.com\r\n");
	static const char absent[] = MEETING(
		"ORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED:mailto:other@example.com\r\n");
	static const char hosted[] = MEETING(
		"ORGANIZER:mailto:me@example.com\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED:mailto:other@example.com\r\n");
	static const char alone[] = MEETING(
		"ORGANIZER:mailto:me@example.com\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED:mailto:me@example.com\r\n");
	static const char turn_only[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:turns@example.com\r\nDTSTART:20260105T090000Z\r\nDTEND:20260105T100000Z\r\nSUMMARY:S\r\n"
		"RRULE:FREQ=WEEKLY;COUNT=3\r\nORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE:mailto:other@example.com\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:turns@example.com\r\nRECURRENCE-ID:20260112T090000Z\r\n"
		"DTSTART:20260112T090000Z\r\nDTEND:20260112T100000Z\r\nSUMMARY:S\r\n"
		"ORGANIZER:mailto:boss@example.com\r\n"
		"ATTENDEE;CN=Me;PARTSTAT=ACCEPTED:mailto:me@example.com\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct ce_item *item;
	struct ce_item *back;
	struct ce_group *group;
	const struct ce_item *one;
	const struct ce_person *person;
	int error;

	item = read_item(upper, &self_scheduling, __LINE__);
	if (item != NULL) {
		person = person_of(item->event, "ME@Example.com");
		check(person != NULL && person->self != 0, "self whatever the case", __LINE__);
		person = person_of(item->event, "Boss@Example.COM");
		check(person != NULL && person->self == 0 && person->host != 0, "the organizer is another", __LINE__);
		check(item->event->answer == CE_ANSWER_YES, "accepted", __LINE__);
		ce_item_free(item);
	}

	item = read_item(second, &two, __LINE__);
	if (item != NULL) {
		person = person_of(item->event, "me@work.example");
		check(person != NULL && person->self != 0, "the second address", __LINE__);
		check(item->event->answer == CE_ANSWER_MAYBE, "tentative", __LINE__);
		ce_item_free(item);
	}
	item = read_item(declined, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->answer == CE_ANSWER_NO, "declined", __LINE__);
		ce_item_free(item);
	}
	item = read_item(open, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->answer == CE_ANSWER_NONE, "needs action", __LINE__);
		check((item->event->can & CE_CAN_ANSWER) != 0, "can answer", __LINE__);
		ce_item_free(item);
	}
	item = read_item(absent, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->answer == CE_ANSWER_NONE, "no line of the user", __LINE__);
		check((item->event->can & CE_CAN_ANSWER) == 0, "cannot answer", __LINE__);
		ce_item_free(item);
	}
	item = read_item(hosted, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->answer == CE_ANSWER_HOST, "the host", __LINE__);
		ce_item_free(item);
	}
	item = read_item(alone, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->answer == CE_ANSWER_NONE, "nobody else", __LINE__);
		ce_item_free(item);
	}

	/* The user only in a turn: the record's master carries them, and the turn marks them. */
	item = read_item(turn_only, &self_scheduling, __LINE__);
	if (item == NULL)
		return;
	person = person_of(item->event, "me@example.com");
	check(person != NULL && person->self != 0, "added to the master", __LINE__);
	check(person != NULL && person->name != NULL && strcmp(person->name, "Me") == 0, "with their name", __LINE__);
	check(item->event->answer == CE_ANSWER_YES, "the turn's answer", __LINE__);
	check((item->event->can & CE_CAN_ANSWER) != 0, "can answer", __LINE__);
	back = round_trip(item, __LINE__);
	ce_item_free(item);
	if (back == NULL)
		return;
	group = NULL;
	one = back;
	error = ce_items_group(&one, 1, &group);
	check(error == 0 && group != NULL && group->change_count == 1, "the turn is there", __LINE__);
	if (error == 0 && group->change_count == 1) {
		person = person_of(group->changes[0], "me@example.com");
		check(person != NULL && person->self != 0, "self in the turn", __LINE__);
	}
	ce_group_free(group);
	ce_item_free(back);
}

/* The ways an organizer's line says who sends the messages. */
static const char *const agents[] = { "", ";SCHEDULE-AGENT=SERVER", ";SCHEDULE-AGENT=CLIENT", ";schedule-agent=None" };

/* What the table says may be done with an event. */
#define CAN_OWN		(CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM)
#define CAN_QUIET_BOTH	(CE_CAN_QUIET | CE_CAN_QUIET_ONE)
#define TELLS_ALL	(CE_TELLS_CHANGE | CE_TELLS_DELETE | CE_TELLS_ALARM)

/* Reads one case of the table and checks what may be done. */
static void
ability_case(
	int organizer,
	int agent,
	int in_turn,
	int scheduling,
	unsigned can,
	unsigned tells,
	int line)
{
	static const char head[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:t@example.com\r\nDTSTART:20260105T090000Z\r\nDTEND:20260105T100000Z\r\n"
		"SUMMARY:S\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\n";
	static const char turn[] = "BEGIN:VEVENT\r\nUID:t@example.com\r\nRECURRENCE-ID:20260112T090000Z\r\n"
		"DTSTART:20260112T090000Z\r\nDTEND:20260112T100000Z\r\nSUMMARY:S\r\n";
	struct cd_self self;
	struct ce_item *item;
	char people[512];
	char text[2048];

	/* organizer 0: none, 1: the user, 2: another; with a guest or the user as attendee. */
	people[0] = '\0';
	if (organizer == 1)
		snprintf(people, sizeof(people), "ORGANIZER%s:mailto:me@example.com\r\nATTENDEE:mailto:guest@example.com\r\n", agents[agent]);
	if (organizer == 2)
		snprintf(people, sizeof(people), "ORGANIZER%s:mailto:boss@example.com\r\nATTENDEE;PARTSTAT=ACCEPTED:mailto:me@example.com\r\n", agents[agent]);

	/* The people stand in the master, or only in one changed turn. */
	if (in_turn != 0)
		snprintf(text, sizeof(text), "%sEND:VEVENT\r\n%s%sEND:VEVENT\r\nEND:VCALENDAR\r\n", head, turn, people);
	else
		snprintf(text, sizeof(text), "%s%sEND:VEVENT\r\n%sEND:VEVENT\r\nEND:VCALENDAR\r\n", head, people, turn);

	self.mails = self_mails;
	self.count = 1;
	self.scheduling = scheduling;
	item = read_item(text, &self, line);
	if (item == NULL)
		return;
	if (item->event->can != can || (item->event->marks & TELLS_ALL) != tells)
		printf("organizer %d agent %d turn %d scheduling %d: can %x tells %x\n", organizer, agent, in_turn, scheduling,
		       item->event->can, item->event->marks & TELLS_ALL);
	check(item->event->can == can, "what may be done", line);
	check((item->event->marks & TELLS_ALL) == tells, "whom it tells", line);
	ce_item_free(item);
}

/* I4: the five rows of the table, the agent of the organizer's line, and a guest in one turn only. */
static void
test_abilities(void)
{
	static const char own_alone[] = MEETING("ORGANIZER:mailto:me@example.com\r\n");
	static const char nobody_said[] = MEETING("ATTENDEE:mailto:guest@example.com\r\n");
	struct ce_item *item;
	unsigned answering;
	int scheduling;
	int agent;
	int in_turn;

	for (scheduling = 0; scheduling < 2; scheduling++) {
		for (agent = 0; agent < 4; agent++) {
			for (in_turn = 0; in_turn < 2; in_turn++) {
				/* Nobody else. */
				ability_case(0, agent, in_turn, scheduling, CAN_OWN | CAN_QUIET_BOTH, 0, __LINE__);

				/* The user hosts. */
				if (scheduling != 0)
					ability_case(1, agent, in_turn, scheduling, CAN_OWN, TELLS_ALL, __LINE__);
				else
					ability_case(1, agent, in_turn, scheduling, CAN_OWN | CAN_QUIET_BOTH, 0, __LINE__);

				/* The user is invited: only a server that sends is answered through. */
				answering = CE_CAN_ANSWER | CE_CAN_ALARM | CE_CAN_DELETE | CE_CAN_QUIET;
				if (scheduling != 0 && agent < 2)
					ability_case(2, agent, in_turn, scheduling, answering, CE_TELLS_DELETE, __LINE__);
				else
					ability_case(2, agent, in_turn, scheduling, CE_CAN_ALARM | CE_CAN_DELETE | CAN_QUIET_BOTH, 0, __LINE__);
			}
		}
	}

	/* An organizer alone is the user's own event, and one without an organizer tells nobody. */
	item = read_item(own_alone, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->can == (CAN_OWN | CAN_QUIET_BOTH), "alone", __LINE__);
		ce_item_free(item);
	}
	item = read_item(nobody_said, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->can == (CAN_OWN | CAN_QUIET_BOTH), "no organizer", __LINE__);
		check((item->event->marks & TELLS_ALL) == 0, "no one is told", __LINE__);
		ce_item_free(item);
	}
}

/* Reads an object that must be refused with that error. */
static void
refused(
	const char *text,
	size_t length,
	int wanted,
	int line)
{
	struct ce_item *item;
	int error;

	item = NULL;
	error = cd_item_read(text, length, "/cal/1.ics", NULL, &self_scheduling, &item);
	if (error != wanted)
		printf("error %d\n", error);
	check(error == wanted && item == NULL, "refused", line);
	ce_item_free(item);
}

/* I5: a turn without its master, no event, two events, and broken objects. */
static void
test_odd(void)
{
	static const char orphan[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:o@example.com\r\nRECURRENCE-ID:20260112T090000Z\r\n"
		"DTSTART:20260112T100000Z\r\nDTEND:20260112T110000Z\r\nSUMMARY:Invited once\r\n"
		"ORGANIZER:mailto:boss@example.com\r\nATTENDEE:mailto:me@example.com\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char task[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VTODO\r\nUID:t@example.com\r\nDTSTART:20260112T100000Z\r\nEND:VTODO\r\nEND:VCALENDAR\r\n";
	static const char memo[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VJOURNAL\r\nUID:j@example.com\r\nDTSTART:20260112T100000Z\r\nEND:VJOURNAL\r\nEND:VCALENDAR\r\n";
	static const char cancelled[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:c@example.com\r\nDTSTART:20260112T100000Z\r\n"
		"STATUS:CANCELLED\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char no_start[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:n@example.com\r\nSUMMARY:No start\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char two[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:a@example.com\r\nDTSTART:20260110T090000Z\r\nDTEND:20260110T100000Z\r\nSUMMARY:First\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:b@example.com\r\nDTSTART:20260111T090000Z\r\nDTEND:20260111T100000Z\r\nSUMMARY:Second\r\n"
		"ATTENDEE:mailto:guest@example.com\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char open_end[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:e@example.com\r\nDTSTART:20260112T100000Z\r\n";
	static const char latin[] =
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:l@example.com\r\nDTSTART:20260112T100000Z\r\nSUMMARY:caf\xe9\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	struct ce_item *item;
	struct ce_item *back;
	struct seen through;
	char *big;
	size_t length;

	/* A turn alone is seen as it is, and is not a change of a record. */
	item = read_item(orphan, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->kind == CE_ITEM_ONE, "a single record", __LINE__);
		check(item->raw != NULL, "with its text", __LINE__);
		back = round_trip(item, __LINE__);
		if (back != NULL) {
			walk_item(back, &through);
			check(strcmp(through.text, "20260112T090000 1768212000 1768215600 Invited once|") == 0, "the turn is seen", __LINE__);
			ce_item_free(back);
		}
		ce_item_free(item);
	}

	refused(task, sizeof(task) - 1, ENOENT, __LINE__);
	refused(memo, sizeof(memo) - 1, ENOENT, __LINE__);
	refused(cancelled, sizeof(cancelled) - 1, ENOENT, __LINE__);
	refused(no_start, sizeof(no_start) - 1, EINVAL, __LINE__);
	refused(open_end, sizeof(open_end) - 1, EINVAL, __LINE__);
	refused(latin, sizeof(latin) - 1, EINVAL, __LINE__);
	refused("", 0, EINVAL, __LINE__);
	refused("not a calendar\r\n", 16, EINVAL, __LINE__);
	refused("BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n\0x", sizeof("BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n\0x") - 1, EINVAL, __LINE__);

	/* Over the limit of a calendar file. */
	length = CE_ICS_MAX + 1;
	big = malloc(length);
	memset(big, 'x', length);
	refused(big, length, EINVAL, __LINE__);
	free(big);

	/* Two events: the first is shown, and nothing is done with it. */
	item = read_item(two, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->event->title != NULL && strcmp(item->event->title, "First") == 0, "the first", __LINE__);
		check(item->event->can == 0, "nothing is done", __LINE__);
		check(item->raw == NULL, "no text to write back", __LINE__);
		check(item->event->person_count == 0, "the other's people are not this event's", __LINE__);
		ce_item_free(item);
	}
}

/* An object with a description of that many bytes, in folded lines. */
static char *
described(
	const char *rule,
	size_t bytes,
	size_t *length)
{
	char *text;
	size_t room;
	size_t used;
	size_t i;

	room = bytes + bytes / 16 + 1024;
	text = malloc(room);
	used = (size_t)snprintf(text, room, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:big@example.com\r\n"
				"DTSTART:20260110T090000Z\r\nDTEND:20260110T100000Z\r\nSUMMARY:Big\r\nLOCATION:Room\r\n"
				"ORGANIZER:mailto:me@example.com\r\nATTENDEE:mailto:guest@example.com\r\n%sDESCRIPTION:", rule);
	for (i = 0; i < bytes; i++) {
		if (i % 64 == 63) {
			memcpy(text + used, "\r\n ", 3);
			used += 3;
		}
		text[used] = 'd';
		used++;
	}
	used += (size_t)snprintf(text + used, room - used, "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
	*length = used;

	/* Succeeded: the caller frees it. */
	return text;
}

/* I6: an object over the size a record keeps is told by its title and times alone. */
static void
test_large(void)
{
	static const char *const rules[] = { "", "RRULE:FREQ=WEEKLY;COUNT=3\r\n" };
	struct ce_item *item;
	struct ce_item *back;
	struct ce_group *group;
	const struct ce_item *one;
	struct seen through;
	char *text;
	size_t length;
	int series;
	int error;

	for (series = 0; series < 2; series++) {
		text = described(rules[series], 520 * 1024, &length);
		item = read_item(text, &self_scheduling, __LINE__);
		free(text);
		if (item == NULL)
			continue;
		check(item->raw == NULL, "no text", __LINE__);
		check(item->event->can == 0, "nothing is done", __LINE__);
		check(item->event->title != NULL && strcmp(item->event->title, "Big") == 0, "the title", __LINE__);
		check(item->event->start.clock.hour == 9 && item->event->end.clock.hour == 10, "the times", __LINE__);
		check(item->event->notes == NULL && item->event->place == NULL && item->event->person_count == 0, "nothing else", __LINE__);
		check(item->partly == series, "a series is told in part", __LINE__);
		back = round_trip(item, __LINE__);
		ce_item_free(item);
		if (back == NULL)
			continue;
		walk_item(back, &through);
		if (series == 0)
			check(strcmp(through.text, "20260110T090000 1768035600 1768039200 Big|") == 0, "one turn", __LINE__);
		else
			check(strcmp(through.text, "20260110T090000 1768035600 1768039200 Big|20260117T090000 1768640400 1768644000 Big|"
					    "20260124T090000 1769245200 1769248800 Big|") == 0, "three turns", __LINE__);
		group = NULL;
		one = back;
		error = ce_items_group(&one, 1, &group);
		check(error == 0 && group != NULL && group->master->can == 0, "and nothing is done in it", __LINE__);
		ce_group_free(group);
		ce_item_free(back);
	}

	/* One just under the limit keeps its text. */
	text = described("", 440 * 1024, &length);
	check(length <= CE_ITEM_RAW_MAX, "under the limit", __LINE__);
	item = read_item(text, &self_scheduling, __LINE__);
	if (item != NULL) {
		check(item->raw != NULL && item->event->can != 0, "kept whole", __LINE__);
		ce_item_free(item);
	}
	free(text);
}

/* Reads a damaged object; what comes back must be usable, and nothing may crash. */
static void
damaged(
	const char *text,
	size_t length)
{
	struct ce_item *item;
	struct ce_item *back;
	struct ce_group *group;
	const struct ce_item *one;
	char *copy;
	char *record;
	size_t record_length;
	int error;

	/* A copy of exactly the length, so that reading past it is seen. */
	copy = malloc(length + (length == 0));
	memcpy(copy, text, length);
	item = NULL;
	error = cd_item_read(copy, length, "/cal/1.ics", "\"e\"", &self_scheduling, &item);
	free(copy);
	check(error == 0 || error == EINVAL || error == ENOENT || error == EMSGSIZE, "the error of a damaged object", __LINE__);
	check((error == 0) == (item != NULL), "a record with no error", __LINE__);
	if (item == NULL)
		return;

	/* The record can be written, read back and put into a series. */
	record = NULL;
	record_length = 0;
	error = ce_item_write(item, &record, &record_length);
	check(error == 0, "a record that was read can be written", __LINE__);
	ce_item_free(item);
	if (error != 0)
		return;
	back = NULL;
	error = ce_item_read(record, record_length, &back);
	check(error == 0, "and read back", __LINE__);
	free(record);
	if (error != 0)
		return;
	group = NULL;
	one = back;
	error = ce_items_group(&one, 1, &group);
	check(error == 0 || error == EINVAL, "and grouped", __LINE__);
	ce_group_free(group);
	ce_item_free(back);
}

/* I7: one byte changed in many ways, and every cut. */
static void
test_damaged(void)
{
	static const char source[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Office Time\r\n"
		"BEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0300\r\nTZOFFSETTO:+0300\r\nEND:STANDARD\r\n"
		"END:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:d@example.com\r\nDTSTART;TZID=Office Time:20260105T100000\r\nDURATION:PT1H\r\n"
		"RRULE:FREQ=WEEKLY;COUNT=5\r\nEXDATE;TZID=Office Time:20260119T100000\r\n"
		"SUMMARY:Damaged\r\nDESCRIPTION:Line\\none\r\nORGANIZER;CN=\"B, C\":mailto:boss@example.com\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED;CN=Me:mailto:me@example.com\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT15M\r\nEND:VALARM\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:d@example.com\r\nRECURRENCE-ID;TZID=Office Time:20260112T100000\r\n"
		"DTSTART;TZID=Office Time:20260112T120000\r\nSUMMARY:Moved\r\nATTENDEE:mailto:me@example.com\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char marks[] = ":;=\"\r\n \t,./-+^\\BEGINEND0123456789\x80\xc3\xff\0";
	unsigned state;
	char *copy;
	size_t length;
	size_t at;
	size_t cut;
	int i;

	length = sizeof(source) - 1;
	for (cut = 0; cut < length; cut++)
		damaged(source, cut);

	/* Five thousand changes of one byte, the same ones every run. */
	state = 7;
	copy = malloc(length);
	for (i = 0; i < 5000; i++) {
		memcpy(copy, source, length);
		state = state * 1103515245U + 12345U;
		at = (state >> 8) % length;
		state = state * 1103515245U + 12345U;
		if ((i & 1) != 0)
			copy[at] = marks[(state >> 8) % (sizeof(marks) - 1)];
		else
			copy[at] = (char)(state >> 16);
		damaged(copy, length);
	}
	free(copy);
}
