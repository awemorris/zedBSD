/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread that reads the accounts (feed.h): it looks at the accounts of
 * the kind calendar, reads each account's table with the changes that wait
 * (account-read.c), and makes a snapshot of all of them for the window to
 * take, with the part the model shows beside the local events (model.h).
 *
 * It looks every few seconds while the window is in front and every minute
 * behind it; the daemon's word that a store changed (libonline/control.h)
 * makes it read that account at once, and while in front it tells the daemon
 * so.  A table that cannot be read keeps what was read before.  The lock is
 * held only to pass requests and snapshots; reading and expanding are done
 * without it.
 *
 * The one thing it writes is what the user did (wish.h): the thread reads
 * the account again, checks that what the wish changes was not changed since
 * the event was opened, makes the changes against the event as it is now
 * (core/change.h) and puts them into the account's incoming/ for the daemon,
 * the first of two before the second.  The answer is given with a snapshot
 * that already holds the changes.
 */

#include "feed.h"
#include "account-read.h"
#include "model.h"
#include "wish.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/libonline/queue.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * The milliseconds between two looks, in front and behind, before a table
 * that failed is read again, and between two times the daemon hears the
 * window is in front.
 */
#ifndef CF_LOOK_MS
#define CF_LOOK_MS		5000
#endif
#ifndef CF_BEHIND_MS
#define CF_BEHIND_MS		60000
#endif
#ifndef CF_RETRY_MS
#define CF_RETRY_MS		60000
#endif
#ifndef CF_FRONT_MS
#define CF_FRONT_MS		50000
#endif

/* The milliseconds the daemon has to answer what the user chose for a refused change. */
#ifndef CF_SETTLE_MS
#define CF_SETTLE_MS		10000
#endif

/* The most accounts (as many as ol_cards_read gives), and the colors of calendars the service gives none. */
#define FEED_SLOTS		64U
#define FEED_COLORS		8U

/* The room of an event's key, and the most rules of a series. */
#define FEED_KEY_ROOM		(OL_DB_KEY_MAX + 1U)
#define FEED_RULE_MAX		4U

/* An account's view, held by the thread and by the snapshots that show it. */
struct feed_view {
	unsigned holders;
	struct ca_view *view;
};

/* The views a snapshot holds. */
struct feed_kept {
	struct feed_view **views;
	size_t count;
};

/* One account as the thread follows it. */
struct feed_slot {
	struct ol_card card;
	struct ca_reader *reader;	/* NULL: not open */
	struct feed_view *view;		/* the last one read; NULL: none yet */
	uint64_t retry_ms;		/* not read again before this time; 0: at any look */
	int told;			/* to be read now, the daemon said it changed or it is new */
};

/* What the user chose for a change that could not be made. */
struct feed_choice {
	char account[33];
	uint64_t seq;
	unsigned how;		/* CF_SETTLE_* */
	int tell;
};

/*
 * The feed: the requests and the snapshot not taken yet under the lock, and
 * the accounts, which only the thread touches.
 */
struct cf_feed {
	char directory[PATH_MAX];
	void (*ready)(void *context);
	void *context;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	struct ol_watch *watch;		/* NULL: the accounts are only looked at */

	int stop;
	int look;
	int notified;
	int front;
	int came;			/* the window came to the front */
	int has_days;
	int days_new;
	struct cal_days days;
	struct cf_snapshot *snapshot;

	/* What the user did: handed over, being carried out, then its answer until taken. */
	struct cal_wish *wish;
	int busy;
	int done;
	int done_error;
	int done_half;

	/* What the user chose for a refused change: handed over, waiting for the daemon, then its answer until taken. */
	struct feed_choice choice;
	int choice_asked;
	int choice_busy;
	int choice_done;
	int choice_error;
	int choice_half;
	int status_unseen;	/* the thread read the daemon's new state, so the window is told it once more */

	/* The thread's: the request the daemon is to answer (0: none), when it was sent, whether changes were put before it, and its answer. */
	uint32_t request;
	uint64_t request_ms;
	int request_placed;
	int request_answered;
	int request_error;

	/* The thread's: the accounts by id, whether a snapshot is due, how many accounts the last one had, and the last look and word to the daemon. */
	struct feed_slot slots[FEED_SLOTS];
	struct feed_slot spare[FEED_SLOTS];
	size_t slot_count;
	size_t given;
	int changed;
	uint64_t looked_ms;
	uint64_t front_sent_ms;
};

/* The holders of every view are counted under one lock, since a snapshot may outlive its feed. */
static pthread_mutex_t feed_holders_lock = PTHREAD_MUTEX_INITIALIZER;

/* The colors of calendars the service gives none. */
static const uint32_t feed_colors[FEED_COLORS] = {
	0x2f7cf6U, 0xe5484dU, 0x30a46cU, 0xf59e0bU, 0x8e4ec6U, 0x0894b3U, 0xd6409fU, 0x978365U
};

static void *feed_run(void *argument);
static void feed_wait(struct cf_feed *feed);
static void feed_notify(void *context);
static void feed_cards(struct cf_feed *feed);
static int feed_choose(struct cf_feed *feed, const struct feed_choice *choice, uint64_t now, int *half);
static int feed_replace(struct cf_feed *feed, struct feed_slot *slot, const struct ca_refused *refused, const struct feed_choice *choice, int *half);
static int feed_ask(struct cf_feed *feed, const struct feed_choice *choice);
static void feed_settled(struct cf_feed *feed, const struct cal_days *days, uint64_t now, int error, int half);
static struct feed_slot *feed_slot_id(struct cf_feed *feed, const char *account);
static const struct ca_refused *feed_refused(const struct feed_slot *slot, uint64_t seq);
static int feed_running(struct cf_feed *feed);
static void feed_told(struct cf_feed *feed);
static void feed_read(struct cf_feed *feed, struct feed_slot *slot, uint64_t now);
static void feed_slot_close(struct feed_slot *slot);
static void feed_view_hold(struct feed_view *held);
static void feed_view_release(struct feed_view *held);
static struct cf_snapshot *feed_snapshot(const struct cf_feed *feed, const struct cal_days *days);
static void feed_calendar(struct cal_calendar *calendar, const struct ol_card *card, const struct ca_calendar *source);
static void feed_publish(struct cf_feed *feed, struct cf_snapshot *snapshot);
static void feed_wish(struct cf_feed *feed, struct cal_wish *wish, const struct cal_days *days, uint64_t now);
static int feed_carry_out(struct cf_feed *feed, const struct cal_wish *wish, uint64_t now, int *half);
static struct feed_slot *feed_slot_of(struct cf_feed *feed, const char *calendar);
static int feed_changes(const struct feed_slot *slot, const struct cal_wish *wish, struct ce_changes *changes);
static int feed_find(const struct feed_slot *slot, const char *key, const struct ca_event **found);
static const struct ca_event *feed_event(const struct ca_view *view, const char *key);
static int feed_fits(const struct cal_wish *wish, const struct ce_group *group, const char *etag);
static int feed_rules_may_be_cut(const struct ce_group *group);
static int feed_turn(const struct ce_group *group, const char *name, struct ce_group **holder, const struct ce_event **turn);
static int feed_field_same(const char *field, const struct ce_group *a, const struct ce_event *a_event, const struct ce_group *b, const struct ce_event *b_event);
static int feed_value(const struct ce_group *group, const struct ce_event *event, const char *field, struct mj_value **value);
static int feed_put(const char *directory, const struct ce_changes *changes, int *half);
static void feed_answer(struct cf_feed *feed, struct cf_snapshot *snapshot, int error, int half);
static void feed_front(struct cf_feed *feed, int came, uint64_t now);
static void feed_copy(char *out, size_t room, const char *text);
static int feed_days_same(const struct cal_days *a, const struct cal_days *b);
static uint64_t feed_now(void);

/*
 * Starts the thread on the directory of the kind calendar; it reads at once
 * and gives snapshots once the days wanted are told.  Returns 0, EINVAL,
 * ENAMETOOLONG, ENOMEM or the errno of the thread's making.
 */
int
cf_open(
	const char *directory,
	void (*ready)(void *context),
	void *context,
	struct cf_feed **feed)
{
	static const char *const kinds[1] = { "calendar" };
	pthread_condattr_t attributes;
	struct cf_feed *made;
	int written;
	int error;

	/* Gives the caller nothing on every failure. */
	if (feed == NULL)
		return EINVAL;
	*feed = NULL;
	if (directory == NULL || ready == NULL)
		return EINVAL;

	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	written = snprintf(made->directory, sizeof(made->directory), "%s", directory);
	if (written < 0 || (size_t)written >= sizeof(made->directory)) {
		free(made);
		return ENAMETOOLONG;
	}
	made->ready = ready;
	made->context = context;
	made->look = 1;

	/* The lock, and a wait that follows the clock which is never set. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}
	error = pthread_condattr_init(&attributes);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(&made->wake, &attributes);
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The daemon followed on its control socket; without it the accounts are only looked at. */
	error = ol_watch_open(kinds, 1U, "calendar", feed_notify, made, &made->watch);
	if (error != 0)
		made->watch = NULL;

	/* The thread, which looks at once. */
	error = pthread_create(&made->thread, NULL, feed_run, made);
	if (error != 0) {
		ol_watch_close(made->watch);
		(void)pthread_cond_destroy(&made->wake);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Succeeded: the feed is the caller's. */
	*feed = made;
	return 0;
}

/*
 * Tells the days snapshots are wanted for; nothing happens when they are the
 * same as before.
 */
void
cf_days(
	struct cf_feed *feed,
	const struct cal_days *days)
{
	int same;

	if (feed == NULL || days == NULL)
		return;
	(void)pthread_mutex_lock(&feed->lock);
	same = 0;
	if (feed->has_days)
		same = feed_days_same(&feed->days, days);
	if (!same) {
		feed->days = *days;
		feed->has_days = 1;
		feed->days_new = 1;
		(void)pthread_cond_signal(&feed->wake);
	}
	(void)pthread_mutex_unlock(&feed->lock);
}

/*
 * Tells whether the window is in front, where the accounts are looked at more
 * often.
 */
void
cf_front(
	struct cf_feed *feed,
	int front)
{
	if (feed == NULL)
		return;
	(void)pthread_mutex_lock(&feed->lock);
	if (front && !feed->front)
		feed->came = 1;
	feed->front = front != 0;
	(void)pthread_cond_signal(&feed->wake);
	(void)pthread_mutex_unlock(&feed->lock);
}

/*
 * Reads the accounts again now.
 */
void
cf_look(
	struct cf_feed *feed)
{
	if (feed == NULL)
		return;
	(void)pthread_mutex_lock(&feed->lock);
	feed->look = 1;
	(void)pthread_cond_signal(&feed->wake);
	(void)pthread_mutex_unlock(&feed->lock);
}

/*
 * Asks the daemon to ask the services.
 */
void
cf_sync(
	struct cf_feed *feed)
{
	if (feed == NULL || feed->watch == NULL)
		return;
	(void)ol_watch_send(feed->watch, 0U, OL_OP_SYNC, "{}", NULL);
}

/*
 * Hands the thread what the user did with an account's event; the wish is
 * taken in every case.  Returns 0, EINVAL, or EBUSY while the one before is
 * not answered.
 */
int
cf_put(
	struct cf_feed *feed,
	struct cal_wish *wish)
{
	int error;

	if (feed == NULL || wish == NULL) {
		cal_wish_free(wish);
		return EINVAL;
	}

	/* One at a time, so that each answer is of the operation waited for. */
	error = 0;
	(void)pthread_mutex_lock(&feed->lock);
	if (feed->wish != NULL || feed->busy || feed->done) {
		error = EBUSY;
	} else {
		feed->wish = wish;
		(void)pthread_cond_signal(&feed->wake);
	}
	(void)pthread_mutex_unlock(&feed->lock);
	if (error != 0) {
		cal_wish_free(wish);
		return error;
	}

	/* Succeeded: ready is called when it is carried out. */
	return 0;
}

/*
 * Gives the answer of the last wish, once: 1 with error 0 and half when the
 * changes were put, else the errno.  It waits until the snapshot made with it
 * was taken, so that the window shows the changes when it hears of them.
 */
int
cf_put_done(
	struct cf_feed *feed,
	int *error,
	int *half)
{
	int done;

	if (feed == NULL || error == NULL || half == NULL)
		return 0;
	(void)pthread_mutex_lock(&feed->lock);
	done = feed->done && feed->snapshot == NULL;
	if (done) {
		*error = feed->done_error;
		*half = feed->done_half;
		feed->done = 0;
	}
	(void)pthread_mutex_unlock(&feed->lock);

	/* Reports whether there was one. */
	return done;
}

/*
 * Hands the thread what the user chose for a change that could not be made.
 * Returns 0, EINVAL, or EBUSY while the one before is not done.
 */
int
cf_settle(
	struct cf_feed *feed,
	const char *account,
	uint64_t seq,
	unsigned how,
	int tell)
{
	int written;
	int error;

	if (feed == NULL || account == NULL || seq == 0U || how < CF_SETTLE_AGAIN || how > CF_SETTLE_REMAKE)
		return EINVAL;

	/* One at a time, as the answer is of the one waited for. */
	error = 0;
	(void)pthread_mutex_lock(&feed->lock);
	if (feed->choice_asked || feed->choice_busy || feed->choice_done) {
		error = EBUSY;
	} else {
		written = snprintf(feed->choice.account, sizeof(feed->choice.account), "%s", account);
		if (written < 0 || (size_t)written >= sizeof(feed->choice.account)) {
			error = EINVAL;
		} else {
			feed->choice.seq = seq;
			feed->choice.how = how;
			feed->choice.tell = tell != 0;
			feed->choice_asked = 1;
			(void)pthread_cond_signal(&feed->wake);
		}
	}
	(void)pthread_mutex_unlock(&feed->lock);
	if (error != 0)
		return error;

	/* Succeeded: ready is called when it is done. */
	return 0;
}

/*
 * Gives the answer of the last choice, once, after the snapshot made with it
 * was taken: 1 with its errno (0: done; ETIMEDOUT: the daemon did not answer
 * and may still do it), and half when the new change was put but the old one
 * not discarded.
 */
int
cf_settle_done(
	struct cf_feed *feed,
	int *error,
	int *half)
{
	int done;

	if (feed == NULL || error == NULL || half == NULL)
		return 0;
	(void)pthread_mutex_lock(&feed->lock);
	done = feed->choice_done && feed->snapshot == NULL;
	if (done) {
		*error = feed->choice_error;
		*half = feed->choice_half;
		feed->choice_done = 0;
	}
	(void)pthread_mutex_unlock(&feed->lock);

	/* Reports whether there was one. */
	return done;
}

/*
 * Takes the newest snapshot not taken yet: 1 with it (the caller's to free),
 * or 0.
 */
int
cf_take(
	struct cf_feed *feed,
	struct cf_snapshot **snapshot)
{
	if (snapshot == NULL)
		return 0;
	*snapshot = NULL;
	if (feed == NULL)
		return 0;
	(void)pthread_mutex_lock(&feed->lock);
	*snapshot = feed->snapshot;
	feed->snapshot = NULL;
	(void)pthread_mutex_unlock(&feed->lock);

	/* Reports whether there was one. */
	return *snapshot != NULL;
}

/*
 * Gives the daemon's state: 1 when it changed since the last time.
 */
int
cf_status(
	struct cf_feed *feed,
	struct ol_status *status)
{
	int changed;

	if (feed == NULL || feed->watch == NULL)
		return 0;

	/* The watch keeps the state under its own lock; a new state the thread read first is told here too. */
	changed = ol_watch_get(feed->watch, 0U, status);
	(void)pthread_mutex_lock(&feed->lock);
	if (feed->status_unseen) {
		changed = 1;
		feed->status_unseen = 0;
	}
	(void)pthread_mutex_unlock(&feed->lock);

	return changed;
}

/*
 * Frees a snapshot, and the views no other holds.
 */
void
cf_snapshot_free(
	struct cf_snapshot *snapshot)
{
	struct feed_kept *kept;
	size_t at;

	if (snapshot == NULL)
		return;
	cal_part_free(snapshot->part);
	kept = snapshot->kept;
	if (kept != NULL) {
		for (at = 0; at < kept->count; at++)
			feed_view_release(kept->views[at]);
		free(kept->views);
		free(kept);
	}
	free(snapshot->accounts);
	free(snapshot->calendars);
	free(snapshot->sources);
	free(snapshot->events);
	free(snapshot->refused);
	free(snapshot->refused_accounts);
	free(snapshot);
}

/*
 * Stops the thread and frees the feed; snapshots taken stay the caller's.
 */
void
cf_close(
	struct cf_feed *feed)
{
	size_t at;

	if (feed == NULL)
		return;
	(void)pthread_mutex_lock(&feed->lock);
	feed->stop = 1;
	(void)pthread_cond_signal(&feed->wake);
	(void)pthread_mutex_unlock(&feed->lock);
	(void)pthread_join(feed->thread, NULL);

	/* The watch stops before the lock its notify takes goes. */
	ol_watch_close(feed->watch);
	for (at = 0; at < feed->slot_count; at++)
		feed_slot_close(&feed->slots[at]);
	cf_snapshot_free(feed->snapshot);
	cal_wish_free(feed->wish);
	(void)pthread_cond_destroy(&feed->wake);
	(void)pthread_mutex_destroy(&feed->lock);
	free(feed);
}

/* The thread: waits, reads what is to be read, and gives a snapshot when something changed. */
static void *
feed_run(
	void *argument)
{
	struct cf_snapshot *snapshot;
	struct cf_feed *feed;
	struct cal_wish *wish;
	struct cal_days days;
	uint64_t now;
	uint64_t interval;
	size_t at;
	int stop;
	int look;
	int notified;
	int front;
	int came;
	int has_days;
	int days_new;
	int word;
	struct feed_choice choice;
	int asked;
	int half;
	int error;

	feed = argument;
	for (;;) {
		/* What is asked, taken under the lock. */
		(void)pthread_mutex_lock(&feed->lock);
		feed_wait(feed);
		stop = feed->stop;
		look = feed->look;
		notified = feed->notified;
		front = feed->front;
		came = feed->came;
		has_days = feed->has_days;
		days_new = feed->days_new;
		days = feed->days;
		wish = feed->wish;
		feed->wish = NULL;
		if (wish != NULL)
			feed->busy = 1;
		asked = feed->choice_asked;
		choice = feed->choice;
		if (asked) {
			feed->choice_asked = 0;
			feed->choice_busy = 1;
		}
		feed->look = 0;
		feed->notified = 0;
		feed->came = 0;
		feed->days_new = 0;
		(void)pthread_mutex_unlock(&feed->lock);

		/* A wish handed over is carried out even as the feed closes: the user already pressed. */
		if (stop && wish == NULL && !asked)
			break;

		/* A look once its time came reads every account; the daemon's word reads those it names. */
		now = feed_now();
		interval = CF_BEHIND_MS;
		if (front)
			interval = CF_LOOK_MS;
		if (now - feed->looked_ms >= interval)
			look = 1;
		if (look || notified) {
			feed_cards(feed);
			if (notified)
				feed_told(feed);
			for (at = 0; at < feed->slot_count; at++) {
				if (look || feed->slots[at].told)
					feed_read(feed, &feed->slots[at], now);
				feed->slots[at].told = 0;
			}
		}
		if (look)
			feed->looked_ms = now;
		if (front)
			feed_front(feed, came, now);
		if (days_new)
			feed->changed = 1;

		/* What the user did, answered with a snapshot of its own. */
		if (wish != NULL) {
			if (has_days)
				feed_wish(feed, wish, &days, now);
			else
				feed_wish(feed, wish, NULL, now);
		}

		/* What the user chose for a refused change: started, then ended by the daemon's answer or its time. */
		if (asked) {
			half = 0;
			error = feed_choose(feed, &choice, now, &half);
			if (error != 0 && has_days)
				feed_settled(feed, &days, now, error, half);
			else if (error != 0)
				feed_settled(feed, NULL, now, error, half);
		} else if (feed->request != 0U && (feed->request_answered || now - feed->request_ms >= CF_SETTLE_MS)) {
			error = ETIMEDOUT;
			if (feed->request_answered)
				error = feed->request_error;
			half = feed->request_placed && error != 0;
			if (has_days)
				feed_settled(feed, &days, now, error, half);
			else
				feed_settled(feed, NULL, now, error, half);
		}
		if (stop)
			break;

		/* The window hears of the daemon's state too, with a snapshot or without. */
		word = notified;

		/* A snapshot when something changed; none while there is and was no account. */
		if (feed->slot_count == 0U && feed->given == 0U)
			feed->changed = 0;
		snapshot = NULL;
		if (feed->changed && has_days)
			snapshot = feed_snapshot(feed, &days);

		/* Without memory it is made again at the next look. */
		if (snapshot != NULL) {
			feed->changed = 0;
			feed->given = feed->slot_count;
			feed_publish(feed, snapshot);
			word = 0;
		}
		if (word)
			feed->ready(feed->context);
	}

	return NULL;
}

/* Waits, the lock held, for a request or the time of the next look. */
static void
feed_wait(
	struct cf_feed *feed)
{
	struct timespec until;
	uint64_t due;
	uint64_t now;

	for (;;) {
		if (feed->stop || feed->look || feed->notified || feed->came || feed->days_new || feed->wish != NULL)
			return;
		if (feed->choice_asked)
			return;
		due = feed->looked_ms + CF_BEHIND_MS;
		if (feed->front)
			due = feed->looked_ms + CF_LOOK_MS;
		if (feed->front && feed->front_sent_ms + CF_FRONT_MS < due)
			due = feed->front_sent_ms + CF_FRONT_MS;
		if (feed->request != 0U && feed->request_ms + CF_SETTLE_MS < due)
			due = feed->request_ms + CF_SETTLE_MS;
		now = feed_now();
		if (now >= due)
			return;
		until.tv_sec = (time_t)(due / 1000U);
		until.tv_nsec = (long)((due % 1000U) * 1000000U);
		(void)pthread_cond_timedwait(&feed->wake, &feed->lock, &until);
	}
}

/* The daemon has something (on the watch's thread): the feed's thread looks at it. */
static void
feed_notify(
	void *context)
{
	struct cf_feed *feed;

	feed = context;
	(void)pthread_mutex_lock(&feed->lock);
	feed->notified = 1;
	(void)pthread_cond_signal(&feed->wake);
	(void)pthread_mutex_unlock(&feed->lock);
}

/* Follows the account directories: a new one gets a slot, one that is gone is closed. */
static void
feed_cards(
	struct cf_feed *feed)
{
	struct ol_card *cards;
	struct feed_slot *slot;
	size_t count;
	size_t at;
	size_t old;
	int different;
	int error;

	/* The accounts stay as they were when the directory cannot be listed. */
	error = ol_cards_read(feed->directory, &cards, &count);
	if (error != 0)
		return;
	if (count > FEED_SLOTS)
		count = FEED_SLOTS;

	/* The new list of slots: the ones known move over, the others start afresh. */
	for (at = 0; at < count; at++) {
		slot = &feed->spare[at];
		memset(slot, 0, sizeof(*slot));
		for (old = 0; old < feed->slot_count; old++) {
			different = strcmp(feed->slots[old].card.id, cards[at].id);
			if (different == 0)
				break;
		}
		if (old == feed->slot_count) {
			slot->told = 1;
			feed->changed = 1;
		} else {
			*slot = feed->slots[old];
			memset(&feed->slots[old], 0, sizeof(feed->slots[old]));
			different = strcmp(slot->card.address, cards[at].address);
			if (different != 0 || slot->card.service != cards[at].service)
				feed->changed = 1;
		}
		slot->card = cards[at];
	}
	free(cards);

	/* Those left over are gone. */
	for (old = 0; old < feed->slot_count; old++) {
		if (feed->slots[old].card.id[0] == '\0')
			continue;
		feed_slot_close(&feed->slots[old]);
		feed->changed = 1;
	}
	memcpy(feed->slots, feed->spare, count * sizeof(feed->slots[0]));
	feed->slot_count = count;
}

/* Marks the accounts whose stores the daemon said changed, and takes its answer to what was asked of it. */
static void
feed_told(
	struct cf_feed *feed)
{
	struct mj_value *answer;
	char account[33];
	char *json;
	uint32_t request;
	int64_t number;
	size_t at;
	int different;
	int taken;
	int error;

	if (feed->watch == NULL)
		return;
	for (;;) {
		taken = ol_watch_store_changed(feed->watch, 0U, account);
		if (!taken)
			break;
		for (at = 0; at < feed->slot_count; at++) {
			different = strcmp(feed->slots[at].card.id, account);
			if (different == 0)
				feed->slots[at].told = 1;
		}
	}
	for (;;) {
		taken = ol_watch_answer(feed->watch, NULL, &request, &json);
		if (!taken)
			break;

		/* Only the answer to the request waited on says anything; others (a sync asked) are let go. */
		if (feed->request != 0U && request == feed->request) {
			feed->request_answered = 1;
			feed->request_error = EIO;
			answer = NULL;
			error = ol_json_parse(json, strlen(json), &answer);
			if (error == 0)
				error = ol_json_integer(answer, "error", &number);
			if (error == 0 && number >= 0 && number <= INT_MAX)
				feed->request_error = (int)number;
			mj_free(answer);
		}
		free(json);
	}
}

/* Tells the daemon the window is in front, when it came there and then now and again. */
static void
feed_front(
	struct cf_feed *feed,
	int came,
	uint64_t now)
{
	if (!came && now - feed->front_sent_ms < CF_FRONT_MS)
		return;
	feed->front_sent_ms = now;
	if (feed->watch != NULL)
		(void)ol_watch_send(feed->watch, 0U, OL_OP_FRONT, "{}", NULL);
}

/* Reads an account's table; a failure keeps the view read before. */
static void
feed_read(
	struct cf_feed *feed,
	struct feed_slot *slot,
	uint64_t now)
{
	struct feed_view *held;
	struct ca_view *view;
	char path[PATH_MAX];
	int written;
	int error;

	/* The reader, opened when there is none; an account without a table is tried again at each look. */
	if (slot->reader == NULL) {
		if (!slot->told && now < slot->retry_ms)
			return;
		written = snprintf(path, sizeof(path), "%s/%s", feed->directory, slot->card.id);
		if (written < 0 || (size_t)written >= sizeof(path))
			return;
		error = ca_reader_open(path, &slot->card, &slot->reader);
		if (error == ENOENT)
			return;
		if (error != 0) {
			slot->retry_ms = now + CF_RETRY_MS;
			return;
		}
	}

	/* The view, when something changed since the last one. */
	error = ca_reader_read(slot->reader, &view);
	if (error != 0) {
		ca_reader_close(slot->reader);
		slot->reader = NULL;
		slot->retry_ms = now + CF_RETRY_MS;
		return;
	}
	slot->retry_ms = 0;
	if (view == NULL)
		return;

	/* The new view takes the place of the old; without memory the reader is opened again, to read it again. */
	held = calloc(1U, sizeof(*held));
	if (held == NULL) {
		ca_view_free(view);
		ca_reader_close(slot->reader);
		slot->reader = NULL;
		return;
	}
	held->holders = 1U;
	held->view = view;
	feed_view_release(slot->view);
	slot->view = held;
	feed->changed = 1;
}

/* Lets go of an account's reader and view. */
static void
feed_slot_close(
	struct feed_slot *slot)
{
	ca_reader_close(slot->reader);
	feed_view_release(slot->view);
	slot->reader = NULL;
	slot->view = NULL;
}

/* Holds a view once more. */
static void
feed_view_hold(
	struct feed_view *held)
{
	(void)pthread_mutex_lock(&feed_holders_lock);
	held->holders++;
	(void)pthread_mutex_unlock(&feed_holders_lock);
}

/* Lets go of a view, freed with the last hold. */
static void
feed_view_release(
	struct feed_view *held)
{
	unsigned holders;

	if (held == NULL)
		return;
	(void)pthread_mutex_lock(&feed_holders_lock);
	held->holders--;
	holders = held->holders;
	(void)pthread_mutex_unlock(&feed_holders_lock);
	if (holders != 0U)
		return;
	ca_view_free(held->view);
	free(held);
}

/* Makes a snapshot of every account, with the part the model shows; NULL without memory. */
static struct cf_snapshot *
feed_snapshot(
	const struct cf_feed *feed,
	const struct cal_days *days)
{
	struct cf_snapshot *snapshot;
	struct cf_account *account;
	struct feed_kept *kept;
	struct cal_joined *joined;
	const struct feed_slot *slot;
	const struct ca_calendar *source;
	const struct ca_event *event;
	const struct ca_view *view;
	size_t calendars;
	size_t events;
	size_t refused;
	size_t at;
	size_t calendar;
	size_t item;

	/* Counts what there is. */
	calendars = 0;
	events = 0;
	refused = 0;
	for (at = 0; at < feed->slot_count; at++) {
		if (feed->slots[at].view == NULL)
			continue;
		view = feed->slots[at].view->view;
		calendars += view->count;
		refused += view->refused_count;
		for (calendar = 0; calendar < view->count; calendar++)
			events += view->calendars[calendar].count;
	}

	/* The snapshot's lists, one spare entry each so that none is of no size. */
	snapshot = calloc(1U, sizeof(*snapshot));
	if (snapshot == NULL)
		return NULL;
	kept = calloc(1U, sizeof(*kept));
	snapshot->kept = kept;
	snapshot->accounts = calloc(feed->slot_count + 1U, sizeof(*snapshot->accounts));
	snapshot->calendars = calloc(calendars + 1U, sizeof(*snapshot->calendars));
	snapshot->sources = calloc(calendars + 1U, sizeof(*snapshot->sources));
	snapshot->events = calloc(events + 1U, sizeof(*snapshot->events));
	snapshot->refused = calloc(refused + 1U, sizeof(*snapshot->refused));
	snapshot->refused_accounts = calloc(refused + 1U, sizeof(*snapshot->refused_accounts));
	joined = calloc(events + 1U, sizeof(*joined));
	if (kept != NULL)
		kept->views = calloc(feed->slot_count + 1U, sizeof(*kept->views));
	if (kept == NULL || kept->views == NULL || snapshot->accounts == NULL || snapshot->calendars == NULL ||
	    snapshot->sources == NULL || snapshot->events == NULL || joined == NULL ||
	    snapshot->refused == NULL || snapshot->refused_accounts == NULL) {
		free(joined);
		cf_snapshot_free(snapshot);
		return NULL;
	}

	/* Each account's calendars and events, in the order of the ids and of the view. */
	calendar = 0;
	item = 0;
	for (at = 0; at < feed->slot_count; at++) {
		slot = &feed->slots[at];
		account = &snapshot->accounts[at];
		(void)snprintf(account->id, sizeof(account->id), "%s", slot->card.id);
		account->service = slot->card.service;
		(void)snprintf(account->address, sizeof(account->address), "%s", slot->card.address);
		account->first = calendar;
		if (slot->view == NULL)
			continue;
		feed_view_hold(slot->view);
		kept->views[kept->count] = slot->view;
		kept->count++;
		view = slot->view->view;
		account->refused = (unsigned)view->refused_count;
		for (refused = 0U; refused < view->refused_count; refused++) {
			snapshot->refused[snapshot->refused_count] = &view->refused[refused];
			snapshot->refused_accounts[snapshot->refused_count] = at;
			snapshot->refused_count++;
		}
		for (source = view->calendars; source < view->calendars + view->count; source++) {
			feed_calendar(&snapshot->calendars[calendar], &slot->card, source);
			snapshot->sources[calendar] = source;
			for (event = source->events; event < source->events + source->count; event++) {
				snapshot->events[item] = event;
				joined[item].group = event->group;
				joined[item].calendar = (unsigned)calendar;
				if ((event->marks & CE_WAITING) != 0U)
					joined[item].marks |= CAL_TURN_WAITING;
				if ((event->marks & CE_REFUSED) != 0U)
					joined[item].marks |= CAL_TURN_REFUSED;
				item++;
			}
			calendar++;
			account->count++;
		}
	}
	snapshot->account_count = feed->slot_count;
	snapshot->calendar_count = calendar;
	snapshot->event_count = item;

	/* The part, which copies what it shows. */
	snapshot->part = cal_part_make(days, snapshot->calendars, calendar, joined, item);
	free(joined);
	if (snapshot->part == NULL) {
		cf_snapshot_free(snapshot);
		return NULL;
	}

	/* Succeeded: the snapshot is the caller's. */
	return snapshot;
}

/* Fills a calendar as the view shows it. */
static void
feed_calendar(
	struct cal_calendar *calendar,
	const struct ol_card *card,
	const struct ca_calendar *source)
{
	const char *name;
	char digits[9];
	unsigned long number;

	(void)snprintf(calendar->key, sizeof(calendar->key), "%s/%s", card->id, source->info.stream);
	name = source->info.name;
	if (name == NULL)
		name = "";
	feed_copy(calendar->name, sizeof(calendar->name), name);
	feed_copy(calendar->heading, sizeof(calendar->heading), card->address);
	calendar->shown = source->info.selected;
	calendar->can_write = source->info.can_write;

	/* Microsoft keeps reminders only before the start. */
	calendar->alarm_before = card->service == KL_ONLINE_SERVICE_MICROSOFT_WORK || card->service == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;

	/* The service's color, or one the stream chooses so that it stays. */
	if (source->info.has_color) {
		calendar->color = KL_RGB(source->info.color);
		return;
	}
	(void)snprintf(digits, sizeof(digits), "%.8s", source->info.stream);
	number = strtoul(digits, NULL, 16);
	calendar->color = KL_RGB(feed_colors[number % FEED_COLORS]);
}

/* Puts a snapshot in place of one not taken, and tells the window when there was none. */
static void
feed_publish(
	struct cf_feed *feed,
	struct cf_snapshot *snapshot)
{
	struct cf_snapshot *old;

	(void)pthread_mutex_lock(&feed->lock);
	old = feed->snapshot;
	feed->snapshot = snapshot;
	(void)pthread_mutex_unlock(&feed->lock);

	if (old != NULL) {
		cf_snapshot_free(old);
		return;
	}
	feed->ready(feed->context);
}

/* Carries out a wish, reads the account again, and answers with a snapshot that holds what was put. */
static void
feed_wish(
	struct cf_feed *feed,
	struct cal_wish *wish,
	const struct cal_days *days,
	uint64_t now)
{
	struct cf_snapshot *snapshot;
	int error;
	int half;

	half = 0;
	error = feed_carry_out(feed, wish, now, &half);
	cal_wish_free(wish);

	/* The snapshot, with the changes just put or with what was found changed. */
	snapshot = NULL;
	if (feed->changed && days != NULL)
		snapshot = feed_snapshot(feed, days);
	if (snapshot != NULL) {
		feed->changed = 0;
		feed->given = feed->slot_count;
	}
	feed_answer(feed, snapshot, error, half);
}

/* Reads the wish's account, makes its changes against the events as they are now, and puts them. */
static int
feed_carry_out(
	struct cf_feed *feed,
	const struct cal_wish *wish,
	uint64_t now,
	int *half)
{
	struct ce_changes changes;
	struct feed_slot *slot;
	char path[PATH_MAX];
	size_t count;
	int written;
	int error;

	/* The account, unless it was removed, with its newest view. */
	feed_cards(feed);
	slot = feed_slot_of(feed, wish->calendar);
	if (slot == NULL)
		return ENOENT;
	slot->told = 1;
	feed_read(feed, slot, now);
	slot->told = 0;

	/* The changes, put in order. */
	memset(&changes, 0, sizeof(changes));
	error = feed_changes(slot, wish, &changes);
	count = changes.count;
	if (error == 0 && count != 0U) {
		written = snprintf(path, sizeof(path), "%s/%s", feed->directory, slot->card.id);
		if (written < 0 || (size_t)written >= sizeof(path))
			error = ENAMETOOLONG;
		else
			error = feed_put(path, &changes, half);
	}
	ce_changes_clear(&changes);
	if (error != 0 || count == 0U)
		return error;

	/* The daemon is told to take them, and the account shown with them. */
	if (feed->watch != NULL)
		(void)ol_watch_send(feed->watch, 0U, OL_OP_TAKE, "{}", NULL);
	slot->told = 1;
	feed_read(feed, slot, now);
	slot->told = 0;

	/* Succeeded: the changes wait to be sent. */
	return 0;
}

/*
 * Starts what the user chose for a refused change: the new change put where
 * one is made, then the daemon asked.  An error ends it at once; half says the
 * new change waits but the old one was not discarded.
 */
static int
feed_choose(
	struct cf_feed *feed,
	const struct feed_choice *choice,
	uint64_t now,
	int *half)
{
	const struct ca_refused *refused;
	struct feed_slot *slot;
	int running;
	int placed;
	int error;

	/* The account, unless it was removed, with its newest view. */
	feed_cards(feed);
	slot = feed_slot_id(feed, choice->account);
	if (slot == NULL)
		return ENOENT;
	slot->told = 1;
	feed_read(feed, slot, now);
	slot->told = 0;

	refused = feed_refused(slot, choice->seq);
	if (refused == NULL)
		return ENOENT;

	/* Nothing is put while the daemon could not discard the old one. */
	running = feed_running(feed);
	if (!running)
		return ENOTCONN;

	/* The new change is put first, so that stopping between the two loses nothing. */
	placed = 0;
	if (choice->how == CF_SETTLE_MINE || choice->how == CF_SETTLE_REMAKE) {
		error = feed_replace(feed, slot, refused, choice, half);
		if (error != 0)
			return error;
		placed = 1;
	}

	error = feed_ask(feed, choice);
	if (error != 0) {
		*half = placed;
		return error;
	}
	feed->request_ms = now;
	feed->request_placed = placed;

	/* Succeeded: the daemon is waited for. */
	return 0;
}

/* Puts the change that takes a refused one's place. */
static int
feed_replace(
	struct cf_feed *feed,
	struct feed_slot *slot,
	const struct ca_refused *refused,
	const struct feed_choice *choice,
	int *half)
{
	const struct ol_change *change;
	const struct ca_view *view;
	struct ce_changes changes;
	const char *rule;
	char path[PATH_MAX];
	int written;
	int different;
	int error;

	memset(&changes, 0, sizeof(changes));
	view = slot->view->view;
	if (choice->how == CF_SETTLE_MINE) {
		/*
		 * Only a conflict: a change refused for another reason may have the
		 * new one joined into it, and both would then be discarded.
		 */
		different = strcmp(refused->error, "conflict");
		if (different != 0)
			return EINVAL;
		change = ca_reader_change(slot->reader, choice->seq);
		if (change == NULL || refused->gone || refused->theirs == NULL)
			return ENOENT;
		error = ce_change_again(change, refused->theirs, refused->etag, choice->tell, &changes);
	} else {
		/* Made anew, without its people, in the calendar it was in. */
		if (!refused->gone || refused->mine == NULL || refused->calendar >= view->count)
			return ENOENT;
		rule = NULL;
		if (refused->mine->rule_count != 0U)
			rule = refused->mine->rule_text[0];
		error = ce_change_create(view->calendars[refused->calendar].info.stream, refused->mine->master, rule, NULL, &changes);
	}

	if (error == 0) {
		written = snprintf(path, sizeof(path), "%s/%s", feed->directory, slot->card.id);
		if (written < 0 || (size_t)written >= sizeof(path))
			error = ENAMETOOLONG;
		else
			error = feed_put(path, &changes, half);
	}
	ce_changes_clear(&changes);
	if (error != 0)
		return error;

	/* Succeeded: the new change waits. */
	return 0;
}

/* Sends the daemon the choice: the change discarded or sent again. */
static int
feed_ask(
	struct cf_feed *feed,
	const struct feed_choice *choice)
{
	struct mj_value *object;
	char *json;
	size_t length;
	uint32_t request;
	unsigned op;
	int error;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = ol_json_set_text(object, "account", choice->account);
	if (error == 0)
		error = ol_json_set_integer(object, "seq", (int64_t)choice->seq);
	if (error == 0 && choice->how == CF_SETTLE_TWICE)
		error = ol_json_set_integer(object, "twice", 1);
	json = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(object, &json, &length);
	mj_free(object);
	if (error != 0)
		return error;

	op = OL_OP_DISCARD;
	if (choice->how == CF_SETTLE_AGAIN || choice->how == CF_SETTLE_TWICE)
		op = OL_OP_RETRY;
	request = 0U;
	error = ol_watch_send(feed->watch, 0U, op, json, &request);
	free(json);
	if (error != 0)
		return error;
	feed->request = request;
	feed->request_answered = 0;

	/* Succeeded: the answer comes by the number. */
	return 0;
}

/* Reads the account again and answers the choice with a snapshot of what there is now. */
static void
feed_settled(
	struct cf_feed *feed,
	const struct cal_days *days,
	uint64_t now,
	int error,
	int half)
{
	struct cf_snapshot *snapshot;
	struct cf_snapshot *old;
	struct feed_slot *slot;
	uint32_t taken;

	feed->request = 0U;

	/* The daemon takes what was put, and the account is shown as it is after the choice. */
	if (feed->watch != NULL)
		(void)ol_watch_send(feed->watch, 0U, OL_OP_TAKE, "{}", &taken);
	slot = feed_slot_id(feed, feed->choice.account);
	if (slot != NULL) {
		slot->told = 1;
		feed_read(feed, slot, now);
		slot->told = 0;
	}

	snapshot = NULL;
	if (feed->changed && days != NULL)
		snapshot = feed_snapshot(feed, days);
	if (snapshot != NULL) {
		feed->changed = 0;
		feed->given = feed->slot_count;
	}

	/* The snapshot and the answer under one lock, so that neither is seen without the other. */
	old = NULL;
	(void)pthread_mutex_lock(&feed->lock);
	if (snapshot != NULL) {
		old = feed->snapshot;
		feed->snapshot = snapshot;
	}
	feed->choice_busy = 0;
	feed->choice_done = 1;
	feed->choice_error = error;
	feed->choice_half = half;
	(void)pthread_mutex_unlock(&feed->lock);

	cf_snapshot_free(old);
	feed->ready(feed->context);
}

/* The slot of an account's id, or NULL. */
static struct feed_slot *
feed_slot_id(
	struct cf_feed *feed,
	const char *account)
{
	size_t at;
	int different;

	for (at = 0U; at < feed->slot_count; at++) {
		different = strcmp(feed->slots[at].card.id, account);
		if (different == 0)
			return &feed->slots[at];
	}

	return NULL;
}

/* The refused change of an account's view with a number, or NULL. */
static const struct ca_refused *
feed_refused(
	const struct feed_slot *slot,
	uint64_t seq)
{
	const struct ca_view *view;
	size_t at;

	if (slot->view == NULL)
		return NULL;
	view = slot->view->view;
	for (at = 0U; at < view->refused_count; at++) {
		if (view->refused[at].seq == seq)
			return &view->refused[at];
	}

	return NULL;
}

/* Tells whether the daemon answers on its socket. */
static int
feed_running(
	struct cf_feed *feed)
{
	struct ol_status status;
	int changed;

	if (feed->watch == NULL)
		return 0;
	memset(&status, 0, sizeof(status));
	changed = ol_watch_get(feed->watch, 0U, &status);
	if (changed) {
		(void)pthread_mutex_lock(&feed->lock);
		feed->status_unseen = 1;
		(void)pthread_mutex_unlock(&feed->lock);
	}

	return status.running != 0;
}

/* The slot of a calendar "<account>/<stream>", or NULL. */
static struct feed_slot *
feed_slot_of(
	struct cf_feed *feed,
	const char *calendar)
{
	const char *slash;
	size_t length;
	size_t id_length;
	size_t at;
	int different;

	slash = strchr(calendar, '/');
	if (slash == NULL)
		return NULL;
	length = (size_t)(slash - calendar);
	for (at = 0; at < feed->slot_count; at++) {
		id_length = strlen(feed->slots[at].card.id);
		if (id_length != length)
			continue;
		different = memcmp(feed->slots[at].card.id, calendar, length);
		if (different == 0)
			return &feed->slots[at];
	}

	return NULL;
}

/* Makes the changes of a wish: a new event, or an answer, edit or removal of the event as it is now. */
static int
feed_changes(
	const struct feed_slot *slot,
	const struct cal_wish *wish,
	struct ce_changes *changes)
{
	const struct ca_event *event;
	const char *rule;
	const char *name;
	struct ce_target target;
	struct ce_edit edit;
	const char *stream;
	int fits;
	int error;

	/* A new event into the calendar's stream. */
	if (wish->kind == CAL_WISH_CREATE) {
		stream = strchr(wish->calendar, '/');
		rule = NULL;
		if (wish->rule[0] != '\0')
			rule = wish->rule;
		error = ce_change_create(stream + 1, wish->event, rule, NULL, changes);
		return error;
	}

	/* The event, unless it is gone. */
	error = feed_find(slot, wish->key, &event);
	if (error != 0)
		return error;

	/* The changes are of the event as it is now: its etag and the last change that waits. */
	memset(&target, 0, sizeof(target));
	target.group = event->group;
	target.key = event->key;
	target.etag = event->etag;
	if (event->last[0] != '\0')
		target.last = event->last;
	name = NULL;
	if (wish->name[0] != '\0')
		name = wish->name;
	/*
	 * An answer is made whatever else changed, while the event can still be
	 * answered.  The organizer is told: that is what an answer is for.
	 */
	if (wish->kind == CAL_WISH_ANSWER) {
		error = ce_change_answer(&target, name, wish->answer, 1, changes);
		if (error == EACCES || error == ENOENT)
			error = ESTALE;
		return error;
	}

	/* An edit or removal, unless what it changes was changed since. */
	fits = feed_fits(wish, event->group, event->etag);
	if (fits != 0)
		return fits;
	if (wish->kind == CAL_WISH_REMOVE) {
		error = ce_change_remove(&target, wish->reach, name, wish->tell, changes);
		return error;
	}
	edit.event = wish->event;
	edit.fields = wish->fields;
	edit.rule = wish->rule;
	error = ce_change_edit(&target, wish->reach, name, &edit, wish->tell, changes);

	return error;
}

/* Finds the event of a key in the account's view, following a new one to the key the service gave it; ESTALE: gone. */
static int
feed_find(
	const struct feed_slot *slot,
	const char *key,
	const struct ca_event **found)
{
	const struct ca_event *event;
	char now[FEED_KEY_ROOM];
	int error;

	*found = NULL;
	if (slot->view == NULL || key == NULL)
		return ESTALE;

	/* The key as it is now; without a reader the view still has the old one. */
	event = NULL;
	if (slot->reader != NULL) {
		error = ca_reader_key(slot->reader, key, now, sizeof(now));
		if (error != 0)
			return error;
		event = feed_event(slot->view->view, now);
	}
	if (event == NULL)
		event = feed_event(slot->view->view, key);
	if (event == NULL)
		return ESTALE;
	*found = event;

	/* Succeeded: the event is the view's. */
	return 0;
}

/* The event of a key in a view, or NULL. */
static const struct ca_event *
feed_event(
	const struct ca_view *view,
	const char *key)
{
	const struct ca_calendar *calendar;
	const struct ca_event *event;
	int different;

	for (calendar = view->calendars; calendar < view->calendars + view->count; calendar++) {
		for (event = calendar->events; event < calendar->events + calendar->count; event++) {
			different = strcmp(event->key, key);
			if (different == 0)
				return event;
		}
	}

	return NULL;
}

/*
 * Whether the event as it is now still fits what the wish was made on: ESTALE
 * when a field the wish changes (a removal: the title, the times or the rules)
 * was changed since, or someone was added or would now be told.
 */
static int
feed_fits(
	const struct cal_wish *wish,
	const struct ce_group *group,
	const char *etag)
{
	static const char *const names[] = { "title", "place", "notes", "when", "alarms" };
	static const unsigned bits[] = { CE_F_TITLE, CE_F_PLACE, CE_F_NOTES, CE_F_WHEN, CE_F_ALARMS };
	struct ce_group *was_holder;
	struct ce_group *now_holder;
	const struct ce_event *was;
	const struct ce_event *now;
	const struct ce_group *opened;
	unsigned fields;
	unsigned tells_was;
	unsigned tells_now;
	size_t people_was;
	size_t people_now;
	size_t at;
	int series;
	int cut_was;
	int cut_now;
	int changed;
	int error;

	opened = wish->group;
	if (opened == NULL || opened->master == NULL || group == NULL || group->master == NULL)
		return ESTALE;

	/* Nobody new, and nothing more told to others. */
	people_was = ce_group_people(opened);
	people_now = ce_group_people(group);
	tells_was = ce_group_tells(opened);
	tells_now = ce_group_tells(group);
	if (people_now > people_was || (tells_now & ~tells_was) != 0U)
		return ESTALE;

	/* The turn as it was opened and as it is now. */
	was_holder = NULL;
	now_holder = NULL;
	error = feed_turn(opened, wish->name, &was_holder, &was);
	if (error == 0)
		error = feed_turn(group, wish->name, &now_holder, &now);

	/* A removal takes away what was seen: its title and times, and the series's. */
	fields = wish->fields;
	if (wish->kind == CAL_WISH_REMOVE)
		fields = CE_F_TITLE | CE_F_WHEN | CE_F_RULE;
	for (at = 0; at < sizeof(names) / sizeof(names[0]) && error == 0; at++) {
		if ((fields & bits[at]) != 0U)
			error = feed_field_same(names[at], opened, was, group, now);
	}

	/*
	 * A series may hold rules past the ones kept, which the compare does not
	 * see: when its rules matter, it must be as it was opened.
	 */
	cut_was = feed_rules_may_be_cut(opened);
	cut_now = feed_rules_may_be_cut(group);
	changed = 0;
	if (wish->etag != NULL && etag != NULL)
		changed = strcmp(wish->etag, etag) != 0;
	if (error == 0 && (fields & (CE_F_WHEN | CE_F_RULE)) != 0U && (cut_was || cut_now) && changed)
		error = ESTALE;

	/* The times and the rules go together: the rules, and of a series its start too. */
	series = opened->rule_count != 0U || opened->date_count != 0U || opened->spread != 0;
	if (error == 0 && (fields & (CE_F_WHEN | CE_F_RULE)) != 0U) {
		error = feed_field_same("rules", opened, opened->master, group, group->master);
		if (error == 0 && series)
			error = feed_field_same("when", opened, opened->master, group, group->master);
	}
	ce_group_free(was_holder);
	ce_group_free(now_holder);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return ESTALE;

	/* Succeeded: the wish can be carried out. */
	return 0;
}

/* Tells whether a series holds as many rules as are kept and was read in part, so it may have more. */
static int
feed_rules_may_be_cut(
	const struct ce_group *group)
{
	return group->rule_count == FEED_RULE_MAX && (group->partly & CE_PARTLY_STRANGE) != 0U;
}

/*
 * The turn of a name as a series shows it: its changed turn, or its master
 * standing at the turn (held by *holder, made for it); the master when the
 * event happens once or no name is given.
 */
static int
feed_turn(
	const struct ce_group *group,
	const char *name,
	struct ce_group **holder,
	const struct ce_event **turn)
{
	struct ce_group *made;
	struct ce_edit probe;
	size_t at;
	int series;
	int different;
	int error;

	*holder = NULL;
	*turn = group->master;
	series = group->rule_count != 0U || group->date_count != 0U || group->spread != 0;
	if (!series || name[0] == '\0')
		return 0;
	for (at = 0; at < group->change_count; at++) {
		different = strcmp(group->changes[at]->original, name);
		if (different == 0) {
			*turn = group->changes[at];
			return 0;
		}
	}
	for (at = 0; at < group->turn_count; at++) {
		different = strcmp(group->turns[at]->original, name);
		if (different == 0) {
			*turn = group->turns[at];
			return 0;
		}
	}

	/* An edit of no field makes the turn as the series shows it. */
	probe.event = group->master;
	probe.fields = 0U;
	probe.rule = NULL;
	made = NULL;
	error = ce_group_change(group, CE_REACH_ONE, name, &probe, NULL, holder, &made);
	if (error != 0)
		return error;
	ce_group_free(made);
	for (at = 0; *holder != NULL && at < (*holder)->change_count; at++) {
		different = strcmp((*holder)->changes[at]->original, name);
		if (different == 0) {
			*turn = (*holder)->changes[at];
			return 0;
		}
	}

	/* The series no longer has the turn. */
	return ENOENT;
}

/* 0 when a field means the same in two events, ESTALE when not, ENOMEM or EINVAL. */
static int
feed_field_same(
	const char *field,
	const struct ce_group *a,
	const struct ce_event *a_event,
	const struct ce_group *b,
	const struct ce_event *b_event)
{
	struct mj_value *a_value;
	struct mj_value *b_value;
	int same;
	int error;

	a_value = NULL;
	b_value = NULL;
	same = 0;
	error = feed_value(a, a_event, field, &a_value);
	if (error == 0)
		error = feed_value(b, b_event, field, &b_value);
	if (error == 0)
		error = ce_field_same(field, a_value, &a_event->start.clock, b_value, &b_event->start.clock, &same);
	mj_free(a_value);
	mj_free(b_value);
	if (error != 0)
		return error;
	if (!same)
		return ESTALE;

	/* Succeeded: nobody changed it. */
	return 0;
}

/* The value of a field as a change carries it, the rules as their iCalendar lines. */
static int
feed_value(
	const struct ce_group *group,
	const struct ce_event *event,
	const char *field,
	struct mj_value **value)
{
	const char *lines[FEED_RULE_MAX];
	char *owned[FEED_RULE_MAX];
	size_t length;
	size_t count;
	size_t at;
	int error;

	error = 0;
	count = 0;
	memset(lines, 0, sizeof(lines));
	for (at = 0; at < group->rule_count && at < FEED_RULE_MAX; at++) {
		length = strlen(group->rule_text[at]) + sizeof("RRULE:");
		owned[at] = malloc(length);
		if (owned[at] == NULL) {
			error = ENOMEM;
			break;
		}
		(void)snprintf(owned[at], length, "RRULE:%s", group->rule_text[at]);
		lines[at] = owned[at];
		count = at + 1U;
	}
	if (error == 0)
		error = ce_field_value(event, lines, count, field, value);
	for (at = 0; at < count; at++)
		free(owned[at]);

	return error;
}

/*
 * Puts the changes into incoming/ in their order.  A failure of the first is
 * returned; of the second, *half is 1: the new series is there and the old
 * one is not cut, so turns show twice and none is lost.
 */
static int
feed_put(
	const char *directory,
	const struct ce_changes *changes,
	int *half)
{
	char uuid[37];
	size_t at;
	int error;

	for (at = 0; at < changes->count; at++) {
		error = ol_incoming_put(directory, &changes->change[at], -1, uuid);
		if (error != 0 && at == 0U)
			return error;
		if (error != 0) {
			*half = 1;
			return 0;
		}
	}

	/* Succeeded: all wait to be sent. */
	return 0;
}

/* Gives the answer of a wish, with the snapshot made after it, and tells the window. */
static void
feed_answer(
	struct cf_feed *feed,
	struct cf_snapshot *snapshot,
	int error,
	int half)
{
	struct cf_snapshot *old;

	old = NULL;
	(void)pthread_mutex_lock(&feed->lock);
	if (snapshot != NULL) {
		old = feed->snapshot;
		feed->snapshot = snapshot;
	}
	feed->busy = 0;
	feed->done = 1;
	feed->done_error = error;
	feed->done_half = half;
	(void)pthread_mutex_unlock(&feed->lock);

	cf_snapshot_free(old);
	feed->ready(feed->context);
}

/* Copies a text, cut before the character that does not fit. */
static void
feed_copy(
	char *out,
	size_t room,
	const char *text)
{
	size_t length;

	length = strlen(text);
	if (length >= room) {
		length = room - 1U;
		while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(out, text, length);
	out[length] = '\0';
}

/* Tells whether two sets of days are the same. */
static int
feed_days_same(
	const struct cal_days *a,
	const struct cal_days *b)
{
	if (a->from.year != b->from.year || a->from.month != b->from.month || a->from.day != b->from.day)
		return 0;
	if (a->to.year != b->to.year || a->to.month != b->to.month || a->to.day != b->to.day)
		return 0;

	return a->today.year == b->today.year && a->today.month == b->today.month && a->today.day == b->today.day;
}

/* The milliseconds of the clock that is never set. */
static uint64_t
feed_now(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
