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
 * so.  A table that cannot be read keeps what was read before.  Nothing is
 * written.  The lock is held only to pass requests and snapshots; reading
 * and expanding are done without it.
 */

#include "feed.h"
#include "account-read.h"
#include "model.h"

#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/pending.h"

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

/* The most accounts (as many as ol_cards_read gives), and the colors of calendars the service gives none. */
#define FEED_SLOTS		64U
#define FEED_COLORS		8U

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
static void feed_told(struct cf_feed *feed);
static void feed_read(struct cf_feed *feed, struct feed_slot *slot, uint64_t now);
static void feed_slot_close(struct feed_slot *slot);
static void feed_view_hold(struct feed_view *held);
static void feed_view_release(struct feed_view *held);
static struct cf_snapshot *feed_snapshot(const struct cf_feed *feed, const struct cal_days *days);
static void feed_calendar(struct cal_calendar *calendar, const struct ol_card *card, const struct ca_calendar *source);
static void feed_publish(struct cf_feed *feed, struct cf_snapshot *snapshot);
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
	if (feed == NULL || feed->watch == NULL)
		return 0;

	/* The watch keeps the state under its own lock. */
	return ol_watch_get(feed->watch, 0U, status);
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
		feed->look = 0;
		feed->notified = 0;
		feed->came = 0;
		feed->days_new = 0;
		(void)pthread_mutex_unlock(&feed->lock);
		if (stop)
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

		/* The window hears of the daemon's state too, with a snapshot or without. */
		word = notified;

		/* A snapshot when something changed; none while there is and was no account. */
		if (days_new)
			feed->changed = 1;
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
		if (feed->stop || feed->look || feed->notified || feed->came || feed->days_new)
			return;
		due = feed->looked_ms + CF_BEHIND_MS;
		if (feed->front)
			due = feed->looked_ms + CF_LOOK_MS;
		if (feed->front && feed->front_sent_ms + CF_FRONT_MS < due)
			due = feed->front_sent_ms + CF_FRONT_MS;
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

/* Marks the accounts whose stores the daemon said changed; its answers are not looked at. */
static void
feed_told(
	struct cf_feed *feed)
{
	char account[33];
	char *json;
	size_t at;
	int different;
	int taken;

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
		taken = ol_watch_answer(feed->watch, NULL, NULL, &json);
		if (!taken)
			break;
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
	size_t at;
	size_t calendar;
	size_t item;

	/* Counts what there is. */
	calendars = 0;
	events = 0;
	for (at = 0; at < feed->slot_count; at++) {
		if (feed->slots[at].view == NULL)
			continue;
		view = feed->slots[at].view->view;
		calendars += view->count;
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
	joined = calloc(events + 1U, sizeof(*joined));
	if (kept != NULL)
		kept->views = calloc(feed->slot_count + 1U, sizeof(*kept->views));
	if (kept == NULL || kept->views == NULL || snapshot->accounts == NULL || snapshot->calendars == NULL ||
	    snapshot->sources == NULL || snapshot->events == NULL || joined == NULL) {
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
		for (source = view->calendars; source < view->calendars + view->count; source++) {
			feed_calendar(&snapshot->calendars[calendar], &slot->card, source);
			snapshot->sources[calendar] = source;
			for (event = source->events; event < source->events + source->count; event++) {
				snapshot->events[item] = event;
				joined[item].group = event->group;
				joined[item].calendar = (unsigned)calendar;
				if ((event->marks & CE_WAITING) != 0U)
					joined[item].marks |= CAL_TURN_WAITING;
				if ((event->marks & CE_REFUSED) != 0U) {
					joined[item].marks |= CAL_TURN_REFUSED;
					account->refused++;
				}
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
