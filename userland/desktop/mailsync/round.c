/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One round of mailsync for one account: the list of folders when it is old,
 * then the folders in the order of need, the front ones first.  A round that
 * runs long stops after the page it has and asks for the next round at once;
 * the account's changes go out between rounds (change.c), and the folders
 * they touched are read again in the next one.  The new mail of the inbox and
 * the messages that could not be sent are told from here (arrive.c), and what
 * the account no longer needs is taken away once a day (tidy.c).
 *
 * An account's struct mail_account is touched by its own thread alone; only
 * the list that finds it by worker is shared.
 */

#include "userland/desktop/mailsync/round.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/mailsync/arrive.h"
#include "userland/desktop/mailsync/fetch.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/tidy.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long a list of folders serves, and when a window looks, sooner. */
#ifndef MAIL_ROUND_FOLDERS_MS
#define MAIL_ROUND_FOLDERS_MS		(30LL * 60LL * 1000LL)
#endif
#ifndef MAIL_ROUND_FRONT_FOLDERS_MS
#define MAIL_ROUND_FRONT_FOLDERS_MS	(5LL * 60LL * 1000LL)
#endif

/* A change made the folders' counts old: listed again, but no sooner than this. */
#ifndef MAIL_ROUND_TOUCHED_FOLDERS_MS
#define MAIL_ROUND_TOUCHED_FOLDERS_MS	(60LL * 1000LL)
#endif

/* How often the folders of a part, and those looked at lately, are read. */
#ifndef MAIL_ROUND_ROLES_MS
#define MAIL_ROUND_ROLES_MS		(30LL * 60LL * 1000LL)
#endif

/* How long a round runs before it gives the changes their turn. */
#ifndef MAIL_ROUND_LONG_MS
#define MAIL_ROUND_LONG_MS		(30LL * 1000LL)
#endif

/* How long a folder stays read after it was in front, and how often that is written, in seconds. */
#define ROUND_OPENED_S			(7LL * 24LL * 3600LL)
#define ROUND_OPENED_WRITE_S		3600LL

/* A window that says no folder makes every folder front: then the inbox alone counts. */
#define ROUND_FRONT_MOST		3U

/* The key of the time a folder was last in front, and the version of its record. */
#define ROUND_OPENED_PREFIX		"k/opened/"
#define ROUND_OPENED_VERSION		1

/* A folder that was read to its end, and when. */
struct round_followed {
	char stream[MB_STREAM_ROOM];
	int64_t done_ms;
};

/* What is kept of one account from mail_begin to mail_end. */
struct mail_account {
	struct mail_account *next;
	struct ol_worker *worker;
	const struct mail_remote *remote;
	void *state;			/* what the service's open made */
	struct mail_fetch *fetch;	/* its thread of bodies and searches */
	struct mail_change change;	/* the changes' (change.c) */
	int64_t folders_ms;		/* when the folders were listed; 0: list them */
	int folders_touched;		/* a change was made: the counts are old */
	int woken;			/* a round was asked for what changes touched */
	struct round_followed *followed;
	size_t followed_count;
	size_t followed_room;
};

/* What the pages of one folder are fetched with. */
struct round_fetch {
	struct mail_line *line;
	const struct mail_remote *remote;
	const struct mb_folder *folder;
	struct mail_arrivals *arrivals;	/* the new mail of the inbox; NULL for another folder */
	int64_t started_ms;		/* the round's */
	size_t *pages;			/* taken in this round */
	int timed_out;
	int held;			/* page holds what the last fetch gave */
	struct ol_page page;
};

/* The folders of one round, in the order they are read. */
struct round_order {
	size_t *entries;
	unsigned char *taken;
	size_t count;
};

static pthread_mutex_t round_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mail_account *round_accounts;

static const enum mb_role round_roles[] = {
	MB_ROLE_SENT, MB_ROLE_DRAFTS, MB_ROLE_ARCHIVE, MB_ROLE_TRASH, MB_ROLE_JUNK
};

static void round_run(struct ol_worker *worker, struct mail_account *account, struct ol_outcome *outcome, int *failure, int *wake);
static void round_line(struct mail_account *account, struct mail_line *line);
static void mail_account_touched(void *context, const char *stream);
static int round_folders_due(struct ol_worker *worker, const struct mail_account *account, int64_t now_ms);
static int round_order_make(struct ol_worker *worker, struct mail_account *account, const struct mb_folder *folders, size_t count, int64_t now_ms, struct round_order *order);
static void round_order_add(struct round_order *order, size_t at);
static void round_order_clear(struct round_order *order);
static int round_due(const struct mail_account *account, const char *stream, int64_t now_ms);
static int round_followed_set(struct mail_account *account, const char *stream, int64_t now_ms);
static int round_opened_read(struct ol_db *db, const char *stream, int64_t now, int64_t *at);
static int round_opened_put(struct ol_batch *batch, const char *stream, int64_t now);
static void round_fetch_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void round_page_release(struct round_fetch *fetch);

/*
 * Starts an account: its service's adapter is opened.  ENOTSUP for a service
 * mailsync does not serve.
 */
int
mail_begin(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct ol_service *services;
	const struct mail_remote *remote;
	struct mail_account *held;
	const char *base;
	size_t count;
	size_t at;
	int error;

	/* The service has to be one of mail's. */
	account = ol_worker_account(worker);
	remote = mail_remote_of(account->service);
	if (remote == NULL)
		return ENOTSUP;

	/* Its address is the one its session speaks to. */
	base = NULL;
	services = mail_services(&count);
	for (at = 0U; at < count; at++) {
		if (services[at].service == account->service)
			base = services[at].base;
	}

	/* The adapter and what is kept of the account. */
	held = calloc(1U, sizeof(*held));
	if (held == NULL)
		return ENOMEM;
	held->worker = worker;
	held->remote = remote;
	error = remote->open(base, &held->state);
	if (error != 0) {
		free(held);
		return error;
	}

	/* What its changes work with. */
	held->change.remote = remote;
	held->change.touched = mail_account_touched;
	held->change.context = held;

	/* Its bodies and searches have a thread of their own. */
	error = mail_fetch_open(worker, remote, held->state, &held->fetch);
	if (error != 0) {
		remote->close(held->state);
		free(held);
		return error;
	}

	(void)pthread_mutex_lock(&round_lock);

	held->next = round_accounts;
	round_accounts = held;

	(void)pthread_mutex_unlock(&round_lock);

	/* Succeeded: mail_end releases it. */
	return 0;
}

/*
 * Keeps the account's table new: one round.
 */
void
mail_round(
	struct ol_worker *worker,
	unsigned why,
	struct ol_outcome *outcome)
{
	struct mail_account *account;
	struct ol_db *db;
	size_t items;
	int failure;
	int wake;

	(void)why;

	/* A worker without an account was not begun. */
	outcome->kind = OL_DONE;
	account = mail_account_of(worker);
	if (account == NULL || ol_worker_session(worker) == NULL) {
		outcome->kind = OL_FAILED;
		errno = 0;
		return;
	}

	/* A send that could not be made is told once. */
	mail_arrive_unsent(worker, (int64_t)time(NULL));

	/* The folders, then their mail. */
	failure = 0;
	wake = 0;
	round_run(worker, account, outcome, &failure, &wake);

	/* Once a day, after a good round with nothing left, what is no longer needed goes; a failure is only logged. */
	if (outcome->kind == OL_DONE && wake == 0 && failure == 0)
		(void)mail_tidy(ol_worker_db(worker), ol_worker_queue(worker), ol_worker_directory(worker), account->fetch,
			(int64_t)time(NULL), ol_worker_cancel(worker));

	/* What the window asked and could not be served may be tried again. */
	mail_fetch_round_done(account->fetch, outcome->kind);

	/* How much mail there is now, and another round at once when this one stopped short. */
	db = ol_worker_db(worker);
	items = ol_db_count(db, "i/");
	ol_worker_progress(worker, (int64_t)items, -1);
	if (wake != 0)
		ol_worker_wake(worker, NULL);

	/* The daemon reads the table anew when it is told of EIO here. */
	errno = failure;
}

/*
 * Ends an account: what was kept of it is released.
 */
void
mail_end(
	struct ol_worker *worker)
{
	struct mail_account **link;
	struct mail_account *account;

	/* Takes it off the list; a begin that failed left none. */
	account = NULL;
	(void)pthread_mutex_lock(&round_lock);

	for (link = &round_accounts; *link != NULL; link = &(*link)->next) {
		if ((*link)->worker != worker)
			continue;
		account = *link;
		*link = account->next;
		break;
	}

	(void)pthread_mutex_unlock(&round_lock);
	if (account == NULL)
		return;

	/* No ask reaches it now; its thread ends before the adapter and the session go. */
	mail_fetch_close(account->fetch);
	account->remote->close(account->state);
	free(account->followed);
	free(account);
}

/*
 * What is kept of a worker's account; NULL before mail_begin and after
 * mail_end.
 */
struct mail_account *
mail_account_of(
	const struct ol_worker *worker)
{
	struct mail_account *account;

	(void)pthread_mutex_lock(&round_lock);

	for (account = round_accounts; account != NULL; account = account->next) {
		if (account->worker == worker)
			break;
	}

	(void)pthread_mutex_unlock(&round_lock);
	return account;
}

/*
 * The adapter of the account's service.
 */
const struct mail_remote *
mail_account_remote(
	const struct mail_account *account)
{
	/* Set at begin and kept until end. */
	return account->remote;
}

/*
 * What the service's open made for the account.
 */
void *
mail_account_state(
	const struct mail_account *account)
{
	/* Set at begin and kept until end. */
	return account->state;
}

/*
 * What the changes of the account work with, its line filled from the worker
 * as it is now: the store may have been opened again since the last time.
 */
struct mail_change *
mail_account_change(
	struct mail_account *account)
{
	round_line(account, &account->change.line);

	/* Succeeded: the account's own. */
	return &account->change;
}

/*
 * The account's thread of bodies and searches.
 */
struct mail_fetch *
mail_account_fetch(
	const struct mail_account *account)
{
	/* Set at begin and kept until end. */
	return account->fetch;
}

/*
 * Queues the body of a message for the worker's account.
 *
 * The list's lock is held across the call, so that the account's end does not
 * close what is being asked.
 */
int
mail_ask_body(
	const struct ol_worker *worker,
	const char *key)
{
	struct mail_account *account;
	int error;

	error = EAGAIN;
	(void)pthread_mutex_lock(&round_lock);

	for (account = round_accounts; account != NULL; account = account->next) {
		if (account->worker == worker && account->fetch != NULL)
			error = mail_fetch_body(account->fetch, key);
	}

	(void)pthread_mutex_unlock(&round_lock);
	return error;
}

/*
 * Queues a search for the worker's account; serial names its results.
 */
int
mail_ask_search(
	const struct ol_worker *worker,
	const char *text,
	int64_t *serial)
{
	struct mail_account *account;
	int error;

	error = EAGAIN;
	(void)pthread_mutex_lock(&round_lock);

	for (account = round_accounts; account != NULL; account = account->next) {
		if (account->worker == worker && account->fetch != NULL)
			error = mail_fetch_search(account->fetch, text, serial);
	}

	(void)pthread_mutex_unlock(&round_lock);
	return error;
}

/* Fills what this thread speaks to the service with. */
static void
round_line(
	struct mail_account *account,
	struct mail_line *line)
{
	memset(line, 0, sizeof(*line));
	line->session = ol_worker_session(account->worker);
	line->http = ol_worker_http(account->worker);
	line->cancel = ol_worker_cancel(account->worker);
	line->db = ol_worker_db(account->worker);
	line->directory = ol_worker_directory(account->worker);
	line->state = account->state;
}

/*
 * A change was made: the folder of stream is read again in the next round, or
 * with "" the list of folders.  That round follows the changes anyway; a wake
 * covers the case that it does not.
 */
static void
mail_account_touched(
	void *context,
	const char *stream)
{
	struct mail_account *account;
	int error;

	account = context;

	/* Marks what is old. */
	if (stream[0] == '\0') {
		account->folders_touched = 1;
	} else {
		error = round_followed_set(account, stream, 0);
		if (error != 0)
			return;
	}

	/* One wake until the round starts. */
	if (account->woken != 0)
		return;
	account->woken = 1;
	ol_worker_wake(account->worker, NULL);
}

/* Lists the folders when due and reads the mail of each in turn. */
static void
round_run(
	struct ol_worker *worker,
	struct mail_account *account,
	struct ol_outcome *outcome,
	int *failure,
	int *wake)
{
	struct mail_line line;
	struct round_fetch fetch;
	struct mail_arrivals arrivals;
	struct round_order order;
	struct ol_outcome result;
	struct ol_outcome first;
	struct mb_folder *folders;
	const struct mb_folder *folder;
	struct ol_queue *queue;
	size_t count;
	size_t pages;
	size_t at;
	int64_t started_ms;
	int64_t now_ms;
	int64_t now;
	int first_set;
	int cancelled;
	int again;
	int due;
	int error;

	/* What this thread speaks to the service with. */
	round_line(account, &line);
	queue = ol_worker_queue(worker);
	started_ms = ol_clock_ms();
	account->woken = 0;

	/* What came back with an account that had been removed. */
	error = mail_change_tidy(line.db, queue);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		*failure = error;
		return;
	}

	/* The list of folders, when it is old or a folder was gone. */
	due = round_folders_due(worker, account, started_ms);
	if (due != 0) {
		account->remote->folders(&line, outcome);
		if (outcome->kind != OL_DONE)
			return;
		account->folders_ms = ol_clock_ms();
		account->folders_touched = 0;
	}

	/* The folders as the table has them, in the order they are needed. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(line.db, &folders, &count);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		*failure = error;
		return;
	}
	if (count == 0U) {
		mb_folders_free(folders, count);
		return;
	}
	memset(&order, 0, sizeof(order));
	error = round_order_make(worker, account, folders, count, started_ms, &order);
	if (error != 0) {
		mb_folders_free(folders, count);
		outcome->kind = OL_FAILED;
		*failure = error;
		return;
	}

	/* Each folder in turn. */
	memset(&fetch, 0, sizeof(fetch));
	memset(&result, 0, sizeof(result));
	memset(&first, 0, sizeof(first));
	memset(&arrivals, 0, sizeof(arrivals));
	first_set = 0;
	pages = 0U;
	fetch.line = &line;
	fetch.remote = account->remote;
	fetch.started_ms = started_ms;
	fetch.pages = &pages;
	for (at = 0U; at < order.count; at++) {
		cancelled = ol_cancel_is_set(line.cancel);
		if (cancelled != 0) {
			outcome->kind = OL_CANCELLED;
			break;
		}

		/* One run of this folder's changes, page by page. */
		folder = &folders[order.entries[at]];
		fetch.folder = folder;
		fetch.arrivals = NULL;
		if (folder->role == MB_ROLE_INBOX)
			fetch.arrivals = &arrivals;
		fetch.timed_out = 0;
		again = 0;
		error = ol_sync_run(line.db, queue, folder->stream, account->remote->scope, round_fetch_page, &fetch,
			line.cancel, &again, &result);
		round_page_release(&fetch);

		/* What is new in the inbox is told once it is in the table. */
		if (fetch.arrivals != NULL && error == 0) {
			now = mail_line_now(&line);
			mail_arrive_tell(fetch.arrivals, worker, account->remote, &line, now);
		} else if (fetch.arrivals != NULL) {
			mail_arrive_drop(fetch.arrivals);
		}

		/* The table failed: the round ends. */
		if (error != 0) {
			outcome->kind = OL_FAILED;
			if (error == ENOSPC)
				outcome->kind = OL_FULL;
			*failure = error;
			break;
		}

		/* The round is long: the rest goes on in the next one, at once. */
		if (fetch.timed_out != 0 && result.kind == OL_CANCELLED) {
			*wake = 1;
			break;
		}

		/* Read to its end. */
		if (result.kind == OL_DONE) {
			now_ms = ol_clock_ms();
			error = round_followed_set(account, folder->stream, now_ms);
			if (error != 0) {
				outcome->kind = OL_FAILED;
				*failure = error;
				break;
			}
			if (again != 0)
				*wake = 1;
			continue;
		}

		/* A folder that is gone: the list is read again next time. */
		if (result.kind == OL_MISSING) {
			account->folders_ms = 0;
			continue;
		}

		/* One folder's trouble does not stop the others. */
		if (result.kind == OL_BROKEN || result.kind == OL_REFUSED) {
			if (first_set == 0) {
				first = result;
				memset(&result, 0, sizeof(result));
				first_set = 1;
			}
			continue;
		}
		if (result.kind == OL_MARK_GONE)
			continue;

		/* The service or the account: the round ends with it. */
		ol_outcome_clear(outcome);
		*outcome = result;
		memset(&result, 0, sizeof(result));
		break;
	}

	/* The first folder that could not be read is the round's outcome. */
	if (outcome->kind == OL_DONE && first_set != 0) {
		ol_outcome_clear(outcome);
		*outcome = first;
		memset(&first, 0, sizeof(first));
	}

	ol_outcome_clear(&result);
	ol_outcome_clear(&first);
	round_order_clear(&order);
	mb_folders_free(folders, count);
}

/* 1: the folders are to be listed in this round. */
static int
round_folders_due(
	struct ol_worker *worker,
	const struct mail_account *account,
	int64_t now_ms)
{
	int64_t age;
	int front;

	if (account->folders_ms == 0)
		return 1;
	age = now_ms - account->folders_ms;
	if (age >= MAIL_ROUND_FOLDERS_MS)
		return 1;
	front = ol_worker_front(worker, NULL);
	if (front != 0 && age >= MAIL_ROUND_FRONT_FOLDERS_MS)
		return 1;
	if (account->folders_touched != 0 && age >= MAIL_ROUND_TOUCHED_FOLDERS_MS)
		return 1;

	/* Succeeded: the list is new enough. */
	return 0;
}

/*
 * Makes the order of a round: the front folders, the inbox, the other parts
 * that are due, then the folders that were in front within a week and are
 * due.  Writes when a folder was last in front.
 */
static int
round_order_make(
	struct ol_worker *worker,
	struct mail_account *account,
	const struct mb_folder *folders,
	size_t count,
	int64_t now_ms,
	struct round_order *order)
{
	struct mail_line line;
	struct ol_batch *batch;
	unsigned char *front;
	size_t front_count;
	size_t at;
	size_t role;
	int64_t now;
	int64_t opened;
	int writes;
	int is_front;
	int known;
	int due;
	int error;

	/* Room for every folder. */
	order->entries = calloc(count, sizeof(*order->entries));
	order->taken = calloc(count, 1U);
	front = calloc(count, 1U);
	if (order->entries == NULL || order->taken == NULL || front == NULL) {
		free(front);
		round_order_clear(order);
		return ENOMEM;
	}

	/* The folders a window looks at; all of them means it said none, and the inbox counts. */
	front_count = 0U;
	for (at = 0U; at < count; at++) {
		is_front = ol_worker_front(worker, folders[at].stream);
		if (is_front == 0)
			continue;
		front[at] = 1U;
		front_count++;
	}
	if (front_count > ROUND_FRONT_MOST) {
		for (at = 0U; at < count; at++) {
			front[at] = 0U;
			if (folders[at].role == MB_ROLE_INBOX)
				front[at] = 1U;
		}
	}

	/* The front ones first, and when they were looked at is kept. */
	memset(&line, 0, sizeof(line));
	now = mail_line_now(&line);
	batch = NULL;
	writes = 0;
	error = ol_batch_new(&batch);
	for (at = 0U; at < count && error == 0; at++) {
		if (front[at] == 0U)
			continue;
		round_order_add(order, at);
		known = round_opened_read(ol_worker_db(worker), folders[at].stream, now, &opened);
		if (known != 0 && now - opened < ROUND_OPENED_WRITE_S)
			continue;
		error = round_opened_put(batch, folders[at].stream, now);
		writes = 1;
	}
	if (error == 0 && writes != 0)
		error = ol_db_commit(ol_worker_db(worker), batch);
	ol_batch_free(batch);
	free(front);
	if (error != 0) {
		round_order_clear(order);
		return error;
	}

	/* The inbox every time. */
	for (at = 0U; at < count; at++) {
		if (folders[at].role == MB_ROLE_INBOX)
			round_order_add(order, at);
	}

	/* The other parts, when their time has come. */
	for (role = 0U; role < sizeof(round_roles) / sizeof(round_roles[0]); role++) {
		for (at = 0U; at < count; at++) {
			if (folders[at].role != round_roles[role])
				continue;
			due = round_due(account, folders[at].stream, now_ms);
			if (due != 0)
				round_order_add(order, at);
		}
	}

	/* Those looked at within a week, when their time has come. */
	for (at = 0U; at < count; at++) {
		if (order->taken[at] != 0U)
			continue;
		known = round_opened_read(ol_worker_db(worker), folders[at].stream, now, &opened);
		if (known == 0 || now - opened > ROUND_OPENED_S)
			continue;
		due = round_due(account, folders[at].stream, now_ms);
		if (due != 0)
			round_order_add(order, at);
	}

	/* Succeeded: the order is the round's. */
	return 0;
}

/* Adds a folder once. */
static void
round_order_add(
	struct round_order *order,
	size_t at)
{
	if (order->taken[at] != 0U)
		return;
	order->taken[at] = 1U;
	order->entries[order->count] = at;
	order->count++;
}

static void
round_order_clear(
	struct round_order *order)
{
	free(order->entries);
	free(order->taken);
	memset(order, 0, sizeof(*order));
}

/* 1: the folder was not read to its end for MAIL_ROUND_ROLES_MS. */
static int
round_due(
	const struct mail_account *account,
	const char *stream,
	int64_t now_ms)
{
	size_t at;
	int compare;

	for (at = 0U; at < account->followed_count; at++) {
		compare = strcmp(account->followed[at].stream, stream);
		if (compare != 0)
			continue;
		if (now_ms - account->followed[at].done_ms >= MAIL_ROUND_ROLES_MS)
			return 1;
		return 0;
	}

	/* Succeeded: not read since the start. */
	return 1;
}

/* Keeps when a folder was read to its end. */
static int
round_followed_set(
	struct mail_account *account,
	const char *stream,
	int64_t now_ms)
{
	struct round_followed *followed;
	size_t room;
	size_t at;
	int compare;

	for (at = 0U; at < account->followed_count; at++) {
		compare = strcmp(account->followed[at].stream, stream);
		if (compare != 0)
			continue;
		account->followed[at].done_ms = now_ms;
		return 0;
	}

	if (account->followed_count == account->followed_room) {
		room = account->followed_room * 2U + 8U;
		followed = realloc(account->followed, room * sizeof(*followed));
		if (followed == NULL)
			return ENOMEM;
		account->followed = followed;
		account->followed_room = room;
	}
	(void)snprintf(account->followed[at].stream, sizeof(account->followed[at].stream), "%s", stream);
	account->followed[at].done_ms = now_ms;
	account->followed_count++;

	/* Succeeded: kept. */
	return 0;
}

/* 1 and the time, in seconds, a folder was last in front. */
static int
round_opened_read(
	struct ol_db *db,
	const char *stream,
	int64_t now,
	int64_t *at)
{
	char key[sizeof(ROUND_OPENED_PREFIX) + MB_STREAM_ROOM];
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t saved;
	int error;

	/* No record, or one that cannot be read, is one not there. */
	*at = 0;
	(void)snprintf(key, sizeof(key), "%s%s", ROUND_OPENED_PREFIX, stream);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return 0;
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error != 0)
		return 0;
	saved = 0;
	error = ol_json_integer(root, "at", &saved);
	mj_free(root);
	if (error != 0)
		return 0;

	/* Succeeded: a time from the future counts as now. */
	*at = ol_time_read(saved, now);
	return 1;
}

/* Puts the time a folder was in front into the batch. */
static int
round_opened_put(
	struct ol_batch *batch,
	const char *stream,
	int64_t now)
{
	char key[sizeof(ROUND_OPENED_PREFIX) + MB_STREAM_ROOM];
	char value[64];
	int length;
	int error;

	(void)snprintf(key, sizeof(key), "%s%s", ROUND_OPENED_PREFIX, stream);
	length = snprintf(value, sizeof(value), "{\"v\":%d,\"at\":%lld}", ROUND_OPENED_VERSION, (long long)now);
	error = ol_batch_put(batch, key, value, (size_t)length);
	return error;
}

/*
 * Gives ol_sync_run a page of the folder, keeping it until the next call or
 * the end of the run, for ol_sync_run does not release it.  A round past its
 * time stops here, once it has taken a page.
 */
static void
round_fetch_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct round_fetch *fetch;
	int64_t now_ms;
	int64_t now;

	fetch = context;
	round_page_release(fetch);

	/* A page already taken and a mark to go on from: stop here when it is long. */
	now_ms = ol_clock_ms();
	if (*fetch->pages > 0U && mark != NULL && mark[0] != '\0' && now_ms - fetch->started_ms >= MAIL_ROUND_LONG_MS) {
		fetch->timed_out = 1;
		outcome->kind = OL_CANCELLED;
		return;
	}

	fetch->remote->page(fetch->line, fetch->folder, mark, whole, page, outcome);
	if (outcome->kind != OL_DONE)
		return;

	(*fetch->pages)++;
	fetch->page = *page;
	fetch->held = 1;

	/* The new mail of the inbox is noted before the page is committed; a first or a whole reading has none. */
	if (fetch->arrivals == NULL || whole != 0 || mark == NULL || mark[0] == '\0')
		return;
	now = mail_line_now(fetch->line);
	mail_arrive_page(fetch->arrivals, fetch->line->db, fetch->folder->stream, page, now);
}

/* Releases the page kept by round_fetch_page. */
static void
round_page_release(
	struct round_fetch *fetch)
{
	size_t at;

	if (fetch->held == 0)
		return;
	for (at = 0U; at < fetch->page.count; at++) {
		free(fetch->page.items[at].id);
		free(fetch->page.items[at].value);
	}
	free(fetch->page.items);
	free(fetch->page.next);
	free(fetch->page.done);
	ol_batch_free(fetch->page.extra);
	memset(&fetch->page, 0, sizeof(fetch->page));
	fetch->held = 0;
}
