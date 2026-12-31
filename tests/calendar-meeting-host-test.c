/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's people of a meeting (meeting.c): one's own meeting, another's
 * and one whose host is not known, people without a name or without
 * anything, rooms, and a long list with people the service keeps.
 *
 *   calendar-meeting-host-test
 */

#include "meeting.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The people a long meeting has, and those the service says there are. */
#define TEST_MANY	200U
#define TEST_UNSEEN	17U

static int test_failures;

int main(void);
static void test_case_mine(void);
static void test_case_others(void);
static void test_case_names(void);
static void test_case_many(void);
static struct ce_event *test_event(void);
static void test_person(struct ce_event *event, const char *name, const char *mail, unsigned answer, unsigned part, int self, int host);
static void test_expect(const char *name, int good);

int
main(
	void)
{
	test_case_mine();
	test_case_others();
	test_case_names();
	test_case_many();
	if (test_failures != 0) {
		printf("calendar-meeting: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("calendar-meeting: PASS\n");
	return 0;
}

/* M1: one's own meeting, by the host's flag or by the event's answer. */
static void
test_case_mine(
	void)
{
	struct ce_event *event;
	struct cal_meeting meeting;
	const struct ce_person *people[8];
	size_t count;

	event = test_event();
	test_person(event, "Me", "me@example.com", CE_ANSWER_HOST, CE_PART_MUST, 1, 1);
	test_person(event, "Ann", "ann@example.com", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	test_person(event, "Bob", "bob@example.com", CE_ANSWER_NONE, CE_PART_MUST, 0, 0);
	event->answer = CE_ANSWER_HOST;
	cal_meeting_of(event, &meeting);
	test_expect("mine-host", meeting.mine && meeting.host == &event->people[0]);
	test_expect("mine-counts", meeting.yes == 1U && meeting.maybe == 0U && meeting.no == 0U && meeting.none == 1U && meeting.unseen == 0U);
	count = cal_meeting_order(event, people, 8U);
	test_expect("mine-order", count == 2U && people[0] == &event->people[1] && people[1] == &event->people[2]);
	ce_event_free(event);

	/* The service's own answer of host, with no one flagged. */
	event = test_event();
	test_person(event, "Ann", "ann@example.com", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	event->answer = CE_ANSWER_HOST;
	cal_meeting_of(event, &meeting);
	test_expect("mine-by-answer", meeting.mine && meeting.host == NULL && meeting.yes == 1U);
	ce_event_free(event);
}

/* M2: another's meeting, a host not known, and rooms left out of the counts. */
static void
test_case_others(
	void)
{
	struct ce_event *event;
	struct cal_meeting meeting;
	const struct ce_person *people[8];
	size_t count;

	event = test_event();
	test_person(event, "Room 4", "room4@example.com", CE_ANSWER_NONE, CE_PART_ROOM, 0, 0);
	test_person(event, "Sato", "sato@example.com", CE_ANSWER_HOST, CE_PART_MUST, 0, 1);
	test_person(event, "Kato", "kato@example.com", CE_ANSWER_NO, CE_PART_MUST, 0, 0);
	test_person(event, "Ito", "ito@example.com", CE_ANSWER_MAYBE, CE_PART_MAY, 0, 0);
	test_person(event, "Me", "me@example.com", CE_ANSWER_NONE, CE_PART_MUST, 1, 0);
	test_person(event, "Tanaka", "tanaka@example.com", CE_ANSWER_NONE, CE_PART_MUST, 0, 0);
	test_person(event, "Suzuki", "suzuki@example.com", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	cal_meeting_of(event, &meeting);
	test_expect("others-host", !meeting.mine && meeting.host == &event->people[1]);
	test_expect("others-counts", meeting.yes == 1U && meeting.maybe == 1U && meeting.no == 1U && meeting.none == 1U);
	count = cal_meeting_order(event, people, 8U);
	test_expect("others-order", count == 5U && people[0] == &event->people[6] && people[1] == &event->people[3] && people[2] == &event->people[2] && people[3] == &event->people[5] && people[4] == &event->people[0]);

	/* Only the room asked for is written. */
	people[2] = NULL;
	count = cal_meeting_order(event, people, 2U);
	test_expect("others-room", count == 5U && people[1] == &event->people[3] && people[2] == NULL);
	ce_event_free(event);

	/* No host said. */
	event = test_event();
	test_person(event, "Me", "me@example.com", CE_ANSWER_NONE, CE_PART_MUST, 1, 0);
	test_person(event, "Ann", "ann@example.com", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	cal_meeting_of(event, &meeting);
	test_expect("no-host", !meeting.mine && meeting.host == NULL && meeting.yes == 1U);
	ce_event_free(event);
}

/* M3: a person without a name is shown by the address; one without either is only counted. */
static void
test_case_names(
	void)
{
	struct ce_event *event;
	struct cal_meeting meeting;
	const struct ce_person *people[8];
	const char *name;
	size_t count;

	event = test_event();
	test_person(event, NULL, "ann@example.com", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	test_person(event, "", "", CE_ANSWER_YES, CE_PART_MUST, 0, 0);
	test_person(event, "Bob", NULL, CE_ANSWER_NO, CE_PART_MUST, 0, 0);
	cal_meeting_of(event, &meeting);
	test_expect("names-counts", meeting.yes == 2U && meeting.no == 1U);
	count = cal_meeting_order(event, people, 8U);
	test_expect("names-listed", count == 2U && people[0] == &event->people[0] && people[1] == &event->people[2]);
	name = cal_person_name(&event->people[0]);
	test_expect("name-address", name != NULL && strcmp(name, "ann@example.com") == 0);
	name = cal_person_name(&event->people[2]);
	test_expect("name-name", name != NULL && strcmp(name, "Bob") == 0);
	name = cal_person_name(&event->people[1]);
	test_expect("name-none", name == NULL);
	ce_event_free(event);
}

/* M3: two hundred people, in order, with more the service keeps. */
static void
test_case_many(
	void)
{
	static const unsigned answers[4] = { CE_ANSWER_NONE, CE_ANSWER_NO, CE_ANSWER_MAYBE, CE_ANSWER_YES };
	static const struct ce_person *people[TEST_MANY];
	struct ce_event *event;
	struct cal_meeting meeting;
	char name[32];
	size_t count;
	size_t i;
	int good;

	event = test_event();
	for (i = 0U; i < TEST_MANY; i++) {
		(void)snprintf(name, sizeof(name), "p%zu@example.com", i);
		test_person(event, NULL, name, answers[i % 4U], CE_PART_MUST, 0, 0);
	}
	event->people_all = TEST_MANY + TEST_UNSEEN;
	cal_meeting_of(event, &meeting);
	test_expect("many-counts", meeting.yes == 50U && meeting.maybe == 50U && meeting.no == 50U && meeting.none == 50U && meeting.unseen == TEST_UNSEEN);
	count = cal_meeting_order(event, people, TEST_MANY);
	good = count == TEST_MANY;
	for (i = 0U; good && i < TEST_MANY; i++)
		good = people[i]->answer == answers[3U - i / 50U];
	test_expect("many-order", good && people[0] == &event->people[3] && people[1] == &event->people[7]);
	ce_event_free(event);
}

/* An event with no one yet. */
static struct ce_event *
test_event(
	void)
{
	struct ce_event *event;

	event = ce_event_new();
	if (event == NULL)
		exit(2);
	return event;
}

/* Adds a person to an event. */
static void
test_person(
	struct ce_event *event,
	const char *name,
	const char *mail,
	unsigned answer,
	unsigned part,
	int self,
	int host)
{
	struct ce_person *people;
	struct ce_person *person;

	people = realloc(event->people, (event->person_count + 1U) * sizeof(*people));
	if (people == NULL)
		exit(2);
	event->people = people;
	person = &people[event->person_count];
	memset(person, 0, sizeof(*person));
	if (name != NULL)
		person->name = strdup(name);
	if (mail != NULL)
		person->mail = strdup(mail);
	person->answer = answer;
	person->part = part;
	person->self = self;
	person->host = host;
	event->person_count++;
}

/* Prints whether a check passed and counts the failures. */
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
