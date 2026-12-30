/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The people of a meeting (meeting.h): the host, how the others answered and
 * the order they are listed in.  The others are those who are neither the
 * user nor the host; the host has a line of its own, and rooms answer for no
 * one.
 */

#include "meeting.h"

#include <string.h>

/* Where each answer comes in the list; rooms come after them all. */
#define MEETING_RANK_ROOM	4
#define MEETING_RANKS		5

static int meeting_other(const struct ce_person *person);
static int meeting_rank(const struct ce_person *person);

/*
 * Reads who hosts a meeting and how the others answered.
 */
void
cal_meeting_of(
	const struct ce_event *event,
	struct cal_meeting *meeting)
{
	const struct ce_person *person;
	size_t at;
	int other;

	memset(meeting, 0, sizeof(*meeting));

	/* The host, and whether it is the user. */
	for (at = 0U; at < event->person_count; at++) {
		person = &event->people[at];
		if (person->host && meeting->host == NULL)
			meeting->host = person;
		if (person->host && person->self)
			meeting->mine = 1;
	}
	if (event->answer == CE_ANSWER_HOST)
		meeting->mine = 1;

	/* The others' answers, rooms left out. */
	for (at = 0U; at < event->person_count; at++) {
		person = &event->people[at];
		other = meeting_other(person);
		if (!other || person->part == CE_PART_ROOM)
			continue;
		if (person->answer == CE_ANSWER_YES)
			meeting->yes++;
		else if (person->answer == CE_ANSWER_MAYBE)
			meeting->maybe++;
		else if (person->answer == CE_ANSWER_NO)
			meeting->no++;
		else
			meeting->none++;
	}

	/* Those the service keeps to itself. */
	if (event->people_all > event->person_count)
		meeting->unseen = event->people_all - event->person_count;
}

/*
 * Lists the others who have a name or an address: those who said yes, maybe,
 * no, then those with no answer, and rooms last, each in the event's order.
 * Writes at most room of them and returns how many there are.
 */
size_t
cal_meeting_order(
	const struct ce_event *event,
	const struct ce_person **people,
	size_t room)
{
	const struct ce_person *person;
	const char *name;
	size_t count;
	size_t at;
	int rank;
	int other;
	int place;

	count = 0U;
	for (rank = 0; rank < MEETING_RANKS; rank++) {
		for (at = 0U; at < event->person_count; at++) {
			person = &event->people[at];
			other = meeting_other(person);
			place = meeting_rank(person);
			name = cal_person_name(person);
			if (!other || place != rank || name == NULL)
				continue;
			if (count < room)
				people[count] = person;
			count++;
		}
	}

	return count;
}

/*
 * Gives what a person is called: the name, else the address, else NULL.
 */
const char *
cal_person_name(
	const struct ce_person *person)
{
	if (person->name != NULL && person->name[0] != '\0')
		return person->name;
	if (person->mail != NULL && person->mail[0] != '\0')
		return person->mail;

	/* Succeeded: there is nothing to call the person by. */
	return NULL;
}

/* Whether a person is one of the others: neither the user nor the host. */
static int
meeting_other(
	const struct ce_person *person)
{
	return !person->self && !person->host;
}

/* A person's place in the list by the answer; a room's is the last. */
static int
meeting_rank(
	const struct ce_person *person)
{
	if (person->part == CE_PART_ROOM)
		return MEETING_RANK_ROOM;
	if (person->answer == CE_ANSWER_YES)
		return 0;
	if (person->answer == CE_ANSWER_MAYBE)
		return 1;
	if (person->answer == CE_ANSWER_NO)
		return 2;

	/* Succeeded: no answer comes before the rooms. */
	return 3;
}
