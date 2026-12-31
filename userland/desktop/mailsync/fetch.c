/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bodies and searches the window asks for, fetched by a thread of each
 * account beside its round, so that a long first sync does not hold them up.
 * On mains power, with nothing asked, the thread also reads the newest mail of
 * the inbox ahead.
 *
 * A body is a file under body/ of the account's directory and a record that
 * says how far it is; the thread alone writes both.  A body is written to a
 * .new file and renamed, then recorded, so that stopping at any point leaves
 * nothing that claims what is not there.  When the files pass their cap, the
 * ones opened longest ago go, their records first.  The daily removal of old
 * bodies (tidy.c) holds this thread off each one it looks at.
 *
 * Asks come from the daemon's main thread and are only queued.  The newest
 * one is served first.
 */

#include "userland/desktop/mailsync/fetch.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/round.h"
#include "userland/desktop/mailsync/waiting.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* How long an ask that could not be served waits, when the service says no time. */
#ifndef MAIL_FETCH_RETRY_MS
#define MAIL_FETCH_RETRY_MS	(60LL * 1000LL)
#endif

/* The newest mail of the inbox read ahead. */
#ifndef MAIL_FETCH_AHEAD_MOST
#define MAIL_FETCH_AHEAD_MOST	200U
#endif

/* The most an account's bodies take, and what is left after old ones are dropped. */
#ifndef MAIL_FETCH_BODY_CAP
#define MAIL_FETCH_BODY_CAP	(1024ULL * 1024ULL * 1024ULL)
#endif
#ifndef MAIL_FETCH_BODY_LOW
#define MAIL_FETCH_BODY_LOW	(900ULL * 1024ULL * 1024ULL)
#endif

/* How often a body's time of opening is written, and how old an unfinished ask is dropped, in seconds. */
#define FETCH_OPENED_WRITE_S	3600LL
#define FETCH_STALE_S		(24LL * 3600LL)

/* The asks kept waiting, and the longest search. */
#define FETCH_QUEUE_MOST	64U
#define FETCH_SEARCH_MOST	200U

/* The records of bodies, and room for a path below the account's directory. */
#define FETCH_BODY_PREFIX	"k/body/"
#define FETCH_PATH_ROOM		1024U

/* A host test stops the process at these points. */
#ifdef MAIL_FETCH_TEST_HOOKS
void mail_fetch_test_hook(const char *point);
#define FETCH_HOOK(point)	mail_fetch_test_hook(point)
#else
#define FETCH_HOOK(point)	((void)0)
#endif

/* What one try at a body came to. */
enum fetch_result {
	FETCH_SETTLED,	/* there, or failed: recorded */
	FETCH_LATER,	/* the record stays asked; try again at not_before */
	FETCH_STOPPED	/* cancelled */
};

/* One ask of a body. */
struct fetch_ask {
	char key[MB_KEY_ROOM];
	uint64_t order;		/* the newest ask has the highest */
	int64_t not_before;	/* ol_clock_ms; 0: at once */
};

/* A message that may be read ahead. */
struct fetch_ahead {
	char key[MB_KEY_ROOM];
	int64_t date;
	int file;		/* it carries a file: not read ahead */
};

/* A body on disk that may be dropped. */
struct fetch_old {
	char key[MB_KEY_ROOM];
	int64_t opened;
};

/* One account's asks and the thread that serves them. */
struct mail_fetch {
	struct mail_fetch *next;	/* the list that hears of power and network */
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_mutex_t bodies;		/* held while a body's record and file are looked at and changed */
	uint64_t freed;			/* under bodies: what others removed from body/ */
	struct ol_db *db;
	struct ol_session *session;
	struct ol_http *http;
	const struct mail_remote *remote;
	void *state;
	char *directory;

	/* Under lock. */
	struct fetch_ask asks[FETCH_QUEUE_MOST];
	size_t ask_count;
	uint64_t ask_order;
	char dropped[FETCH_QUEUE_MOST][MB_KEY_ROOM];	/* pushed out of the queue: their asked records go */
	size_t dropped_count;
	char search_text[FETCH_SEARCH_MOST + 1U];
	int64_t search_serial;		/* of the newest search asked */
	int64_t serial_last;
	int search_pending;
	int search_yield;		/* a body asked while searching goes first */
	int searching;			/* the request in flight is a search */
	struct ol_cancel *cancel;	/* of the request in flight; NULL: none */
	int stop;
	int mains;
	int network;
	int ahead_on;			/* a round went well: reading ahead may go on */
	int ahead_stale;		/* make the list to read ahead again */

	/* The thread's own. */
	struct fetch_ahead *ahead;
	size_t ahead_count;
	size_t ahead_at;
	uint64_t body_bytes;		/* what the files under body/ take */
};

static pthread_mutex_t fetch_all_lock = PTHREAD_MUTEX_INITIALIZER;
static struct mail_fetch *fetch_all;
static int fetch_mains_on;
static int fetch_network_on = 1;

static void fetch_cond_init(pthread_cond_t *cond);
static void fetch_queue_put(struct mail_fetch *fetch, const char *key, uint64_t order, int64_t not_before);
static int fetch_ready(const struct mail_fetch *fetch, int64_t now_ms, int64_t *wake_ms);
static void *fetch_thread(void *argument);
static void fetch_wait(struct mail_fetch *fetch, int64_t wake_ms);
static struct ol_cancel *fetch_cancel_begin(struct mail_fetch *fetch, int searching);
static void fetch_cancel_end(struct mail_fetch *fetch, struct ol_cancel *cancel);
static void fetch_serve_body(struct mail_fetch *fetch, const struct fetch_ask *ask);
static enum fetch_result fetch_body(struct mail_fetch *fetch, const char *key, int ahead, struct ol_cancel *cancel, int64_t *not_before);
static void fetch_download(struct mail_fetch *fetch, const char *key, const char *path, struct ol_cancel *cancel, struct ol_outcome *outcome);
static int fetch_directories(const char *directory, const char *path);
static void fetch_record(struct mail_fetch *fetch, const char *old_key, const char *key, unsigned state, const char *word, int64_t opened);
static void fetch_serve_search(struct mail_fetch *fetch);
static int fetch_search_superseded(struct mail_fetch *fetch, int64_t serial);
static void fetch_search_done(struct mail_fetch *fetch, struct ol_batch *batch, const struct mb_found *found);
static const char *fetch_word(const struct ol_outcome *outcome);
static void fetch_clear_dropped(struct mail_fetch *fetch);
static void fetch_start(struct mail_fetch *fetch);
static void fetch_start_files(struct mail_fetch *fetch);
static void fetch_start_records(struct mail_fetch *fetch);
static void fetch_start_search(struct mail_fetch *fetch);
static void fetch_serve_ahead(struct mail_fetch *fetch);
static void fetch_ahead_make(struct mail_fetch *fetch);
static void fetch_ahead_add(struct mail_fetch *fetch, const char *key, int64_t date, int file);
static void fetch_trim(struct mail_fetch *fetch, const char *keep);
static int fetch_old_compare(const void *left, const void *right);
static uint64_t fetch_file_size(const char *path);
static void fetch_freed_apply(struct mail_fetch *fetch);

/*
 * Starts an account's thread of asks.  The account without a session asks
 * nothing: *fetch is NULL then.
 */
int
mail_fetch_open(
	struct ol_worker *worker,
	const struct mail_remote *remote,
	void *state,
	struct mail_fetch **fetch)
{
	const struct ol_account *account;
	const struct ol_service *services;
	struct mail_fetch *made;
	struct mb_found found;
	struct timespec now;
	const char *ca_file;
	size_t count;
	size_t at;
	int error;

	*fetch = NULL;
	if (ol_worker_session(worker) == NULL)
		return 0;

	/* The certificates its own connections trust are the service's. */
	account = ol_worker_account(worker);
	services = mail_services(&count);
	ca_file = NULL;
	for (at = 0U; at < count; at++) {
		if (services[at].service == account->service)
			ca_file = services[at].ca_file;
	}

	/* What the thread works with. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->db = ol_worker_db(worker);
	made->session = ol_worker_session(worker);
	made->remote = remote;
	made->state = state;
	made->directory = strdup(ol_worker_directory(worker));
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}
	error = ol_http_open(ca_file, &made->http);
	if (error != 0) {
		free(made->directory);
		free(made);
		return error;
	}

	/* Searches count up from the last one of the table, and from the clock. */
	(void)clock_gettime(CLOCK_REALTIME, &now);
	made->serial_last = (int64_t)now.tv_sec * 1000LL + (int64_t)(now.tv_nsec / 1000000L);
	memset(&found, 0, sizeof(found));
	error = mb_found_read(made->db, &found);
	if (error == 0 && found.serial > made->serial_last)
		made->serial_last = found.serial;
	mb_found_clear(&found);

	(void)pthread_mutex_init(&made->lock, NULL);
	(void)pthread_mutex_init(&made->bodies, NULL);
	fetch_cond_init(&made->cond);

	/* It hears of power and network from now on. */
	(void)pthread_mutex_lock(&fetch_all_lock);

	made->mains = fetch_mains_on;
	made->network = fetch_network_on;
	made->next = fetch_all;
	fetch_all = made;

	(void)pthread_mutex_unlock(&fetch_all_lock);

	error = pthread_create(&made->thread, NULL, fetch_thread, made);
	if (error != 0) {
		made->stop = 1;
		mail_fetch_close(made);
		return error;
	}

	/* Succeeded: mail_fetch_close releases it. */
	*fetch = made;
	return 0;
}

/*
 * Stops the request in flight, joins the thread and releases it all.
 */
void
mail_fetch_close(
	struct mail_fetch *fetch)
{
	struct mail_fetch **link;
	int started;

	if (fetch == NULL)
		return;

	/* No more news of power and network. */
	(void)pthread_mutex_lock(&fetch_all_lock);

	for (link = &fetch_all; *link != NULL; link = &(*link)->next) {
		if (*link != fetch)
			continue;
		*link = fetch->next;
		break;
	}

	(void)pthread_mutex_unlock(&fetch_all_lock);

	/* A thread that never started has stop set already. */
	(void)pthread_mutex_lock(&fetch->lock);

	started = fetch->stop == 0;
	fetch->stop = 1;
	if (fetch->cancel != NULL)
		ol_cancel_set(fetch->cancel);
	(void)pthread_cond_broadcast(&fetch->cond);

	(void)pthread_mutex_unlock(&fetch->lock);
	if (started)
		(void)pthread_join(fetch->thread, NULL);

	ol_http_close(fetch->http);
	(void)pthread_cond_destroy(&fetch->cond);
	(void)pthread_mutex_destroy(&fetch->bodies);
	(void)pthread_mutex_destroy(&fetch->lock);
	free(fetch->ahead);
	free(fetch->directory);
	free(fetch);
}

/*
 * Asks for the body of a message.
 */
int
mail_fetch_body(
	struct mail_fetch *fetch,
	const char *key)
{
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	size_t length;
	int error;

	/* Only a message's key is taken. */
	length = strlen(key);
	if (length >= MB_KEY_ROOM)
		return EINVAL;
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return EINVAL;

	(void)pthread_mutex_lock(&fetch->lock);

	fetch->ask_order++;
	fetch_queue_put(fetch, key, fetch->ask_order, 0);

	/* A search on its way waits for the body. */
	if (fetch->searching && fetch->cancel != NULL) {
		fetch->search_yield = 1;
		ol_cancel_set(fetch->cancel);
	}
	(void)pthread_cond_broadcast(&fetch->cond);

	(void)pthread_mutex_unlock(&fetch->lock);

	/* Succeeded: queued. */
	return 0;
}

/*
 * Asks the service to look for text; serial names the results.
 */
int
mail_fetch_search(
	struct mail_fetch *fetch,
	const char *text,
	int64_t *serial)
{
	size_t length;
	size_t at;

	*serial = 0;
	if (fetch->remote->search == NULL)
		return ENOTSUP;
	length = strlen(text);
	if (length > FETCH_SEARCH_MOST)
		return EINVAL;

	(void)pthread_mutex_lock(&fetch->lock);

	/* The words are one line. */
	memcpy(fetch->search_text, text, length + 1U);
	for (at = 0U; at < length; at++) {
		if (fetch->search_text[at] == '\r' || fetch->search_text[at] == '\n')
			fetch->search_text[at] = ' ';
	}
	fetch->serial_last++;
	fetch->search_serial = fetch->serial_last;
	fetch->search_pending = 1;
	fetch->search_yield = 0;
	*serial = fetch->search_serial;

	/* The one before is not wanted any more. */
	if (fetch->searching && fetch->cancel != NULL)
		ol_cancel_set(fetch->cancel);
	(void)pthread_cond_broadcast(&fetch->cond);

	(void)pthread_mutex_unlock(&fetch->lock);

	/* Succeeded: queued. */
	return 0;
}

/*
 * A round ended: after a good one what waited is tried at once, and the inbox
 * may be read ahead.
 */
void
mail_fetch_round_done(
	struct mail_fetch *fetch,
	unsigned kind)
{
	size_t at;

	if (fetch == NULL || kind != OL_DONE)
		return;

	(void)pthread_mutex_lock(&fetch->lock);

	for (at = 0U; at < fetch->ask_count; at++)
		fetch->asks[at].not_before = 0;
	fetch->ahead_on = 1;
	fetch->ahead_stale = 1;
	(void)pthread_cond_broadcast(&fetch->cond);

	(void)pthread_mutex_unlock(&fetch->lock);
}

/*
 * Tells every account whether the machine is on mains power.
 */
void
mail_fetch_mains(
	int on)
{
	struct mail_fetch *fetch;

	(void)pthread_mutex_lock(&fetch_all_lock);

	fetch_mains_on = on;
	for (fetch = fetch_all; fetch != NULL; fetch = fetch->next) {
		(void)pthread_mutex_lock(&fetch->lock);
		fetch->mains = on;
		(void)pthread_cond_broadcast(&fetch->cond);
		(void)pthread_mutex_unlock(&fetch->lock);
	}

	(void)pthread_mutex_unlock(&fetch_all_lock);
}

/*
 * Tells every account whether there is a network; what waited for one is
 * tried at once when it comes back.
 */
void
mail_fetch_network(
	int connected)
{
	struct mail_fetch *fetch;
	size_t at;

	(void)pthread_mutex_lock(&fetch_all_lock);

	fetch_network_on = connected;
	for (fetch = fetch_all; fetch != NULL; fetch = fetch->next) {
		(void)pthread_mutex_lock(&fetch->lock);
		if (connected && fetch->network == 0) {
			for (at = 0U; at < fetch->ask_count; at++)
				fetch->asks[at].not_before = 0;
		}
		fetch->network = connected;
		(void)pthread_cond_broadcast(&fetch->cond);
		(void)pthread_mutex_unlock(&fetch->lock);
	}

	(void)pthread_mutex_unlock(&fetch_all_lock);
}

/*
 * Holds the thread off the records and files of bodies until
 * mail_fetch_bodies_release; it may go on downloading meanwhile.
 */
void
mail_fetch_bodies_hold(
	struct mail_fetch *fetch)
{
	/* An account without a thread has nothing to hold off. */
	if (fetch == NULL)
		return;
	(void)pthread_mutex_lock(&fetch->bodies);
}

/*
 * Lets the thread at its bodies again, and tells it how many bytes of body
 * files were removed meanwhile.
 */
void
mail_fetch_bodies_release(
	struct mail_fetch *fetch,
	uint64_t freed)
{
	if (fetch == NULL)
		return;
	fetch->freed += freed;
	(void)pthread_mutex_unlock(&fetch->bodies);
}

/* A condition variable whose times are those of the monotonic clock. */
static void
fetch_cond_init(
	pthread_cond_t *cond)
{
	pthread_condattr_t attr;

	(void)pthread_condattr_init(&attr);
	(void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	(void)pthread_cond_init(cond, &attr);
	(void)pthread_condattr_destroy(&attr);
}

/*
 * Puts an ask into the queue (lock held).  A key already there takes the newer
 * order; a full queue pushes its oldest ask out.
 */
static void
fetch_queue_put(
	struct mail_fetch *fetch,
	const char *key,
	uint64_t order,
	int64_t not_before)
{
	struct fetch_ask *ask;
	size_t oldest;
	size_t at;
	int compare;

	/* Once per message. */
	for (at = 0U; at < fetch->ask_count; at++) {
		compare = strcmp(fetch->asks[at].key, key);
		if (compare != 0)
			continue;
		if (order > fetch->asks[at].order) {
			fetch->asks[at].order = order;
			fetch->asks[at].not_before = not_before;
		}
		return;
	}

	/* A full queue forgets its oldest. */
	if (fetch->ask_count == FETCH_QUEUE_MOST) {
		oldest = 0U;
		for (at = 1U; at < fetch->ask_count; at++) {
			if (fetch->asks[at].order < fetch->asks[oldest].order)
				oldest = at;
		}
		if (order < fetch->asks[oldest].order)
			return;
		if (fetch->dropped_count < FETCH_QUEUE_MOST) {
			memcpy(fetch->dropped[fetch->dropped_count], fetch->asks[oldest].key, MB_KEY_ROOM);
			fetch->dropped_count++;
		}
		fetch->ask_count--;
		fetch->asks[oldest] = fetch->asks[fetch->ask_count];
	}

	ask = &fetch->asks[fetch->ask_count];
	(void)snprintf(ask->key, sizeof(ask->key), "%s", key);
	ask->order = order;
	ask->not_before = not_before;
	fetch->ask_count++;
}

/* The newest ask that may be tried now (lock held), or -1 and the time of the next. */
static int
fetch_ready(
	const struct mail_fetch *fetch,
	int64_t now_ms,
	int64_t *wake_ms)
{
	int best;
	size_t at;

	best = -1;
	*wake_ms = 0;
	for (at = 0U; at < fetch->ask_count; at++) {
		if (fetch->asks[at].not_before > now_ms) {
			if (*wake_ms == 0 || fetch->asks[at].not_before < *wake_ms)
				*wake_ms = fetch->asks[at].not_before;
			continue;
		}
		if (best < 0 || fetch->asks[at].order > fetch->asks[best].order)
			best = (int)at;
	}

	/* Succeeded: the index, or -1. */
	return best;
}

/* The account's thread of asks: the newest search, then the newest body, then reading ahead. */
static void *
fetch_thread(
	void *argument)
{
	struct mail_fetch *fetch;
	struct fetch_ask ask;
	int64_t now_ms;
	int64_t wake_ms;
	int ready;

	fetch = argument;
	fetch_start(fetch);

	(void)pthread_mutex_lock(&fetch->lock);
	while (fetch->stop == 0) {
		/* The records of asks pushed out of the queue go first. */
		if (fetch->dropped_count > 0U) {
			(void)pthread_mutex_unlock(&fetch->lock);
			fetch_clear_dropped(fetch);
			(void)pthread_mutex_lock(&fetch->lock);
			continue;
		}

		now_ms = ol_clock_ms();
		ready = fetch_ready(fetch, now_ms, &wake_ms);
		if (ready < 0)
			fetch->search_yield = 0;

		if (fetch->search_pending && fetch->search_yield == 0) {
			(void)pthread_mutex_unlock(&fetch->lock);
			fetch_serve_search(fetch);
			(void)pthread_mutex_lock(&fetch->lock);
			continue;
		}

		if (ready >= 0) {
			ask = fetch->asks[ready];
			fetch->ask_count--;
			fetch->asks[ready] = fetch->asks[fetch->ask_count];
			(void)pthread_mutex_unlock(&fetch->lock);
			fetch_serve_body(fetch, &ask);
			(void)pthread_mutex_lock(&fetch->lock);
			continue;
		}

		if (fetch->ahead_on && fetch->mains && fetch->network) {
			(void)pthread_mutex_unlock(&fetch->lock);
			fetch_serve_ahead(fetch);
			(void)pthread_mutex_lock(&fetch->lock);
			continue;
		}

		fetch_wait(fetch, wake_ms);
	}
	(void)pthread_mutex_unlock(&fetch->lock);

	return NULL;
}

/* Waits for news, or until the next ask may be tried (lock held). */
static void
fetch_wait(
	struct mail_fetch *fetch,
	int64_t wake_ms)
{
	struct timespec until;

	if (wake_ms == 0) {
		(void)pthread_cond_wait(&fetch->cond, &fetch->lock);
		return;
	}
	until.tv_sec = (time_t)(wake_ms / 1000LL);
	until.tv_nsec = (long)(wake_ms % 1000LL) * 1000000L;
	(void)pthread_cond_timedwait(&fetch->cond, &fetch->lock, &until);
}

/* The cancel of one request, set at once when the thread is to stop. */
static struct ol_cancel *
fetch_cancel_begin(
	struct mail_fetch *fetch,
	int searching)
{
	struct ol_cancel *cancel;
	int error;

	cancel = NULL;
	error = ol_cancel_new(&cancel);
	if (error != 0)
		return NULL;

	(void)pthread_mutex_lock(&fetch->lock);

	fetch->cancel = cancel;
	fetch->searching = searching;
	if (fetch->stop)
		ol_cancel_set(cancel);

	(void)pthread_mutex_unlock(&fetch->lock);
	return cancel;
}

/* The request is over: its cancel goes. */
static void
fetch_cancel_end(
	struct mail_fetch *fetch,
	struct ol_cancel *cancel)
{
	(void)pthread_mutex_lock(&fetch->lock);

	fetch->cancel = NULL;
	fetch->searching = 0;

	(void)pthread_mutex_unlock(&fetch->lock);
	ol_cancel_free(cancel);
}

/* Serves one ask; one that cannot be served yet goes back to the queue. */
static void
fetch_serve_body(
	struct mail_fetch *fetch,
	const struct fetch_ask *ask)
{
	struct ol_cancel *cancel;
	enum fetch_result result;
	int64_t not_before;

	cancel = fetch_cancel_begin(fetch, 0);
	not_before = 0;
	result = FETCH_LATER;
	if (cancel != NULL)
		result = fetch_body(fetch, ask->key, 0, cancel, &not_before);
	fetch_cancel_end(fetch, cancel);
	if (result != FETCH_LATER)
		return;
	if (not_before == 0)
		not_before = ol_clock_ms() + MAIL_FETCH_RETRY_MS;

	(void)pthread_mutex_lock(&fetch->lock);

	fetch_queue_put(fetch, ask->key, ask->order, not_before);

	(void)pthread_mutex_unlock(&fetch->lock);
}

/*
 * One try at the body of a message: there already, or recorded as asked, then
 * fetched into a file, then recorded as there or failed.
 */
static enum fetch_result
fetch_body(
	struct mail_fetch *fetch,
	const char *key,
	int ahead,
	struct ol_cancel *cancel,
	int64_t *not_before)
{
	char now_key[MB_KEY_ROOM];
	char path[FETCH_PATH_ROOM];
	char temporary[FETCH_PATH_ROOM + 8U];
	char word[33];
	const char *failure;
	struct ol_outcome outcome;
	struct stat information;
	uint64_t before;
	uint64_t size;
	unsigned state;
	int64_t opened;
	int64_t now;
	size_t length;
	int network;
	int attempt;
	int present;
	int status;
	int error;

	/* Where the message is now, and how far its body is. */
	error = mb_moved_follow(fetch->db, key, now_key);
	if (error != 0)
		return FETCH_SETTLED;
	error = mb_body_path(fetch->directory, now_key, MB_BODY_WHOLE, path, sizeof(path));
	if (error != 0)
		return FETCH_SETTLED;

	/* What is there and its record are looked at and written in one. */
	mail_fetch_bodies_hold(fetch);
	error = mb_body_state_read(fetch->db, now_key, &state, word, &opened);
	if (error != 0)
		state = MB_BODY_NOT_ASKED;
	now = (int64_t)time(NULL);

	/* There already: only the time of opening moves on. */
	status = stat(path, &information);
	present = status == 0;
	if (state == MB_BODY_THERE && present) {
		if (ahead == 0 && now - opened >= FETCH_OPENED_WRITE_S)
			fetch_record(fetch, key, now_key, MB_BODY_THERE, "", now);
		else
			fetch_record(fetch, key, now_key, MB_BODY_THERE, NULL, opened);
		mail_fetch_bodies_release(fetch, 0U);
		return FETCH_SETTLED;
	}

	/* Asked, written once; the time is when the user asked. */
	if (ahead == 0 && (state != MB_BODY_ASKED || opened == 0))
		opened = now;
	else if (state != MB_BODY_ASKED)
		opened = 0;
	fetch_record(fetch, key, now_key, MB_BODY_ASKED, "", opened);
	mail_fetch_bodies_release(fetch, 0U);
	FETCH_HOOK("asked");

	(void)pthread_mutex_lock(&fetch->lock);
	network = fetch->network;
	(void)pthread_mutex_unlock(&fetch->lock);
	if (network == 0)
		return FETCH_LATER;

	/* Into a file of its own, again at once when the answer is broken. */
	error = fetch_directories(fetch->directory, path);
	if (error != 0) {
		fetch_record(fetch, key, now_key, MB_BODY_FAILED, "disk", opened);
		return FETCH_SETTLED;
	}
	(void)snprintf(temporary, sizeof(temporary), "%s.new", path);
	memset(&outcome, 0, sizeof(outcome));
	for (attempt = 0; attempt < 2; attempt++) {
		ol_outcome_clear(&outcome);
		fetch_download(fetch, now_key, temporary, cancel, &outcome);
		if (outcome.kind != OL_BROKEN)
			break;
	}

	/* The file takes its place, then the record says so. */
	if (outcome.kind == OL_DONE) {
		ol_outcome_clear(&outcome);
		FETCH_HOOK("written");
		mail_fetch_bodies_hold(fetch);
		before = fetch_file_size(path);
		size = fetch_file_size(temporary);
		status = rename(temporary, path);
		if (status != 0) {
			(void)unlink(temporary);
			fetch_record(fetch, key, now_key, MB_BODY_FAILED, "disk", opened);
			mail_fetch_bodies_release(fetch, 0U);
			return FETCH_SETTLED;
		}
		FETCH_HOOK("renamed");
		fetch_record(fetch, key, now_key, MB_BODY_THERE, "", opened);
		mail_fetch_bodies_release(fetch, 0U);
		fetch_freed_apply(fetch);
		fetch->body_bytes = fetch->body_bytes - before + size;
		if (fetch->body_bytes > MAIL_FETCH_BODY_CAP)
			fetch_trim(fetch, now_key);
		return FETCH_SETTLED;
	}
	(void)unlink(temporary);

	/* Cancelled and the network's troubles keep it asked; the others fail it. */
	failure = "refused";
	switch (outcome.kind) {
	case OL_CANCELLED:
		ol_outcome_clear(&outcome);
		return FETCH_STOPPED;
	case OL_OFFLINE:
	case OL_WAIT:
	case OL_SERVER:
	case OL_SIGN_IN:
		*not_before = outcome.retry_at;
		ol_outcome_clear(&outcome);
		return FETCH_LATER;
	case OL_MISSING:
		failure = "gone";
		break;
	case OL_BROKEN:
		failure = "damaged";
		break;
	case OL_FAILED:
		failure = "disk";
		break;
	case OL_FULL:
		failure = "full";
		break;
	default:
		length = strlen(outcome.word);
		if (length > 0U && length < sizeof(word))
			failure = outcome.word;
		break;
	}
	fetch_record(fetch, key, now_key, MB_BODY_FAILED, failure, opened);
	ol_outcome_clear(&outcome);
	return FETCH_SETTLED;
}

/* Has the service write the message of a key into a file. */
static void
fetch_download(
	struct mail_fetch *fetch,
	const char *key,
	const char *path,
	struct ol_cancel *cancel,
	struct ol_outcome *outcome)
{
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	struct mail_line line;
	int output;
	int status;
	int error;

	outcome->kind = OL_REFUSED;
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return;
	output = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (output < 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&line, 0, sizeof(line));
	line.session = fetch->session;
	line.http = fetch->http;
	line.cancel = cancel;
	line.db = fetch->db;
	line.directory = fetch->directory;
	line.state = fetch->state;
	fetch->remote->body(&line, id, output, outcome);

	status = close(output);
	if (status != 0 && outcome->kind == OL_DONE)
		outcome->kind = OL_FAILED;
}

/* Makes body/ and the two-digit directory a body's path is in. */
static int
fetch_directories(
	const char *directory,
	const char *path)
{
	char parent[FETCH_PATH_ROOM];
	char *slash;
	int status;

	(void)snprintf(parent, sizeof(parent), "%s/body", directory);
	status = mkdir(parent, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;

	(void)snprintf(parent, sizeof(parent), "%s", path);
	slash = strrchr(parent, '/');
	if (slash == NULL)
		return EINVAL;
	*slash = '\0';
	status = mkdir(parent, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;

	/* Succeeded: both are there. */
	return 0;
}

/*
 * Records how far a body is, under the message's key now; an asked record left
 * under the key the window asked with goes.  A NULL word changes only that.
 */
static void
fetch_record(
	struct mail_fetch *fetch,
	const char *old_key,
	const char *key,
	unsigned state,
	const char *word,
	int64_t opened)
{
	struct ol_batch *batch;
	char old_word[33];
	unsigned old_state;
	int64_t old_opened;
	int compare;
	int writes;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return;
	writes = 0;
	compare = strcmp(old_key, key);
	if (compare != 0) {
		error = mb_body_state_read(fetch->db, old_key, &old_state, old_word, &old_opened);
		if (error == 0 && old_state != MB_BODY_NOT_ASKED) {
			error = mb_body_state_put(batch, old_key, MB_BODY_NOT_ASKED, NULL, 0);
			writes = 1;
		}
	}
	if (word != NULL) {
		error = mb_body_state_read(fetch->db, key, &old_state, old_word, &old_opened);
		compare = strcmp(old_word, word);
		if (error != 0 || old_state != state || compare != 0 || old_opened != opened) {
			error = mb_body_state_put(batch, key, state, word, opened);
			writes = 1;
		}
	}

	if (writes != 0 && error == 0)
		(void)ol_db_commit(fetch->db, batch);
	ol_batch_free(batch);
}

/* Serves the newest search: records it, asks the service, records the results. */
static void
fetch_serve_search(
	struct mail_fetch *fetch)
{
	char text[FETCH_SEARCH_MOST + 1U];
	struct ol_outcome outcome;
	struct mail_line line;
	struct mb_found found;
	struct ol_batch *batch;
	struct ol_batch *results;
	struct ol_cancel *cancel;
	int64_t serial;
	int superseded;
	int network;
	int yielded;
	int more;
	int error;

	(void)pthread_mutex_lock(&fetch->lock);

	memcpy(text, fetch->search_text, sizeof(text));
	serial = fetch->search_serial;
	network = fetch->network;
	fetch->search_pending = 0;

	(void)pthread_mutex_unlock(&fetch->lock);

	/* The search on its way, without the results of the ones before. */
	memset(&found, 0, sizeof(found));
	found.serial = serial;
	found.text = text;
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return;
	error = mb_found_put(batch, &found);
	if (error == 0)
		error = mb_found_forget(fetch->db, batch, serial);
	if (error == 0)
		error = ol_db_commit(fetch->db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return;

	/* Without a network it fails at once. */
	results = NULL;
	error = ol_batch_new(&results);
	if (error != 0)
		return;
	if (network == 0) {
		found.done = 1;
		found.word = "offline";
		fetch_search_done(fetch, results, &found);
		return;
	}

	cancel = fetch_cancel_begin(fetch, 1);
	if (cancel == NULL) {
		ol_batch_free(results);
		return;
	}
	memset(&line, 0, sizeof(line));
	line.session = fetch->session;
	line.http = fetch->http;
	line.cancel = cancel;
	line.db = fetch->db;
	line.directory = fetch->directory;
	line.state = fetch->state;
	more = 0;
	memset(&outcome, 0, sizeof(outcome));
	fetch->remote->search(&line, text, serial, results, &more, &outcome);
	fetch_cancel_end(fetch, cancel);

	/* A newer one takes its place; one that yielded to a body is tried again. */
	superseded = fetch_search_superseded(fetch, serial);
	if (superseded || outcome.kind == OL_CANCELLED) {
		(void)pthread_mutex_lock(&fetch->lock);
		yielded = fetch->search_yield;
		if (superseded == 0 && yielded)
			fetch->search_pending = 1;
		(void)pthread_mutex_unlock(&fetch->lock);
		ol_batch_free(results);
		ol_outcome_clear(&outcome);
		return;
	}

	/* The results and the word of its end in one commit. */
	found.done = 1;
	if (outcome.kind == OL_DONE) {
		found.more = more;
	} else {
		ol_batch_free(results);
		results = NULL;
		error = ol_batch_new(&results);
		if (error != 0) {
			ol_outcome_clear(&outcome);
			return;
		}
		found.word = (char *)fetch_word(&outcome);
	}
	fetch_search_done(fetch, results, &found);
	ol_outcome_clear(&outcome);
}

/* 1: a newer search was asked since serial. */
static int
fetch_search_superseded(
	struct mail_fetch *fetch,
	int64_t serial)
{
	int superseded;

	(void)pthread_mutex_lock(&fetch->lock);
	superseded = fetch->search_serial != serial;
	(void)pthread_mutex_unlock(&fetch->lock);

	return superseded;
}

/* Commits a finished search's record with what the batch holds, and releases the batch. */
static void
fetch_search_done(
	struct mail_fetch *fetch,
	struct ol_batch *batch,
	const struct mb_found *found)
{
	int error;

	error = mb_found_put(batch, found);
	if (error == 0)
		(void)ol_db_commit(fetch->db, batch);
	ol_batch_free(batch);
}

/* The word a failed search is recorded with. */
static const char *
fetch_word(
	const struct ol_outcome *outcome)
{
	size_t length;

	switch (outcome->kind) {
	case OL_OFFLINE:
		return "offline";
	case OL_SIGN_IN:
		return "sign_in";
	case OL_WAIT:
	case OL_SERVER:
	case OL_BROKEN:
		return "service";
	case OL_DENIED:
		return "denied";
	case OL_FULL:
		return "full";
	default:
		break;
	}
	length = strlen(outcome->word);
	if (length > 0U && length <= 32U)
		return outcome->word;

	return "refused";
}

/* Deletes the asked records of asks pushed out of the queue. */
static void
fetch_clear_dropped(
	struct mail_fetch *fetch)
{
	char key[MB_KEY_ROOM];
	char word[33];
	struct ol_batch *batch;
	unsigned state;
	int64_t opened;
	size_t count;
	int error;

	for (;;) {
		(void)pthread_mutex_lock(&fetch->lock);
		count = fetch->dropped_count;
		if (count > 0U) {
			memcpy(key, fetch->dropped[count - 1U], sizeof(key));
			fetch->dropped_count--;
		}
		(void)pthread_mutex_unlock(&fetch->lock);
		if (count == 0U)
			return;

		error = mb_body_state_read(fetch->db, key, &state, word, &opened);
		if (error != 0 || state != MB_BODY_ASKED)
			continue;
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0)
			continue;
		error = mb_body_state_put(batch, key, MB_BODY_NOT_ASKED, NULL, 0);
		if (error == 0)
			(void)ol_db_commit(fetch->db, batch);
		ol_batch_free(batch);
	}
}

/* What the thread does once: half-written files and unfinished records of the last run. */
static void
fetch_start(
	struct mail_fetch *fetch)
{
	fetch_start_files(fetch);
	fetch_start_records(fetch);
	fetch_start_search(fetch);
}

/* Removes the .new files and counts what the bodies take. */
static void
fetch_start_files(
	struct mail_fetch *fetch)
{
	char root[FETCH_PATH_ROOM];
	char directory[FETCH_PATH_ROOM];
	char path[FETCH_PATH_ROOM];
	struct dirent *entry;
	struct dirent *file;
	DIR *bodies;
	DIR *part;
	size_t length;
	int written;
	int compare;

	(void)snprintf(root, sizeof(root), "%s/body", fetch->directory);
	bodies = opendir(root);
	if (bodies == NULL)
		return;
	for (;;) {
		entry = readdir(bodies);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		written = snprintf(directory, sizeof(directory), "%s/%s", root, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(directory))
			continue;
		part = opendir(directory);
		if (part == NULL)
			continue;
		for (;;) {
			file = readdir(part);
			if (file == NULL)
				break;
			if (file->d_name[0] == '.')
				continue;
			written = snprintf(path, sizeof(path), "%s/%s", directory, file->d_name);
			if (written < 0 || (size_t)written >= sizeof(path))
				continue;
			length = strlen(path);
			compare = 1;
			if (length > 4U)
				compare = strcmp(path + length - 4U, ".new");
			if (compare == 0)
				(void)unlink(path);
			else
				fetch->body_bytes += fetch_file_size(path);
		}
		(void)closedir(part);
	}
	(void)closedir(bodies);
}

/*
 * Settles the asked records left: a file there makes it there, a recent ask is
 * queued again, an old one is forgotten.
 */
static void
fetch_start_records(
	struct mail_fetch *fetch)
{
	char mark[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char path[FETCH_PATH_ROOM];
	char word[33];
	const char *key;
	const char *after;
	struct stat information;
	unsigned state;
	int64_t opened;
	int64_t now;
	int status;
	int error;

	now = (int64_t)time(NULL);
	after = NULL;
	for (;;) {
		error = ol_db_next(fetch->db, FETCH_BODY_PREFIX, after, mark, sizeof(mark));
		if (error != 0)
			break;
		memcpy(previous, mark, sizeof(previous));
		after = previous;
		key = mark + strlen(FETCH_BODY_PREFIX);

		error = mb_body_state_read(fetch->db, key, &state, word, &opened);
		if (error != 0 || state != MB_BODY_ASKED)
			continue;
		error = mb_body_path(fetch->directory, key, MB_BODY_WHOLE, path, sizeof(path));
		if (error != 0)
			continue;
		status = stat(path, &information);
		if (status == 0) {
			fetch_record(fetch, key, key, MB_BODY_THERE, "", opened);
		} else if (now - opened < FETCH_STALE_S) {
			(void)pthread_mutex_lock(&fetch->lock);
			fetch_queue_put(fetch, key, 0U, 0);
			(void)pthread_mutex_unlock(&fetch->lock);
		} else {
			fetch_record(fetch, key, key, MB_BODY_NOT_ASKED, "", 0);
		}
	}
}

/* A search the last run left unfinished ends as one that could not reach the service. */
static void
fetch_start_search(
	struct mail_fetch *fetch)
{
	struct mb_found found;
	struct ol_batch *batch;
	char *word;
	int error;

	memset(&found, 0, sizeof(found));
	error = mb_found_read(fetch->db, &found);
	if (error != 0 || found.text == NULL || found.done) {
		mb_found_clear(&found);
		return;
	}
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0) {
		word = found.word;
		found.done = 1;
		found.word = "offline";
		fetch_search_done(fetch, batch, &found);
		found.word = word;
	}
	mb_found_clear(&found);
}

/* Reads one message ahead; a round's list runs until it ends or one does not come. */
static void
fetch_serve_ahead(
	struct mail_fetch *fetch)
{
	struct ol_cancel *cancel;
	enum fetch_result result;
	const char *key;
	int64_t not_before;
	char word[33];
	unsigned state;
	int64_t opened;
	int stale;
	int gone;
	int error;

	(void)pthread_mutex_lock(&fetch->lock);
	stale = fetch->ahead_stale;
	fetch->ahead_stale = 0;
	(void)pthread_mutex_unlock(&fetch->lock);
	if (stale)
		fetch_ahead_make(fetch);

	/* Nothing left, or the bodies take their most already. */
	fetch_freed_apply(fetch);
	if (fetch->ahead_at >= fetch->ahead_count || fetch->body_bytes >= MAIL_FETCH_BODY_LOW) {
		(void)pthread_mutex_lock(&fetch->lock);
		if (fetch->ahead_stale == 0)
			fetch->ahead_on = 0;
		(void)pthread_mutex_unlock(&fetch->lock);
		return;
	}

	/* One the user asked for since, or that came meanwhile, is passed over. */
	key = fetch->ahead[fetch->ahead_at].key;
	fetch->ahead_at++;
	error = mb_body_state_read(fetch->db, key, &state, word, &opened);
	if (error != 0 || state == MB_BODY_THERE || state == MB_BODY_FAILED || (state == MB_BODY_ASKED && opened != 0))
		return;

	cancel = fetch_cancel_begin(fetch, 0);
	if (cancel == NULL)
		return;
	not_before = 0;
	result = fetch_body(fetch, key, 1, cancel, &not_before);
	fetch_cancel_end(fetch, cancel);

	/* One that did not come, but for being gone, stops it until the next round. */
	error = mb_body_state_read(fetch->db, key, &state, word, &opened);
	gone = 0;
	if (error == 0)
		gone = strcmp(word, "gone") == 0;
	if (result == FETCH_SETTLED && error == 0 && (state == MB_BODY_THERE || gone))
		return;

	(void)pthread_mutex_lock(&fetch->lock);
	fetch->ahead_on = 0;
	(void)pthread_mutex_unlock(&fetch->lock);
}

/* The newest messages of the inbox, without those that carry a file. */
static void
fetch_ahead_make(
	struct mail_fetch *fetch)
{
	char prefix[MB_STREAM_ROOM + 4];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	struct mb_folder *folders;
	struct mb_item item;
	const char *after;
	void *value;
	size_t folder_count;
	size_t length;
	size_t at;
	size_t kept;
	int gone;
	int error;

	fetch->ahead_count = 0U;
	fetch->ahead_at = 0U;
	if (fetch->ahead == NULL)
		fetch->ahead = calloc(MAIL_FETCH_AHEAD_MOST, sizeof(*fetch->ahead));
	if (fetch->ahead == NULL)
		return;

	/* The inbox. */
	folders = NULL;
	folder_count = 0U;
	error = mb_folders_read(fetch->db, &folders, &folder_count);
	if (error != 0)
		return;
	prefix[0] = '\0';
	for (at = 0U; at < folder_count; at++) {
		if (folders[at].role == MB_ROLE_INBOX)
			(void)snprintf(prefix, sizeof(prefix), "i/%s/", folders[at].stream);
	}
	mb_folders_free(folders, folder_count);
	if (prefix[0] == '\0')
		return;

	/* Its newest messages. */
	after = NULL;
	for (;;) {
		error = ol_db_next(fetch->db, prefix, after, key, sizeof(key));
		if (error != 0)
			break;
		memcpy(previous, key, sizeof(previous));
		after = previous;
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(fetch->db, key, &value, &length, &gone);
		if (error != 0)
			continue;
		mb_item_init(&item);
		error = EINVAL;
		if (gone == 0)
			error = mb_item_read(value, length, &item);
		free(value);
		if (error == 0)
			fetch_ahead_add(fetch, key, item.date, item.file);
		mb_item_clear(&item);
	}

	/* A file makes a message too big to read ahead. */
	kept = 0U;
	for (at = 0U; at < fetch->ahead_count; at++) {
		if (fetch->ahead[at].file)
			continue;
		fetch->ahead[kept] = fetch->ahead[at];
		kept++;
	}
	fetch->ahead_count = kept;
}

/* Keeps a message among the newest, newest first. */
static void
fetch_ahead_add(
	struct mail_fetch *fetch,
	const char *key,
	int64_t date,
	int file)
{
	size_t at;
	size_t moved;
	size_t length;

	/* A key longer than a message's is none. */
	length = strlen(key);
	if (length >= MB_KEY_ROOM)
		return;

	/* Where it goes; one older than a full list is left out. */
	at = fetch->ahead_count;
	while (at > 0U && fetch->ahead[at - 1U].date < date)
		at--;
	if (at == MAIL_FETCH_AHEAD_MOST)
		return;
	if (fetch->ahead_count < MAIL_FETCH_AHEAD_MOST)
		fetch->ahead_count++;
	for (moved = fetch->ahead_count - 1U; moved > at; moved--)
		fetch->ahead[moved] = fetch->ahead[moved - 1U];
	memcpy(fetch->ahead[at].key, key, length + 1U);
	fetch->ahead[at].date = date;
	fetch->ahead[at].file = file;
}

/*
 * Drops the bodies opened longest ago, records first, until the files take no
 * more than the low mark; keep, the one just fetched, stays.
 */
static void
fetch_trim(
	struct mail_fetch *fetch,
	const char *keep)
{
	char mark[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char path[FETCH_PATH_ROOM];
	char word[33];
	const char *key;
	const char *after;
	struct fetch_old *old;
	struct fetch_old *grown;
	struct ol_batch *batch;
	unsigned state;
	int64_t opened;
	uint64_t size;
	size_t length;
	size_t count;
	size_t room;
	size_t at;
	unsigned what;
	int compare;
	int status;
	int error;

	/* Every body there is, but the one to keep. */
	old = NULL;
	count = 0U;
	room = 0U;
	after = NULL;
	for (;;) {
		error = ol_db_next(fetch->db, FETCH_BODY_PREFIX, after, mark, sizeof(mark));
		if (error != 0)
			break;
		memcpy(previous, mark, sizeof(previous));
		after = previous;
		key = mark + strlen(FETCH_BODY_PREFIX);
		compare = strcmp(key, keep);
		length = strlen(key);
		if (compare == 0 || length >= MB_KEY_ROOM)
			continue;
		error = mb_body_state_read(fetch->db, key, &state, word, &opened);
		if (error != 0 || state != MB_BODY_THERE)
			continue;
		if (count == room) {
			grown = realloc(old, (room * 2U + 64U) * sizeof(*old));
			if (grown == NULL)
				break;
			old = grown;
			room = room * 2U + 64U;
		}
		memcpy(old[count].key, key, length + 1U);
		old[count].opened = opened;
		count++;
	}
	if (count > 1U)
		qsort(old, count, sizeof(*old), fetch_old_compare);

	/* The oldest go: the record, then the files. */
	for (at = 0U; at < count && fetch->body_bytes > MAIL_FETCH_BODY_LOW; at++) {
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0)
			break;
		error = mb_body_state_put(batch, old[at].key, MB_BODY_NOT_ASKED, NULL, 0);
		if (error == 0)
			error = ol_db_commit(fetch->db, batch);
		ol_batch_free(batch);
		if (error != 0)
			break;
		for (what = MB_BODY_WHOLE; what <= MB_BODY_WORDS; what++) {
			error = mb_body_path(fetch->directory, old[at].key, what, path, sizeof(path));
			if (error != 0)
				continue;
			size = fetch_file_size(path);
			status = unlink(path);
			if (status == 0)
				fetch->body_bytes -= size;
		}
	}
	free(old);
}

/* Orders bodies from the one opened longest ago. */
static int
fetch_old_compare(
	const void *left,
	const void *right)
{
	const struct fetch_old *first;
	const struct fetch_old *second;

	first = left;
	second = right;
	if (first->opened < second->opened)
		return -1;
	if (first->opened > second->opened)
		return 1;

	return 0;
}

/* The size of a file; 0 when it is not there. */
static uint64_t
fetch_file_size(
	const char *path)
{
	struct stat information;
	int status;

	status = stat(path, &information);
	if (status != 0 || information.st_size < 0)
		return 0U;

	return (uint64_t)information.st_size;
}

/* Takes what others removed from body/ off the bytes its files take. */
static void
fetch_freed_apply(
	struct mail_fetch *fetch)
{
	uint64_t freed;

	mail_fetch_bodies_hold(fetch);
	freed = fetch->freed;
	fetch->freed = 0U;
	mail_fetch_bodies_release(fetch, 0U);

	if (freed >= fetch->body_bytes) {
		fetch->body_bytes = 0U;
		return;
	}
	fetch->body_bytes -= freed;
}
