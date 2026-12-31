/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of calendarsync, the daemon that keeps the calendars of online
 * accounts in each account's table: one row of struct cs_service per service
 * it speaks to, the rounds of an account's thread, the table's list of
 * calendars and the waiting changes sent (queue.c).
 */

#ifndef CALENDARSYNC_H
#define CALENDARSYNC_H

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/queue.h"

#include <stddef.h>
#include <stdint.h>

/* Calendars of an account at its service, in the service's order. */
struct cs_found {
	struct ce_calendar *calendars;
	size_t count;
};

/* What the service has of an object a waiting change is on. */
struct cs_there {
	struct ce_item *item;		/* NULL: it is gone */
	char *key;			/* of its item in the table */
	struct mj_value *raw;		/* as the service said it, for what it alone knows */
};

/* What one round of one calendar needs.  seen is the service's own, NULL at the start. */
struct cs_stream {
	struct ol_worker *worker;
	const char *base;
	const struct ce_calendar *calendar;
	int64_t now;		/* seconds */
	void *seen;
};

/* One service: a row of the table. */
struct cs_service {
	unsigned service;		/* KL_ONLINE_SERVICE_* */
	int writes;			/* 0: its calendars are only looked at */
	void (*calendars)(struct ol_worker *worker, const char *base, struct cs_found *found, struct ol_outcome *outcome);	/* found is empty unless OL_DONE */
	ol_page_fn *page;		/* its context is a struct cs_stream; NULL: no events yet */
	void (*page_end)(struct cs_stream *stream);
	int (*scope)(const struct ce_calendar *calendar, int64_t now, char *text, size_t room, char from[9], char to[9]);
	int64_t poll_ms;		/* how often a calendar without changes to ask for is read whole */

	/* The writing side; NULL: refused. */
	void (*create)(struct ol_worker *worker, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
	void (*created)(struct ol_worker *worker, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);	/* finds what change made; OL_DONE with settle->gone when it is not there */
	void (*fetch)(struct ol_worker *worker, const struct ol_change *change, const void *item, size_t length, struct cs_there *there, struct ol_outcome *outcome);	/* the object as it is now; item: its record in the table, NULL: read it */
	void (*change)(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct mj_value *left, struct ol_settle *settle, struct ol_outcome *outcome);
	void (*remove)(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
	void (*others)(struct ol_worker *worker, const struct cs_there *there, int *others, struct ol_outcome *outcome);	/* 1: someone but the user is in some part of it */
	int (*as_told)(const struct ce_item *item, struct mj_value *patch);	/* rewrites the new values of a change as the service will tell them back; errno */
	void (*answer)(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, unsigned answer, struct ol_settle *settle, struct ol_outcome *outcome);	/* answers an invitation; answer: CE_ANSWER_YES, _MAYBE or _NO */

	/*
	 * Adds to names, an array of texts, the original names from "from" on that the
	 * service says were removed from a series; a series that is gone adds none.
	 * They are only to be looked at: whether a turn is gone is asked with fetch.
	 * NULL: the service has no such list.
	 */
	void (*cancelled)(struct ol_worker *worker, const char *key, const char *from, struct mj_value *names, struct ol_outcome *outcome);

	int days_inside;	/* 1: create sends the removed days of a new series itself */
};

extern const struct ol_queue_ops cs_queue_ops;	/* queue.c */

const struct cs_service *cs_service_of(unsigned service);	/* NULL: not served */
const struct ol_service *cs_services(size_t *count);		/* the addresses, or a test's */

int cs_begin(struct ol_worker *worker);
void cs_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
void cs_end(struct ol_worker *worker);

void cs_table_written(void);			/* main.c: the alarms look again */

/* Makes the table's calendars those found, at the pace the text above calendars.c tells. */
int cs_calendars_put(struct ol_db *db, const struct cs_found *found, int writes, int64_t now);	/* errno */
int cs_calendars_read(struct ol_db *db, struct ce_calendar **calendars, size_t *count);		/* in their order */
void cs_calendars_free(struct ce_calendar *calendars, size_t count);

void cs_there_clear(struct cs_there *there);		/* queue.c */
int cs_json_copy(const struct mj_value *from, struct mj_value **copy);	/* queue.c; EINVAL, EMSGSIZE, ENOMEM */

/* The name a turn gets when the clock of its series goes from one start to another; all are names as ce_name_of gives them. */
int cs_moved_name(const char *name, const char *from, const char *to, char moved[CE_NAME_ROOM]);	/* queue.c; EINVAL */

#endif
