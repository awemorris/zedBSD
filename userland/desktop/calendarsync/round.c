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
 * every round; a hidden one at the start and once a day.  A calendar read whole
 * (its mode is "poll") waits the service's interval after it was read, and each
 * reading starts over unless the one before stopped half way.  A calendar that
 * fails for a reason of its own does not stop the others; a failure of the
 * account or of the network ends the round.
 *
 * A round that runs past its time stops after the page at hand, asks for
 * another round at once, and that one starts with the calendar that was not
 * finished.
 */

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/calendarsync/caldav.h"
#include "userland/desktop/calendarsync/google.h"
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

/* How long one round reads events before it stops and asks for another. */
#ifndef CS_ROUND_MS
#define CS_ROUND_MS		(30LL * 1000LL)
#endif

/* What the rounds keep of one calendar's reading. */
struct cs_done {
	char stream[CE_STREAM_ROOM];
	int64_t at;		/* when it was last read to its end */
	int finished;		/* it was read to its end since the start */
	int open;		/* a reading started and did not end */
	int cut;		/* the last round's time ran out in it */
};

/* What the pages of one reading are fetched with. */
struct cs_fetch {
	struct cs_stream stream;
	ol_page_fn *page;
	struct ol_page last;	/* the page given last, released at the next one */
	int64_t started_ms;	/* when the round began to read events */
	unsigned *pages;	/* the pages the round has fetched */
	int timed_out;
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
	char resume[CE_STREAM_ROOM];	/* the calendar the next round starts with, "" for none */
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
static size_t account_first(struct cs_account *state, const struct ce_calendar *calendars, size_t count);
static int calendar_due(const struct cs_account *state, const struct ce_calendar *calendar, int64_t now_ms);
static struct cs_done *calendar_find(const struct cs_account *state, const char *stream);
static struct cs_done *calendar_entry(struct cs_account *state, const char *stream);
static int calendar_run(struct cs_account *state, const struct ce_calendar *calendar, int64_t started_ms, unsigned *pages, struct ol_outcome *outcome);
static void calendar_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void page_clear(struct ol_page *page);
static int calendar_window(struct cs_account *state, const struct ce_calendar *calendar, const char *from, const char *to, int64_t now);
static int64_t round_now(void);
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

	/* Google Calendar. */
	if (service == KL_ONLINE_SERVICE_GOOGLE)
		return gc_service();

	/* An Apple account's calendars, by CalDAV. */
	if (service == KL_ONLINE_SERVICE_APPLE)
		return cd_service();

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

	/* What the round wrote may bring an alarm that is due. */
	cs_table_written();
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
	unsigned pages;
	int64_t started_ms;
	int64_t now_ms;
	size_t first;
	size_t step;
	size_t at;
	int due;
	int cut;

	/* The first calendar's own failure is what the round reports at its end. */
	first_kind = OL_DONE;
	pages = 0U;
	started_ms = ol_clock_ms();
	first = account_first(state, calendars, count);
	for (step = 0; step < count; step++) {
		at = (first + step) % count;
		now_ms = ol_clock_ms();
		due = calendar_due(state, &calendars[at], now_ms);
		if (!due || state->service->page == NULL)
			continue;

		/* The events of one calendar. */
		memset(&one, 0, sizeof(one));
		cut = calendar_run(state, &calendars[at], started_ms, &pages, &one);
		switch (one.kind) {
		case OL_DONE:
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

		/* The time ran out: the next round starts where this one stopped. */
		if (cut) {
			(void)snprintf(state->resume, sizeof(state->resume), "%s", calendars[at].stream);
			ol_worker_wake(state->worker, NULL);
			break;
		}
	}

	/* Succeeded: the round went as far as its time let it. */
	outcome->kind = first_kind;
}

/* Gives the place the round starts at, and forgets where to start. */
static size_t
account_first(
	struct cs_account *state,
	const struct ce_calendar *calendars,
	size_t count)
{
	size_t at;
	int different;

	/* The calendar the last round did not finish, when it is still there. */
	if (state->resume[0] == '\0')
		return 0U;
	for (at = 0; at < count; at++) {
		different = strcmp(calendars[at].stream, state->resume);
		if (different == 0)
			break;
	}
	state->resume[0] = '\0';
	if (at == count)
		return 0U;

	/* Succeeded: its place. */
	return at;
}

/* Tells whether a calendar's events are read this round. */
static int
calendar_due(
	const struct cs_account *state,
	const struct ce_calendar *calendar,
	int64_t now_ms)
{
	const struct ol_account *account;
	const struct cs_done *done;
	char key[sizeof(account->id) + CE_STREAM_ROOM + 1U];
	int shown;

	/* One the last round did not finish goes on. */
	done = calendar_find(state, calendar->stream);
	if (done != NULL && done->cut)
		return 1;

	/* A hidden one when it was never read or was read a day ago. */
	account = ol_worker_account(state->worker);
	(void)snprintf(key, sizeof(key), "%s/%s", account->id, calendar->stream);
	shown = cal_choices_shown(state->choices, key, calendar->selected);
	if (!shown) {
		if (done == NULL || !done->finished)
			return 1;
		return now_ms - done->at >= CS_HIDDEN_MS;
	}

	/* One read whole waits its interval. */
	if (calendar->mode == CE_MODE_POLL && done != NULL && done->finished && !done->open)
		return now_ms - done->at >= state->service->poll_ms;

	/* Succeeded: a shown calendar every time. */
	return 1;
}

/* Gives what is kept of a calendar, or NULL. */
static struct cs_done *
calendar_find(
	const struct cs_account *state,
	const char *stream)
{
	size_t at;
	int different;

	/* An account has a few hundred calendars at most. */
	for (at = 0; at < state->done_count; at++) {
		different = strcmp(state->done[at].stream, stream);
		if (different == 0)
			return &state->done[at];
	}

	/* Succeeded: nothing is kept of it yet. */
	return NULL;
}

/* Gives what is kept of a calendar, made when there is none; NULL: no memory. */
static struct cs_done *
calendar_entry(
	struct cs_account *state,
	const char *stream)
{
	struct cs_done *done;
	size_t room;

	/* A calendar already known. */
	done = calendar_find(state, stream);
	if (done != NULL)
		return done;

	/* Makes room for a new one. */
	if (state->done_count == state->done_room) {
		room = state->done_room * 2U + 16U;
		done = realloc(state->done, room * sizeof(*done));
		if (done == NULL)
			return NULL;
		state->done = done;
		state->done_room = room;
	}
	done = &state->done[state->done_count];
	memset(done, 0, sizeof(*done));
	(void)snprintf(done->stream, sizeof(done->stream), "%s", stream);
	state->done_count++;

	/* Succeeded: the new one. */
	return done;
}

/*
 * Reads the changes of one calendar's events into the table.  1: the round's
 * time ran out before the end, and the outcome is OL_DONE.
 */
static int
calendar_run(
	struct cs_account *state,
	const struct ce_calendar *calendar,
	int64_t started_ms,
	unsigned *pages,
	struct ol_outcome *outcome)
{
	struct cs_fetch fetch;
	struct cs_done *done;
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_cancel *cancel;
	char scope[64];
	char from[9];
	char to[9];
	int again;
	int failed;
	int error;

	/* What is kept of it, so a reading half way is known. */
	done = calendar_entry(state, calendar->stream);
	if (done == NULL) {
		outcome_failed(outcome, ENOMEM);
		return 0;
	}
	db = ol_worker_db(state->worker);
	queue = ol_worker_queue(state->worker);
	cancel = ol_worker_cancel(state->worker);

	/* A calendar read whole starts over, unless the last reading stopped half way. */
	if (calendar->mode == CE_MODE_POLL && !done->open) {
		error = ol_sync_reset(db, calendar->stream);
		if (error != 0) {
			outcome_failed(outcome, error);
			return 0;
		}
	}
	done->open = 1;
	done->cut = 0;

	/* What the service's pages are given. */
	memset(&fetch, 0, sizeof(fetch));
	fetch.stream.worker = state->worker;
	fetch.stream.base = state->base;
	fetch.stream.calendar = calendar;
	fetch.stream.now = round_now();
	fetch.page = state->service->page;
	fetch.started_ms = started_ms;
	fetch.pages = pages;
	error = state->service->scope(calendar, fetch.stream.now, scope, sizeof(scope), from, to);
	if (error != 0) {
		outcome_failed(outcome, error);
		return 0;
	}

	/* Page after page into the table. */
	again = 0;
	error = ol_sync_run(db, queue, calendar->stream, scope, calendar_fetch, &fetch, cancel, &again, outcome);
	failed = errno;
	page_clear(&fetch.last);
	if (state->service->page_end != NULL)
		state->service->page_end(&fetch.stream);
	if (again)
		ol_worker_wake(state->worker, NULL);

	/* The round's time ran out: the rest is for the next round. */
	if (outcome->kind == OL_CANCELLED && fetch.timed_out) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_DONE;
		done->cut = 1;
		return 1;
	}
	if (error != 0 && outcome->kind == OL_DONE)
		outcome_failed(outcome, error);
	if (outcome->kind == OL_FAILED && error == 0)
		errno = failed;
	if (outcome->kind != OL_DONE)
		return 0;

	/* Read to its end: the days it holds go into its record. */
	done->open = 0;
	done->finished = 1;
	done->at = ol_clock_ms();
	error = calendar_window(state, calendar, from, to, fetch.stream.now);
	if (error != 0)
		outcome_failed(outcome, error);

	/* Succeeded or failed: the outcome says; no time ran out. */
	return 0;
}

/* Fetches one page for ol_sync_run, or stops the reading when the round's time is up. */
static void
calendar_fetch(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cs_fetch *fetch;
	int64_t now_ms;

	/* The page before this one is in the table now. */
	fetch = context;
	page_clear(&fetch->last);

	/* Past its time, a round that fetched a page stops where it can go on. */
	now_ms = ol_clock_ms();
	if (now_ms - fetch->started_ms >= CS_ROUND_MS && *fetch->pages >= 1U && mark != NULL) {
		fetch->timed_out = 1;
		memset(page, 0, sizeof(*page));
		outcome->kind = OL_CANCELLED;
		return;
	}

	/* The service's page, kept to be released. */
	fetch->page(&fetch->stream, mark, whole, page, outcome);
	if (outcome->kind != OL_DONE)
		return;
	fetch->last = *page;
	(*fetch->pages)++;
}

/* Releases what a page holds. */
static void
page_clear(
	struct ol_page *page)
{
	size_t at;

	/* Each item, then the list, the marks and the extra commit. */
	for (at = 0; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	ol_batch_free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* Writes the days a calendar now holds into its record, when they changed. */
static int
calendar_window(
	struct cs_account *state,
	const struct ce_calendar *calendar,
	const char *from,
	const char *to,
	int64_t now)
{
	struct ce_calendar record;
	struct ol_db *db;
	struct ol_batch *batch;
	struct tm clock;
	time_t seconds;
	char month[7];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	char *text;
	int same_from;
	int same_to;
	int same_month;
	int error;

	/* The month the window was made for. */
	seconds = (time_t)now;
	memset(&clock, 0, sizeof(clock));
	(void)gmtime_r(&seconds, &clock);
	(void)snprintf(month, sizeof(month), "%04u%02u", (unsigned)(clock.tm_year + 1900) % 10000U,
		       (unsigned)(clock.tm_mon + 1) % 100U);

	/* The record as the table has it now. */
	db = ol_worker_db(state->worker);
	(void)snprintf(key, sizeof(key), "k/cal/%s", calendar->stream);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	error = ce_calendar_read(value, length, &record);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* Nothing is written while the days stay. */
	same_from = strcmp(record.from, from);
	same_to = strcmp(record.to, to);
	same_month = strcmp(record.month, month);
	if (same_from == 0 && same_to == 0 && same_month == 0) {
		ce_calendar_clear(&record);
		return 0;
	}
	(void)snprintf(record.from, sizeof(record.from), "%s", from);
	(void)snprintf(record.to, sizeof(record.to), "%s", to);
	(void)snprintf(record.month, sizeof(record.month), "%s", month);
	text = NULL;
	length = 0U;
	error = ce_calendar_write(&record, &text, &length);
	ce_calendar_clear(&record);
	if (error != 0)
		return error;

	/* One commit for the record. */
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0)
		error = ol_batch_put(batch, key, text, length);
	if (error == 0)
		error = ol_db_commit(db, batch);
	free(text);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: the record says what is held. */
	return 0;
}

/* Gives the time the windows are made from, in seconds. */
static int64_t
round_now(void)
{
#ifdef CALENDARSYNC_TEST_CLOCK
	const char *text;

	/* A test gives another day. */
	text = getenv("CALENDARSYNC_NOW");
	if (text != NULL && text[0] != '\0')
		return (int64_t)strtoll(text, NULL, 10);
#endif

	/* Succeeded: the clock of the machine. */
	return (int64_t)time(NULL);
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
