/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The accounts' calendars and events, read for showing by a thread of its
 * own (feed.c): the tables the daemon writes, with the changes that wait.
 * The window takes snapshots and gives the part of each to the model, and
 * hands the thread what the user did with an account's event (wish.h),
 * which the thread makes into changes that wait, and what the user chose for
 * a change that could not be made (cf_settle).
 */

#ifndef CALENDAR_FEED_H
#define CALENDAR_FEED_H

#include <stddef.h>
#include <stdint.h>

struct ca_calendar;
struct ca_event;
struct ca_refused;
struct ce_group;
struct ce_ics;
struct cal_calendar;
struct cal_date;
struct cal_days;
struct cal_part;
struct cal_wish;
struct ol_status;

/* A uuid as text, with its NUL (cf_uuid). */
#define CF_UUID_ROOM		37U

/* What the user may choose for a change that could not be made (cf_settle). */
#define CF_SETTLE_AGAIN		1U	/* the daemon sends it again */
#define CF_SETTLE_TWICE		2U	/* again, knowing it may arrive twice */
#define CF_SETTLE_DROP		3U	/* it is discarded */
#define CF_SETTLE_MINE		4U	/* made again on the event as it is now, then the old one discarded */
#define CF_SETTLE_REMAKE	5U	/* the event the service removed made anew, then the change discarded */

/* An account as the feed has it: its calendars are count of the snapshot's from first on. */
struct cf_account {
	char id[33];
	unsigned service;	/* KL_ONLINE_SERVICE_* */
	char address[321];
	size_t first;
	size_t count;
	unsigned refused;	/* changes that could not be made */
};

/* Everything of the accounts at one time; never changed once made. */
struct cf_snapshot {
	struct cf_account *accounts;
	size_t account_count;
	struct cal_calendar *calendars;			/* key "<account>/<stream>", as the service has them */
	const struct ca_calendar **sources;		/* one for each calendar */
	size_t calendar_count;
	const struct ca_event **events;			/* a turn's item is an index into these */
	size_t event_count;
	const struct ca_refused **refused;		/* every account's, in the accounts' order */
	size_t *refused_accounts;			/* the index of the account of each */
	size_t refused_count;
	struct cal_part *part;				/* the taker hands it to cal_model_join and sets NULL */
	void *kept;					/* feed.c's */
};

struct cf_feed;

int cf_open(const char *directory, void (*ready)(void *context), void *context, struct cf_feed **feed);	/* directory: of the kind calendar; ready is called on the feed's thread */
void cf_days(struct cf_feed *feed, const struct cal_days *days);	/* what is wanted now; cheap when it is the same */
void cf_front(struct cf_feed *feed, int front);
void cf_look(struct cf_feed *feed);					/* read again now: something was put into incoming/ */
void cf_sync(struct cf_feed *feed);					/* ask the daemon to ask the services */
int cf_put(struct cf_feed *feed, struct cal_wish *wish);		/* takes the wish; EBUSY: the one before is not answered yet */
/*
 * 1: the answer, once, after its snapshot was taken.  half: only the first of
 * two changes was put.  A copy's: lacks, what it lacks (CE_COPY_* and
 * CAL_COPY_*; EAGAIN: to be agreed to), and span, the first and last day a
 * series kept by its turns holds (two); either may be NULL.
 */
int cf_put_done(struct cf_feed *feed, int *error, int *half, unsigned *lacks, struct cal_date *span);
int cf_settle(struct cf_feed *feed, const char *account, uint64_t seq, unsigned how, int tell);	/* EBUSY: the one before is not done */
int cf_settle_done(struct cf_feed *feed, int *error, int *half);		/* 1: the answer, once, after its snapshot was taken; half: a new change was put but the old one not discarded */
int cf_take(struct cf_feed *feed, struct cf_snapshot **snapshot);	/* 1: a newer one, the caller's */
int cf_status(struct cf_feed *feed, struct ol_status *status);		/* 1: changed since the last time */
void cf_snapshot_free(struct cf_snapshot *snapshot);
void *cf_view_hold(const struct cf_snapshot *snapshot, size_t calendar);	/* the events of one of its calendars stay until cf_view_release; NULL: none */
void cf_view_release(void *held);
void cf_close(struct cf_feed *feed);

/* The parts of a copy, also for the copy of a whole calendar (copy-all.c); on any thread. */
int cf_uuid(char uuid[CF_UUID_ROOM]);
int cf_copy_text(const struct ce_group *group, const char *raw, const char *uid, struct ce_ics **ics, struct ce_group **copy, unsigned *lacks);	/* the copy and its file, the caller's */
int cf_copy_keep(const char *folder, const char *uid, const char *category, struct ce_ics *ics);	/* <uid>.ics in folder */

#endif
