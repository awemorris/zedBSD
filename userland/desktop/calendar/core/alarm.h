/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's alarms (alarm.c): when the events of a group are to be
 * told before they start, which of them were told already, and the words of
 * the notifications.
 *
 * What was told is kept in a small file (told) in a folder of the user's,
 * with a lock (told.lock) beside it, so that the window of Calendar and a
 * program that watches in the background tell each alarm once.  The file
 * keeps the moment up to which alarms were looked at and a mark for each
 * alarm told: an alarm that is found later than its moment -- an event
 * added after it, or one that arrived from a service -- is still told when
 * the event has not started.  The file holds no title, name or address.
 */

#ifndef CALENDAR_CORE_ALARM_H
#define CALENDAR_CORE_ALARM_H

#include "event.h"
#include "folder.h"

#include <stddef.h>
#include <stdint.h>

/* The most alarms remembered as told. */
#define CE_TOLD_MARKS 512U

/* The most notifications one look gives, the rest being summed into one. */
#define CE_SAY_MAX 5U

/*
 * One alarm of one turn of an event: the event (borrowed from its group),
 * the turn's name, the start and end of the turn and the moment it is to be
 * told.
 */
struct ce_ring {
	const struct ce_event *event;
	char name[CE_NAME_ROOM];
	int64_t start;
	int64_t end;
	int64_t when;
	int all_day;
};

/* One alarm told: its moment and a hash of its event, turn and moment. */
struct ce_mark {
	int64_t when;
	uint64_t turn;
};

/*
 * What was told, while one program looks: the lock it holds (-1 without
 * one), the moment looked up to, the moment before which nothing is told,
 * the marks, and the folder of the file.
 */
struct ce_told {
	int descriptor;
	int64_t until;
	int64_t floor;
	struct ce_mark marks[CE_TOLD_MARKS];
	size_t mark_count;
	char directory[CE_PATH_MAX];
};

/*
 * The words of the notifications, in the language of the user: {1} and on
 * are replaced by the times, the place or the number.
 */
struct ce_words {
	const char *span;		/* "{1}-{2}" */
	const char *span_place;		/* "{1}-{2} - {3}" */
	const char *started;		/* "Started at {1}" */
	const char *all_day;		/* "All day" */
	const char *all_day_place;	/* "{1} - {2}" (the words for all day, the place) */
	const char *many;		/* "{1} events" */
	const char *locked;		/* "You have an event" (the lock screen, and an event without a title) */
	const char *open;		/* "Open Calendar to see them" */
};

/* One notification: its title and words, and the day it opens (YYYY-MM-DD). */
struct ce_say {
	char title[256];
	char body[512];
	char show[12];
};

int ce_told_begin(const char *directory, int64_t now, unsigned wait_ms, struct ce_told *told);
int ce_told_due(const struct ce_told *told, const struct ce_ring *ring, int64_t now);
void ce_told_mark(struct ce_told *told, const struct ce_ring *ring);
int ce_told_take(struct ce_told *told, const struct ce_ring *ring, int64_t now);
int ce_told_end(struct ce_told *told, int64_t until);
void ce_told_drop(struct ce_told *told);

int ce_rings(const struct ce_group *group, int64_t after, int64_t until, const struct ce_zone *shown, const int *standard, size_t standard_count, int (*each)(void *context, const struct ce_ring *ring), void *context);
int64_t ce_ring_next(const struct ce_group *group, int64_t until, const struct ce_zone *shown, const int *standard, size_t standard_count);
int ce_rings_say(const struct ce_ring *rings, size_t count, int64_t now, const struct ce_zone *shown, const struct ce_words *words, struct ce_say *say, size_t *says);

#endif
