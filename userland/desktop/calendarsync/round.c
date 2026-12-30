/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rounds of one account, on that account's thread: the list of its
 * calendars when it is due, then the events of each calendar in the list's
 * order.
 *
 * The list is read at the start, an hour after the last time, five minutes
 * after it while the account is in front, and on the round after a request for
 * a calendar's events said it is missing.  A calendar the user shows is read
 * every round; a hidden one at the start and once a day.  A calendar that fails
 * for a reason of its own does not stop the others; a failure of the account
 * or of the network ends the round.
 */

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/calendarsync/graph.h"

#include "userland/desktop/calendar/choices.h"
#include "userland/desktop/libonline/tls.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How old the list may be, in milliseconds. */
#define CS_LIST_MS		(60LL * 60LL * 1000LL)
#define CS_LIST_FRONT_MS	(5LL * 60LL * 1000LL)

/* How old a hidden calendar's events may be. */
#define CS_HIDDEN_MS		(24LL * 60LL * 60LL * 1000LL)

/* When one calendar's events were last read. */
struct cs_done {
	char stream[CE_STREAM_ROOM];
	int64_t at;
};

/* What the rounds of one account keep; only its thread touches it after it is registered. */
struct cs_account {
	struct cs_account *next;
	struct ol_worker *worker;
	const struct cs_service *service;
	const char *base;
	struct cal_choices *choices;	/* NULL: none could be opened */
	int64_t listed_at;
	int listed;
	int list_wanted;
	struct cs_done *done;
	size_t done_count;
	size_t done_room;
};

static pthread_mutex_t cs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cs_account *cs_accounts;

static struct cs_account *account_find(const struct ol_worker *worker);
static const char *account_base(unsigned service);
static int account_list_due(const struct cs_account *state, int64_t now_ms, int front);
static void account_list(struct cs_account *state, struct ol_outcome *outcome);
static void account_calendars(struct cs_account *state, struct ce_calendar *calendars, size_t count, struct ol_outcome *outcome);
static int calendar_due(const struct cs_account *state, const struct ce_calendar *calendar, int64_t now_ms);
static int calendar_done(struct cs_account *state, const char *stream, int64_t now_ms);
static void calendar_run(struct cs_account *state, const struct ce_calendar *calendar, struct ol_outcome *outcome);
static void outcome_failed(struct ol_outcome *outcome, int error);

/*
 * Gives the row of a service, or NULL for one that is not served.
 */
const struct cs_service *
cs_service_of(
	unsigned service)
{
	const struct cs_service *row;

	/* Microsoft's two kinds of accounts share one service. */
	if (service == KL_ONLINE_SERVICE_MICROSOFT_WORK || service == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL) {
		row = cg_service();
		return row;
	}

	/* Succeeded: no other service has calendars here. */
	return NULL;
}

/*
 * Starts an account's thread: ENOTSUP for a service that is not served.
 */
int
cs_begin(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct cs_service *service;
	const char *base;
	struct cs_account *state;
	int error;

	/* The account's service and its address. */
	account = ol_worker_account(worker);
	service = cs_service_of(account->service);
	base = account_base(account->service);
	if (service == NULL || base == NULL)
		return ENOTSUP;

	/* What the rounds keep. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	state->worker = worker;
	state->service = service;
	state->base = base;

	/* The user's choices of what is shown; without them everything is. */
	error = cal_choices_open(NULL, &state->choices);
	if (error == ENOMEM) {
		free(state);
		return ENOMEM;
	}

	/* The table of the accounts whose threads run. */
	(void)pthread_mutex_lock(&cs_lock);
	state->next = cs_accounts;
	cs_accounts = state;
	(void)pthread_mutex_unlock(&cs_lock);

	/* Succeeded: the rounds find it by the worker. */
	return 0;
}

/*
 * Runs one round of an account.
 */
void
cs_round(
	struct ol_worker *worker,
	unsigned why,
	struct ol_outcome *outcome)
{
	struct cs_account *state;
	struct ce_calendar *calendars;
	struct ol_db *db;
	size_t count;
	int64_t now_ms;
	int front;
	int due;
	int error;

	(void)why;

	/* A thread that never began has nothing to do. */
	memset(outcome, 0, sizeof(*outcome));
	state = account_find(worker);
	if (state == NULL) {
		outcome_failed(outcome, EINVAL);
		return;
	}

	/* The list of calendars when it is due. */
	now_ms = ol_clock_ms();
	front = ol_worker_front(worker, NULL);
	due = account_list_due(state, now_ms, front);
	if (due) {
		account_list(state, outcome);
		if (outcome->kind != OL_DONE)
			return;
	}

	/* What the user shows now, then every calendar of the table. */
	(void)cal_choices_refresh(state->choices);
	db = ol_worker_db(worker);
	error = cs_calendars_read(db, &calendars, &count);
	if (error != 0) {
		outcome_failed(outcome, error);
		return;
	}
	account_calendars(state, calendars, count, outcome);
	cs_calendars_free(calendars, count);
}

/*
 * Ends an account's thread.
 */
void
cs_end(
	struct ol_worker *worker)
{
	struct cs_account **link;
	struct cs_account *state;

	/* Takes it out of the table. */
	(void)pthread_mutex_lock(&cs_lock);
	link = &cs_accounts;
	while (*link != NULL && (*link)->worker != worker)
		link = &(*link)->next;
	state = *link;
	if (state != NULL)
		*link = state->next;
	(void)pthread_mutex_unlock(&cs_lock);
	if (state == NULL)
		return;

	/* Releases what the rounds kept. */
	cal_choices_close(state->choices);
	free(state->done);
	free(state);
}

/* Gives the state of a worker's account. */
static struct cs_account *
account_find(
	const struct ol_worker *worker)
{
	struct cs_account *state;

	/* The list of running accounts is short. */
	(void)pthread_mutex_lock(&cs_lock);
	state = cs_accounts;
	while (state != NULL && state->worker != worker)
		state = state->next;
	(void)pthread_mutex_unlock(&cs_lock);

	/* Succeeded: NULL when there is none. */
	return state;
}

/* Gives the address of a service from the table of addresses. */
static const char *
account_base(
	unsigned service)
{
	const struct ol_service *table;
	size_t count;
	size_t at;

	/* The row of this service. */
	table = cs_services(&count);
	for (at = 0; at < count; at++) {
		if (table[at].service == service)
			return table[at].base;
	}

	/* Succeeded: no address is known for it. */
	return NULL;
}

/* Tells whether the list is read this round. */
static int
account_list_due(
	const struct cs_account *state,
	int64_t now_ms,
	int front)
{
	int64_t age;

	/* Never read, or a calendar was found missing. */
	if (!state->listed || state->list_wanted)
		return 1;

	/* An hour old, or five minutes while the user looks. */
	age = now_ms - state->listed_at;
	if (age >= CS_LIST_MS)
		return 1;
	if (front && age >= CS_LIST_FRONT_MS)
		return 1;

	/* Succeeded: not yet. */
	return 0;
}

/* Reads the service's list and makes the table follow it. */
static void
account_list(
	struct cs_account *state,
	struct ol_outcome *outcome)
{
	struct cs_found found;
	struct ol_db *db;
	int64_t now;
	int error;

	/* A list that fails changes nothing. */
	memset(&found, 0, sizeof(found));
	state->service->calendars(state->worker, state->base, &found, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The table follows the whole list. */
	db = ol_worker_db(state->worker);
	now = (int64_t)time(NULL);
	error = cs_calendars_put(db, &found, state->service->writes, now);
	cs_calendars_free(found.calendars, found.count);
	if (error != 0) {
		outcome_failed(outcome, error);
		return;
	}

	/* Succeeded: the next one is due in an hour. */
	state->listed = 1;
	state->list_wanted = 0;
	state->listed_at = ol_clock_ms();
}

/* Reads the events of every calendar that is due, in the list's order. */
static void
account_calendars(
	struct cs_account *state,
	struct ce_calendar *calendars,
	size_t count,
	struct ol_outcome *outcome)
{
	struct ol_outcome one;
	unsigned first_kind;
	int64_t now_ms;
	size_t at;
	int due;
	int error;

	/* The first calendar's own failure is what the round reports at its end. */
	first_kind = OL_DONE;
	for (at = 0; at < count; at++) {
		now_ms = ol_clock_ms();
		due = calendar_due(state, &calendars[at], now_ms);
		if (!due || state->service->page == NULL)
			continue;

		/* The events of one calendar. */
		memset(&one, 0, sizeof(one));
		calendar_run(state, &calendars[at], &one);
		switch (one.kind) {
		case OL_DONE:
			error = calendar_done(state, calendars[at].stream, now_ms);
			if (error != 0) {
				ol_outcome_clear(&one);
				outcome_failed(outcome, error);
				return;
			}
			break;
		case OL_MISSING:
			state->list_wanted = 1;
			break;
		case OL_BROKEN:
		case OL_REFUSED:
			if (first_kind == OL_DONE)
				first_kind = one.kind;
			break;
		case OL_MARK_GONE:
			break;
		default:
			/* The account or the network cannot go on now. */
			*outcome = one;
			return;
		}
		ol_outcome_clear(&one);
	}

	/* Succeeded: the round went through all of them. */
	outcome->kind = first_kind;
}

/* Tells whether a calendar's events are read this round. */
static int
calendar_due(
	const struct cs_account *state,
	const struct ce_calendar *calendar,
	int64_t now_ms)
{
	const struct ol_account *account;
	char key[sizeof(account->id) + CE_STREAM_ROOM + 1U];
	size_t at;
	int shown;
	int different;

	/* A shown calendar every time. */
	account = ol_worker_account(state->worker);
	(void)snprintf(key, sizeof(key), "%s/%s", account->id, calendar->stream);
	shown = cal_choices_shown(state->choices, key, calendar->selected);
	if (shown)
		return 1;

	/* A hidden one when it was never read or was read a day ago. */
	for (at = 0; at < state->done_count; at++) {
		different = strcmp(state->done[at].stream, calendar->stream);
		if (different == 0)
			return now_ms - state->done[at].at >= CS_HIDDEN_MS;
	}

	/* Succeeded: not read since the start. */
	return 1;
}

/* Remembers when a calendar's events were read. */
static int
calendar_done(
	struct cs_account *state,
	const char *stream,
	int64_t now_ms)
{
	struct cs_done *done;
	size_t room;
	size_t at;
	int different;

	/* A calendar already known. */
	for (at = 0; at < state->done_count; at++) {
		different = strcmp(state->done[at].stream, stream);
		if (different == 0) {
			state->done[at].at = now_ms;
			return 0;
		}
	}

	/* Makes room for a new one. */
	if (state->done_count == state->done_room) {
		room = state->done_room * 2U + 16U;
		done = realloc(state->done, room * sizeof(*done));
		if (done == NULL)
			return ENOMEM;
		state->done = done;
		state->done_room = room;
	}
	(void)snprintf(state->done[state->done_count].stream, sizeof(state->done[0].stream), "%s", stream);
	state->done[state->done_count].at = now_ms;
	state->done_count++;

	/* Succeeded: it is remembered. */
	return 0;
}

/* Reads the changes of one calendar's events into the table. */
static void
calendar_run(
	struct cs_account *state,
	const struct ce_calendar *calendar,
	struct ol_outcome *outcome)
{
	struct cs_stream stream;
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_cancel *cancel;
	int again;
	int error;

	/* What the service's pages are given. */
	memset(&stream, 0, sizeof(stream));
	stream.worker = state->worker;
	stream.base = state->base;
	stream.calendar = calendar;
	stream.now = (int64_t)time(NULL);

	/* Page after page into the table. */
	db = ol_worker_db(state->worker);
	queue = ol_worker_queue(state->worker);
	cancel = ol_worker_cancel(state->worker);
	again = 0;
	error = ol_sync_run(db, queue, calendar->stream, "", state->service->page, &stream, cancel, &again, outcome);
	if (state->service->page_end != NULL)
		state->service->page_end(&stream);
	if (error != 0 && outcome->kind == OL_DONE)
		outcome_failed(outcome, error);

	/* More waits: another round soon. */
	if (again)
		ol_worker_wake(state->worker, NULL);
}

/* Makes an outcome of this machine's own failure, with errno for the daemon. */
static void
outcome_failed(
	struct ol_outcome *outcome,
	int error)
{
	/* The daemon reads errno to tell a broken disk. */
	ol_outcome_clear(outcome);
	outcome->kind = OL_FAILED;
	errno = error;
}
