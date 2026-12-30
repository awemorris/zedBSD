/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One account's calendars and events as they are to be shown (account-read.c):
 * what the daemon wrote to the account's table with the changes that still
 * wait laid over it.  Nothing is written.
 */

#ifndef CALENDAR_ACCOUNT_READ_H
#define CALENDAR_ACCOUNT_READ_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/libonline/pending.h"

/* One event as it is to be shown: a series or a single one. */
struct ca_event {
	char *key;		/* i/<stream>/<id>, of a series the master's */
	struct ce_group *group;	/* with the changes that wait laid over it */
	char *etag;		/* as the service has it; NULL: none */
	char last[37];		/* the last change that waits for it, "" for none */
	unsigned marks;		/* CE_WAITING, CE_REFUSED */
};

/* One calendar with its events, by key. */
struct ca_calendar {
	struct ce_calendar info;
	struct ca_event *events;
	size_t count;
};

/* A change that could not be made, for the user to choose what becomes of it. */
struct ca_refused {
	uint64_t seq;
	unsigned op;			/* CE_OP_* */
	unsigned fields;		/* CE_F_* it changes */
	char error[17];			/* a word of libonline/words.h */
	char *detail;			/* NULL: none */
	char *title;			/* "" when nobody knows it */
	char name[20];			/* the turn; "": the event or the series */
	int part;			/* it cuts a series short for a new one */
	int gone;			/* the service has the event, or that turn, no more */
	size_t calendar;		/* into the view's calendars; SIZE_MAX: none */
	char *etag;			/* of theirs; NULL: none */
	struct ce_group *theirs;	/* as the service has it; NULL: gone or never there */
	struct ce_group *mine;		/* with the changes laid over; NULL: nothing to be seen */
};

/* An account as it is to be shown; never changed once made. */
struct ca_view {
	char id[33];
	unsigned service;	/* KL_ONLINE_SERVICE_* */
	char address[321];
	struct ca_calendar *calendars;
	size_t count;
	size_t unreadable;	/* items and calendars left out */
	struct ca_refused *refused;	/* by seq */
	size_t refused_count;
};

struct ca_reader;		/* one thread's */

int ca_reader_open(const char *directory, const struct ol_card *card, struct ca_reader **reader);	/* ENOENT, ENOTSUP, ENOMEM and errors of the table */
int ca_reader_read(struct ca_reader *reader, struct ca_view **view);	/* the caller's; NULL: nothing changed since the last one */
int ca_reader_key(struct ca_reader *reader, const char *key, char *now, size_t room);	/* the key as it is now, the same one if unchanged; ERANGE, ENOMEM */
const struct ol_change *ca_reader_change(const struct ca_reader *reader, uint64_t seq);	/* a waiting change of the last view; NULL: none */
int ca_reader_raw(struct ca_reader *reader, const char *key, char **raw);	/* the service's own iCalendar of an item, the caller's; NULL and 0: none */
void ca_reader_close(struct ca_reader *reader);
void ca_view_free(struct ca_view *view);

#endif
