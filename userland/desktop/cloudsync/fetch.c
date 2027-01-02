/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The transfers of one account (fetch.h).
 *
 * Three threads take one chunk at a time of one content; a content has at most
 * one transfer at once.  The first thread works only for programs that wait;
 * the others also for whole files the user asked for and for reading ahead.
 * A chunk is at most 8 MiB on unit boundaries.  A program that reads on from
 * where the last request or chunk ended gets the next chunk read ahead.
 *
 * Many files asked for at once (cl_fetch_ask) wait in a queue; a thread of its
 * own starts the next one while few are being fetched, so that only a few are
 * open at a time.
 *
 * A file the user asked for that no program has open is a content of its own
 * (a job) that the kernel does not know, written with pwrite; an OPEN of it
 * takes the job over, and a RELEASE of a content that the user asked for
 * turns it into a job.  Between chunks the bytes present from the start of the
 * file are hashed, so that the last chunk need not wait for a long hash.
 *
 * The last chunk a file still lacks is never handed over before the whole
 * file (the parts already there and that chunk) has the hash of the version the
 * content was opened as; a program that reads the whole file therefore gets
 * the bytes of one version, or an error.  A version without a hash is checked
 * by asking the service once more.
 *
 * Every line a call is made on carries a cancel of its own, so that a release,
 * a stall (a watchdog thread; a minute without a byte) or the closing of the
 * account ends a transfer.  All state is guarded by mount->lock; no lock is
 * held over the network, a hash, userfs_fill or a done callback.
 */

#include "userland/desktop/cloudsync/fetch.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/tls.h"

#define FETCH_THREADS		3
#define FETCH_CHUNK_UNITS	128U			/* 8 MiB */
#define FETCH_FIRST_UNITS	16U			/* 1 MiB: the most before the speed of the line is known */
#define FETCH_CHUNK_MS		20000LL			/* how long a chunk a program waits for may take; the kernel gives a read up after 60 s without one */
#define FETCH_CHECK_MS		60000LL			/* how long a look at the item counts */
#define FETCH_STALL_MS		59000LL			/* a transfer without a byte for longer is cancelled; below OL_HTTP_IDLE_MS, whose end holds up every call of the account */
#define FETCH_RECORD_BYTES	(64ULL * 1024ULL * 1024ULL)	/* how often the present parts are recorded */
#define FETCH_READ_BYTES	65536U			/* the pieces a file is read in for its hash */
#define FETCH_HASH_STEP		(1024ULL * 1024ULL)	/* hashed between looks at whether to stop */
#define FETCH_ASKED_REST_MS	30000LL			/* after there was no room for one more file asked for */
#define FETCH_ASKED_FIRST	64U			/* the queue's first room */

/*
 * One request that waits for units of a content.
 */
struct cl_fetch_want {
	uint64_t number;		/* the order they came in */
	uint64_t first;			/* units, last not in it */
	uint64_t last;
	uint64_t offset;		/* bytes, as asked */
	uint64_t length;
	void (*done)(void *context, int error);
	void *context;
	int error;			/* what done is told */
	int whole;			/* the user asked for the whole file; no program waits */
	struct cl_fetch_want *next;
};

/*
 * fetch.c's own state of one content; it lives as long as the content.
 */
struct cl_fetch_state {
	struct cl_fetch_want *wants;	/* waiting, the earliest first */
	struct cl_item item;		/* as the service last told it */
	char *looked;			/* the object item was read for */
	int have_item;
	int64_t checked;		/* when item was read (monotonic ms) */
	uint64_t unrecorded;		/* bytes added since cl_store_filled */
	int advanced;			/* parts were added that the store may not know of */
	struct cl_digest *digest;	/* of the first hashed bytes, or NULL */
	uint64_t hashed;
	int wanted;			/* a program has asked before */
	uint64_t want_end;		/* the byte after the last request of a program */
	uint64_t brought_end;		/* the byte after the last chunk */
	int sequential;			/* the last request went on from one of them */
	uint64_t ahead;			/* the unit to read ahead from, or 0 */
	int adopting;			/* an OPEN is taking the content over */
};

/*
 * One transfer thread and what it is at work on.
 */
struct fetch_worker {
	struct cl_fetch *fetch;
	pthread_t thread;
	struct cl_line line;		/* the session and connection of this thread */
	struct cl_open *open;		/* what it works on, or NULL */
	struct ol_cancel *cancel;	/* of the call running now, or NULL */
	int64_t progress;		/* when bytes last came (monotonic ms) */
	int stalled;
	int number;
};

/*
 * The threads of one account.
 */
struct cl_fetch {
	struct cl_mount *mount;
	struct fetch_worker workers[FETCH_THREADS];
	pthread_t watchdog;
	pthread_cond_t work;		/* broadcast when a want comes or goes; counts on the monotonic clock */
	uint64_t next_want;
	uint64_t chunk_units;		/* the most units a program waits for at once, by how fast the last ones came */
	int closing;
	int started;			/* how many threads run */
	int watching;

	/* The files asked for that wait; all under mount->lock. */
	struct cl_fetch_ask *asked;	/* the ones waiting are [asked_at, asked_at + asked_count), the earliest first */
	size_t asked_at;
	size_t asked_count;
	size_t asked_room;
	int (*begin)(void *context, struct cl_fetch *fetch, const char *object);
	char account[33];		/* what begin is given */
	uint64_t asked_bytes;		/* the sizes of the ones waiting, together */
	int beginning;			/* 1 while one taken off the queue is being begun */
	uint64_t beginning_bytes;	/* its size */
	uint64_t begun;			/* counts the files begin was done with (cl_fetch_settle) */
	uint64_t came;			/* files asked for that came since none waited */
	uint64_t came_bytes;		/* their sizes */
	int held;			/* none begins */
	int64_t rest_until;		/* none begins before this (monotonic ms) */
	uint64_t taken_back;		/* counts cl_fetch_unask: one taken off is not put back */
	pthread_t feeder;
	int feeding;
};

/*
 * Where a chunk goes and what of the content it is; copied under mount->lock.
 */
struct fetch_chunk {
	uint64_t first;			/* units */
	uint64_t last;
	uint64_t offset;		/* bytes */
	uint64_t length;
	uint64_t size;			/* of the file */
	uint64_t content;		/* 0: not in the kernel, written with pwrite */
	int final;			/* nothing else is missing */
	int ahead;			/* read ahead: nobody waits for it */
	int source;
	int descriptor;
	char *object;
	char *version;
};

/*
 * The bytes a transfer receives.
 */
struct fetch_sink {
	struct fetch_worker *worker;
	unsigned char *bytes;
	uint64_t offset;		/* of the first byte */
	uint64_t length;		/* wanted */
	uint64_t received;
	int broken;			/* bytes came out of order or too many */
};

static void *fetch_thread(void *argument);
static void *fetch_watch(void *argument);
static void *fetch_feed(void *argument);
static void fetch_nap_locked(struct cl_fetch *fetch);
static int fetch_ask_append_locked(struct cl_fetch *fetch, const struct cl_fetch_ask *asks, size_t count);
static int fetch_node_compare(const void *left, const void *right);
static struct cl_open *fetch_pick_locked(struct cl_fetch *fetch, int number);
static int fetch_free_locked(const struct cl_open *open_content);
static struct cl_fetch_want *fetch_first_locked(const struct cl_open *open_content, int whole);
static int fetch_queue_locked(struct cl_fetch *fetch, struct cl_open *open_content, uint64_t offset, uint64_t length, int whole, void (*done)(void *context, int error), void *context);
static struct cl_fetch_want *fetch_take_locked(struct cl_open *open_content, int error);
static void fetch_count_locked(const struct cl_open *list, struct cl_fetch_batch *batch);
static uint64_t fetch_here_locked(const struct cl_open *open_content, uint64_t length);
static size_t fetch_rows_locked(const struct cl_open *list, struct cl_fetch_row *rows);
static int fetch_row_compare(const void *left, const void *right);
static int fetch_units_present(const struct cl_open *open_content, uint64_t first, uint64_t last);
static void fetch_present(struct cl_mount *mount, const struct cl_open *open_content, const struct cl_fetch_want *want);
static int fetch_step(struct fetch_worker *worker, struct cl_open *open_content, int *ahead);
static void fetch_brought(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk);
static void fetch_hash_ahead(struct fetch_worker *worker, struct cl_open *open_content);
static int fetch_hash_stop(struct fetch_worker *worker, const struct cl_open *open_content);
static uint64_t fetch_units(uint64_t size);
static int fetch_chunk_begin(struct fetch_worker *worker, struct cl_open *open_content, struct fetch_chunk *chunk);
static void fetch_chunk_end(struct fetch_chunk *chunk);
static int fetch_from_source(const struct fetch_chunk *chunk, unsigned char *bytes);
static int fetch_look(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk);
static int fetch_read(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, unsigned char *bytes);
static void fetch_learn(struct fetch_worker *worker, const struct fetch_chunk *chunk, int64_t begun);
static int fetch_sink_bytes(void *context, uint64_t offset, const void *bytes, size_t length);
static int fetch_verify(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, const unsigned char *bytes, char sha256[65]);
static int fetch_hash_file(struct cl_digest *digest, int descriptor, uint64_t from, uint64_t to);
static void fetch_distrust(struct fetch_worker *worker, struct cl_open *open_content);
static int fetch_fill(struct fetch_worker *worker, const struct cl_open *open_content, const struct fetch_chunk *chunk, const unsigned char *bytes);
static int fetch_deliver(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, const unsigned char *bytes, const char *sha256);
static void fetch_record(struct fetch_worker *worker, struct cl_open *open_content, int every);
static int fetch_line_begin(struct fetch_worker *worker, struct cl_line *line);
static void fetch_heard(void *context, uint64_t done, uint64_t total);
static int fetch_line_end(struct fetch_worker *worker);
static int fetch_outcome_error(const struct ol_outcome *outcome, int stalled);
static void fetch_tell(const char *step, const struct ol_outcome *outcome);
static void fetch_note(struct cl_fetch *fetch, uint64_t node, int error);

/*
 * Starts the transfer threads of an account.
 */
int
cl_fetch_open(
	const struct cl_fetch_options *options,
	struct cl_fetch **fetch)
{
	struct cl_fetch *made;
	pthread_condattr_t clock;
	int index;
	int error;

	/* Refuses missing arguments. */
	if (fetch == NULL)
		return EINVAL;
	*fetch = NULL;
	if (options == NULL || options->mount == NULL)
		return EINVAL;

	/* Allocates the fetcher. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->mount = options->mount;
	made->next_want = 1U;
	made->chunk_units = FETCH_FIRST_UNITS;

	/* The threads wait on the monotonic clock. */
	error = pthread_condattr_init(&clock);
	if (error == 0) {
		error = pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
		if (error == 0)
			error = pthread_cond_init(&made->work, &clock);
		(void)pthread_condattr_destroy(&clock);
	}
	if (error != 0) {
		free(made);
		return error;
	}

	/* Starts the transfer threads, each with its own line. */
	for (index = 0; index < FETCH_THREADS && error == 0; index++) {
		made->workers[index].fetch = made;
		made->workers[index].line = options->lines[index];
		made->workers[index].number = index;
		error = pthread_create(&made->workers[index].thread, NULL, fetch_thread, &made->workers[index]);
		if (error == 0)
			made->started++;
	}

	/* Starts the thread that cancels stalled transfers. */
	if (error == 0) {
		error = pthread_create(&made->watchdog, NULL, fetch_watch, made);
		if (error == 0)
			made->watching = 1;
	}

	/* Starts the thread that starts the files asked for. */
	if (error == 0) {
		error = pthread_create(&made->feeder, NULL, fetch_feed, made);
		if (error == 0)
			made->feeding = 1;
	}
	if (error != 0) {
		cl_fetch_close(made);
		return error;
	}
	*fetch = made;

	/* Succeeded: the fetcher takes wants. */
	return 0;
}

/*
 * Cancels every transfer, joins the threads, and ends every wait with
 * ECANCELED.  Call it after the serving threads have returned.
 */
void
cl_fetch_close(
	struct cl_fetch *fetch)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	struct cl_fetch_want *wants;
	int index;

	/* Nothing to close. */
	if (fetch == NULL)
		return;
	mount = fetch->mount;

	/* Tells every thread to stop, ending what it transfers. */
	(void)pthread_mutex_lock(&mount->lock);

	fetch->closing = 1;
	for (index = 0; index < FETCH_THREADS; index++) {
		if (fetch->workers[index].cancel != NULL)
			ol_cancel_set(fetch->workers[index].cancel);
	}
	(void)pthread_cond_broadcast(&fetch->work);

	(void)pthread_mutex_unlock(&mount->lock);

	/* Waits for them. */
	for (index = 0; index < fetch->started; index++)
		(void)pthread_join(fetch->workers[index].thread, NULL);
	if (fetch->watching != 0)
		(void)pthread_join(fetch->watchdog, NULL);
	if (fetch->feeding != 0)
		(void)pthread_join(fetch->feeder, NULL);

	/* Whatever still waits is told it was cancelled. */
	for (;;) {
		(void)pthread_mutex_lock(&mount->lock);

		wants = NULL;
		for (open_content = mount->opens; open_content != NULL && wants == NULL; open_content = open_content->next)
			wants = fetch_take_locked(open_content, ECANCELED);
		for (open_content = mount->jobs; open_content != NULL && wants == NULL; open_content = open_content->next)
			wants = fetch_take_locked(open_content, ECANCELED);
		if (mount->fetch == fetch)
			mount->fetch = NULL;

		(void)pthread_mutex_unlock(&mount->lock);

		if (wants == NULL)
			break;
		cl_fetch_fail(wants, ECANCELED);
	}

	/* The jobs no thread works on any more are finished. */
	for (;;) {
		(void)pthread_mutex_lock(&mount->lock);

		open_content = mount->jobs;
		if (open_content != NULL)
			open_content->released = 1;

		(void)pthread_mutex_unlock(&mount->lock);

		if (open_content == NULL)
			break;
		cl_mount_content_finish(mount, open_content);
	}

	/* The files asked for that never began are dropped. */
	(void)pthread_cond_destroy(&fetch->work);
	free(fetch->asked);
	free(fetch);
}

/*
 * Asks for the units of an open content that cover length bytes from offset.
 */
int
cl_fetch_want(
	struct cl_fetch *fetch,
	struct cl_open *open,
	uint64_t offset,
	uint64_t length,
	void (*done)(void *context, int error),
	void *context)
{
	struct cl_mount *mount;
	int error;

	/* Refuses missing arguments. */
	if (fetch == NULL || open == NULL || done == NULL)
		return EINVAL;
	mount = fetch->mount;

	/* Queues the want under the lock. */
	(void)pthread_mutex_lock(&mount->lock);

	error = cl_fetch_want_locked(fetch, open, offset, length, done, context);

	(void)pthread_mutex_unlock(&mount->lock);

	if (error != 0)
		return error;

	/* Succeeded: done will be called. */
	return 0;
}

/*
 * cl_fetch_want for a caller that holds mount->lock.  A request that goes on
 * from the last one, or from the end of what was brought, is sequential
 * reading.
 */
int
cl_fetch_want_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content,
	uint64_t offset,
	uint64_t length,
	void (*done)(void *context, int error),
	void *context)
{
	struct cl_fetch_state *state;
	int error;

	/* A request lies within the file. */
	if (length == 0U || offset >= open_content->size || length > open_content->size - offset)
		return EINVAL;
	error = fetch_queue_locked(fetch, open_content, offset, length, 0, done, context);
	if (error != 0)
		return error;

	/* Remembers where the reading has come to. */
	state = open_content->fetching;
	if (state->wanted != 0 && (offset == state->want_end || offset == state->brought_end))
		state->sequential = 1;
	state->wanted = 1;
	state->want_end = offset + length;

	/* Succeeded: a thread calls done. */
	return 0;
}

/*
 * Asks for the whole of a content, for the user.  Called with mount->lock
 * held.
 */
int
cl_fetch_whole_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content,
	void (*done)(void *context, int error),
	void *context)
{
	int error;

	error = fetch_queue_locked(fetch, open_content, 0U, open_content->size, 1, done, context);
	if (error != 0)
		return error;

	/* Succeeded: a thread calls done. */
	return 0;
}

/*
 * The user asked for a file: every byte of the object's current version is
 * brought into the store's copy.
 */
int
cl_fetch_whole(
	struct cl_fetch *fetch,
	const char *object,
	void (*done)(void *context, int error),
	void *context)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	struct cl_open *job;
	struct cl_seen seen;
	uint64_t node;
	int error;

	/* Refuses missing arguments. */
	if (fetch == NULL || object == NULL || done == NULL)
		return EINVAL;
	mount = fetch->mount;

	/* No OPEN chooses a file while this one does. */
	(void)pthread_mutex_lock(&mount->choosing);

	/* The object's number in the tree. */
	cl_account_lock(mount->account);
	error = cl_tree_get(mount->account->tree, object, &seen);
	node = 0U;
	if (error == 0)
		node = seen.node;
	cl_account_unlock(mount->account);
	if (error != 0) {
		(void)pthread_mutex_unlock(&mount->choosing);
		return error;
	}

	/* A content of it that is there takes the want; one leaving is waited for. */
	(void)pthread_mutex_lock(&mount->lock);

	open_content = cl_mount_content_of_node_locked(mount, node);
	while (open_content != NULL && open_content->released != 0) {
		(void)pthread_cond_wait(&mount->left, &mount->lock);
		open_content = cl_mount_content_of_node_locked(mount, node);
	}
	if (open_content != NULL) {
		error = cl_fetch_whole_locked(fetch, open_content, done, context);
		(void)pthread_mutex_unlock(&mount->lock);
		(void)pthread_mutex_unlock(&mount->choosing);
		return error;
	}

	(void)pthread_mutex_unlock(&mount->lock);

	/* Else a job: a content the kernel does not know. */
	job = NULL;
	error = cl_mount_content_prepare(mount, node, &job);
	if (error != 0) {
		(void)pthread_mutex_unlock(&mount->choosing);
		return error;
	}

	(void)pthread_mutex_lock(&mount->lock);

	error = cl_fetch_whole_locked(fetch, job, done, context);
	if (error == 0) {
		job->next = mount->jobs;
		mount->jobs = job;
	} else {
		job->released = 1;
	}

	(void)pthread_mutex_unlock(&mount->lock);
	(void)pthread_mutex_unlock(&mount->choosing);

	if (error != 0) {
		cl_mount_content_finish(mount, job);
		return error;
	}

	/* Succeeded: done is called when every byte is there. */
	return 0;
}

/*
 * Queues files to be fetched whole.  begin is called for each in turn, on a
 * thread of fetch, and asks cl_fetch_whole for it; a file that waits already
 * is not queued again.  Nothing is queued when memory is short.
 */
int
cl_fetch_ask(
	struct cl_fetch *fetch,
	const struct cl_fetch_ask *asks,
	size_t count,
	int (*begin)(void *context, struct cl_fetch *fetch, const char *object),
	const char *account)
{
	struct cl_mount *mount;
	int error;

	/* Refuses missing arguments. */
	if (fetch == NULL || begin == NULL || account == NULL)
		return EINVAL;
	if (count == 0U)
		return 0;
	if (asks == NULL)
		return EINVAL;
	mount = fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	/* A closing fetcher takes no more. */
	error = ECANCELED;
	if (fetch->closing == 0)
		error = fetch_ask_append_locked(fetch, asks, count);
	if (error == 0) {
		fetch->begin = begin;
		(void)snprintf(fetch->account, sizeof(fetch->account), "%s", account);
		(void)pthread_cond_broadcast(&fetch->work);
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (error != 0)
		return error;

	/* Succeeded: they wait. */
	return 0;
}

/*
 * Takes files off the queue: the ones of the count nodes, or every one when
 * nodes is NULL.  What began already goes on.
 */
void
cl_fetch_unask(
	struct cl_fetch *fetch,
	const uint64_t *nodes,
	size_t count)
{
	struct cl_mount *mount;
	struct cl_fetch_ask *item;
	uint64_t *sorted;
	void *found;
	size_t each;
	size_t kept;
	size_t at;

	/* Nothing to take off. */
	if (fetch == NULL)
		return;
	mount = fetch->mount;

	/* The nodes in order, to be looked up; without memory each is looked for in turn. */
	sorted = NULL;
	if (nodes != NULL && count != 0U && count <= SIZE_MAX / sizeof(*sorted))
		sorted = malloc(count * sizeof(*sorted));
	if (sorted != NULL) {
		memcpy(sorted, nodes, count * sizeof(*sorted));
		qsort(sorted, count, sizeof(*sorted), fetch_node_compare);
	}

	(void)pthread_mutex_lock(&mount->lock);

	/* The others move to the front of the queue, in their order, and their sizes are summed again. */
	fetch->taken_back++;
	fetch->asked_bytes = 0U;
	kept = 0U;
	for (at = 0U; at < fetch->asked_count && nodes != NULL; at++) {
		item = &fetch->asked[fetch->asked_at + at];
		found = NULL;
		if (sorted != NULL)
			found = bsearch(&item->node, sorted, count, sizeof(*sorted), fetch_node_compare);
		for (each = 0U; sorted == NULL && each < count && found == NULL; each++) {
			if (nodes[each] == item->node)
				found = item;
		}
		if (found != NULL)
			continue;
		fetch->asked_bytes += item->size;
		fetch->asked[fetch->asked_at + kept] = *item;
		kept++;
	}
	fetch->asked_count = kept;

	(void)pthread_mutex_unlock(&mount->lock);

	free(sorted);
}

/*
 * Holds the queue (held 1), or lets it go on (held 0).  What began already
 * goes on either way.
 */
void
cl_fetch_hold(
	struct cl_fetch *fetch,
	int held)
{
	struct cl_mount *mount;

	/* Without a fetcher there is no queue. */
	if (fetch == NULL)
		return;
	mount = fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	/* Wakes the feeder only for a change. */
	if (fetch->held != (held != 0)) {
		fetch->held = held != 0;
		(void)pthread_cond_broadcast(&fetch->work);
	}

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Lets no file of the queue begin for a while, as when there is no network.
 * A longer rest under way stays.
 */
void
cl_fetch_rest(
	struct cl_fetch *fetch,
	int64_t milliseconds)
{
	struct cl_mount *mount;
	int64_t until;

	/* Without a fetcher there is no queue. */
	if (fetch == NULL)
		return;
	mount = fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	until = cl_account_mono_now(mount->account) + milliseconds;
	if (until > fetch->rest_until)
		fetch->rest_until = until;

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Waits until the file that is being begun now has its want, so that its job is
 * there to be stopped.  Files taken off the queue later are not waited for.
 * Called with nothing held, and never on a thread of fetch.
 */
void
cl_fetch_settle(
	struct cl_fetch *fetch)
{
	struct cl_mount *mount;
	uint64_t begun;

	/* Without a fetcher nothing is being begun. */
	if (fetch == NULL)
		return;
	mount = fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	/* The one under way now is done once the count has moved on. */
	begun = fetch->begun;
	while (fetch->beginning != 0 && fetch->begun == begun)
		(void)pthread_cond_wait(&fetch->work, &mount->lock);

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * A content is released.  One the user asked for goes on: its programs' wants
 * are taken from it and *job is set, for the caller to make it a job.  Any
 * other loses every want and its transfer is cancelled.  Called with
 * mount->lock held; the caller fails the returned wants without it.
 */
struct cl_fetch_want *
cl_fetch_release_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content,
	int *job)
{
	struct cl_fetch_state *state;
	struct cl_fetch_want *wants;
	struct cl_fetch_want *want;
	struct cl_fetch_want **link;
	int index;

	*job = 0;
	state = open_content->fetching;

	/* A whole file asked for outlives the program's open. */
	want = NULL;
	if (state != NULL)
		want = fetch_first_locked(open_content, 1);
	if (fetch != NULL && fetch->closing == 0 && open_content->unsound == 0 && want != NULL) {
		wants = NULL;
		link = &state->wants;
		while (*link != NULL) {
			want = *link;
			if (want->whole != 0) {
				link = &want->next;
				continue;
			}
			*link = want->next;
			want->next = wants;
			wants = want;
		}
		state->ahead = 0U;
		state->sequential = 0;
		(void)pthread_cond_broadcast(&fetch->work);
		*job = 1;
		return wants;
	}

	/* Stops what runs for the content now. */
	if (fetch != NULL) {
		for (index = 0; index < FETCH_THREADS; index++) {
			if (fetch->workers[index].open == open_content && fetch->workers[index].cancel != NULL)
				ol_cancel_set(fetch->workers[index].cancel);
		}
	}

	wants = fetch_take_locked(open_content, ECANCELED);
	return wants;
}

/*
 * An OPEN takes a job over: no thread picks it any more and its transfer is
 * cancelled.  Called with mount->lock held.
 */
void
cl_fetch_adopt_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content)
{
	int index;

	if (open_content->fetching != NULL)
		open_content->fetching->adopting = 1;
	if (fetch == NULL)
		return;
	for (index = 0; index < FETCH_THREADS; index++) {
		if (fetch->workers[index].open == open_content && fetch->workers[index].cancel != NULL)
			ol_cancel_set(fetch->workers[index].cancel);
	}
}

/* The content taken over is in a list again.  Called with mount->lock held. */
void
cl_fetch_adopted_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content)
{
	if (open_content->fetching != NULL)
		open_content->fetching->adopting = 0;
	if (fetch != NULL)
		(void)pthread_cond_broadcast(&fetch->work);
}

/* Reports 1 when someone waits for bytes of a content.  Called with mount->lock held. */
int
cl_fetch_waiting_locked(
	const struct cl_open *open_content)
{
	if (open_content->fetching == NULL)
		return 0;
	return open_content->fetching->wants != NULL ? 1 : 0;
}

/*
 * Calls done with error for each want of a list and frees it.
 */
void
cl_fetch_fail(
	struct cl_fetch_want *wants,
	int error)
{
	struct cl_fetch_want *want;

	/* One answer each. */
	while (wants != NULL) {
		want = wants;
		wants = want->next;
		want->done(want->context, error);
		free(want);
	}
}

/*
 * Reports 1 when parts were added to the content that the store may not know
 * of.  Called with mount->lock held.
 */
int
cl_fetch_advanced_locked(
	const struct cl_open *open_content)
{
	/* Without a state nothing was fetched. */
	if (open_content->fetching == NULL)
		return 0;
	return open_content->fetching->advanced;
}

/*
 * Frees fetch.c's state of a content that is being freed; wants still there
 * are told it was cancelled.
 */
void
cl_fetch_state_free(
	struct cl_open *open_content)
{
	struct cl_fetch_state *state;

	/* A content that was never fetched has no state. */
	state = open_content->fetching;
	if (state == NULL)
		return;
	open_content->fetching = NULL;
	cl_fetch_fail(state->wants, ECANCELED);
	cl_digest_free(state->digest);
	if (state->have_item != 0)
		cl_item_clear(&state->item);
	free(state->looked);
	free(state);
}

/*
 * Counts the files asked for with cl_fetch_whole: the ones that came since
 * none waited, and the ones that still wait, in the queue too.  Once none
 * waits the count starts over, and every number is 0.
 */
void
cl_fetch_batch(
	struct cl_fetch *fetch,
	struct cl_fetch_batch *batch)
{
	struct cl_fetch_batch waiting;
	struct cl_mount *mount;

	/* Without a fetcher there is no batch. */
	memset(batch, 0, sizeof(*batch));
	if (fetch == NULL)
		return;
	mount = fetch->mount;
	memset(&waiting, 0, sizeof(waiting));

	(void)pthread_mutex_lock(&mount->lock);

	/* The ones begun, each want walked; a failed or cancelled one is no longer there. */
	fetch_count_locked(mount->opens, &waiting);
	fetch_count_locked(mount->jobs, &waiting);

	/* The queue can be very long, so its sum is kept beside it; and the one being begun. */
	waiting.all += fetch->asked_count;
	waiting.total += fetch->asked_bytes;
	if (fetch->beginning != 0) {
		waiting.all++;
		waiting.total += fetch->beginning_bytes;
	}

	/* What came belongs to the batch only while something of it waits. */
	if (waiting.all == 0U) {
		fetch->came = 0U;
		fetch->came_bytes = 0U;
	} else {
		batch->files = fetch->came;
		batch->all = fetch->came + waiting.all;
		batch->done = fetch->came_bytes + waiting.done;
		batch->total = fetch->came_bytes + waiting.total;
	}

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Lists the files asked for whose fetch has begun, one row a file, the
 * earliest asked first.  The ones still in the queue have no row.
 */
int
cl_fetch_rows(
	struct cl_fetch *fetch,
	struct cl_fetch_row **rows,
	size_t *count)
{
	struct cl_mount *mount;
	struct cl_fetch_row *made;
	size_t found;

	/* Refuses missing arguments. */
	if (rows == NULL || count == NULL)
		return EINVAL;
	*rows = NULL;
	*count = 0U;

	/* Without a fetcher nothing is being fetched. */
	if (fetch == NULL)
		return 0;
	mount = fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	/* Counts them, then fills a list of that many while no one can change them. */
	found = fetch_rows_locked(mount->opens, NULL);
	found += fetch_rows_locked(mount->jobs, NULL);
	made = NULL;
	if (found != 0U)
		made = malloc(found * sizeof(*made));
	if (made != NULL) {
		found = fetch_rows_locked(mount->opens, made);
		found += fetch_rows_locked(mount->jobs, made + found);
	}

	(void)pthread_mutex_unlock(&mount->lock);

	/* Nothing is being fetched. */
	if (found == 0U)
		return 0;
	if (made == NULL)
		return ENOMEM;
	qsort(made, found, sizeof(*made), fetch_row_compare);
	*rows = made;
	*count = found;

	/* Succeeded: the caller owns the rows. */
	return 0;
}

/* Works on one chunk at a time until the fetcher closes. */
static void *
fetch_thread(
	void *argument)
{
	struct fetch_worker *worker;
	struct cl_fetch *fetch;
	struct cl_mount *mount;
	struct cl_open *open_content;
	struct cl_fetch_state *state;
	struct cl_fetch_want *finished;
	struct cl_fetch_want *want;
	struct cl_fetch_want **link;
	int released;
	int present;
	int ahead;
	int error;

	worker = argument;
	fetch = worker->fetch;
	mount = fetch->mount;
	(void)pthread_mutex_lock(&mount->lock);

	while (fetch->closing == 0) {
		/* The content to work on, if any is free. */
		open_content = fetch_pick_locked(fetch, worker->number);
		if (open_content == NULL) {
			(void)pthread_cond_wait(&fetch->work, &mount->lock);
			continue;
		}
		open_content->users++;
		worker->open = open_content;
		(void)pthread_mutex_unlock(&mount->lock);

		/* One chunk, or nothing to move when the parts are there. */
		ahead = 0;
		error = fetch_step(worker, open_content, &ahead);

		/*
		 * Takes off the wants that are answered now.  A failure of a
		 * content that is leaving, or being taken over, or of reading
		 * ahead, fails nobody.
		 */
		(void)pthread_mutex_lock(&mount->lock);
		worker->open = NULL;
		state = open_content->fetching;
		finished = NULL;
		if (error != 0) {
			if (error != ECANCELED && open_content->released == 0 && fetch->closing == 0 && state->adopting == 0 && ahead == 0)
				finished = fetch_take_locked(open_content, error);
		} else {
			link = &state->wants;
			while (*link != NULL) {
				want = *link;
				present = fetch_units_present(open_content, want->first, want->last);
				if (present == 0) {
					link = &want->next;
					continue;
				}
				*link = want->next;
				want->next = finished;
				finished = want;

				/* A file the user asked for has come: the batch counts it from here on. */
				if (want->whole != 0) {
					fetch->came++;
					fetch->came_bytes += want->length;
				}
			}
		}
		(void)pthread_mutex_unlock(&mount->lock);

		/* Tells each waiting one; the kernel is told of parts it did not know. */
		while (finished != NULL) {
			want = finished;
			finished = want->next;
			if (want->error == 0)
				fetch_present(mount, open_content, want);
			want->done(want->context, want->error);
			free(want);
		}

		/* Hashes on while nothing else is done with the content. */
		if (error == 0)
			fetch_hash_ahead(worker, open_content);

		/* A job nobody waits for is over; the last user lets a released one go. */
		(void)pthread_mutex_lock(&mount->lock);
		if (open_content->content == 0U && state->adopting == 0 && state->wants == NULL)
			open_content->released = 1;
		open_content->users--;
		released = open_content->released != 0 && open_content->users == 0U;
		(void)pthread_cond_broadcast(&fetch->work);
		(void)pthread_cond_broadcast(&mount->left);
		if (released != 0) {
			(void)pthread_mutex_unlock(&mount->lock);
			cl_mount_content_finish(mount, open_content);
			(void)pthread_mutex_lock(&mount->lock);

			/* A job left: the next file asked for may begin. */
			(void)pthread_cond_broadcast(&fetch->work);
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);
	return NULL;
}

/* Cancels the calls that have brought no byte for too long. */
static void *
fetch_watch(
	void *argument)
{
	struct cl_fetch *fetch;
	struct cl_mount *mount;
	struct fetch_worker *worker;
	int64_t now;
	int index;

	fetch = argument;
	mount = fetch->mount;
	(void)pthread_mutex_lock(&mount->lock);

	while (fetch->closing == 0) {
		now = cl_account_mono_now(mount->account);
		for (index = 0; index < FETCH_THREADS; index++) {
			worker = &fetch->workers[index];
			if (worker->cancel == NULL || now - worker->progress < FETCH_STALL_MS)
				continue;
			worker->stalled = 1;
			ol_cancel_set(worker->cancel);
		}

		fetch_nap_locked(fetch);
	}

	(void)pthread_mutex_unlock(&mount->lock);
	return NULL;
}

/*
 * Starts the files asked for, the earliest first, while few are being
 * fetched.  It holds no content and no lock while it asks for one.
 */
static void *
fetch_feed(
	void *argument)
{
	struct cl_fetch *fetch;
	struct cl_mount *mount;
	struct cl_fetch_ask ask;
	struct cl_seen seen;
	int (*begin)(void *context, struct cl_fetch *fetch, const char *object);
	char account[33];
	char object[1025];
	uint64_t taken_back;
	int64_t now;
	size_t jobs;
	int error;

	fetch = argument;
	mount = fetch->mount;
	(void)pthread_mutex_lock(&mount->lock);

	while (fetch->closing == 0) {
		/* Nothing to start. */
		if (fetch->asked_count == 0U || fetch->held != 0) {
			(void)pthread_cond_wait(&fetch->work, &mount->lock);
			continue;
		}

		/* Not yet: resting, or enough files are being fetched. */
		now = cl_account_mono_now(mount->account);
		jobs = cl_fetch_jobs_locked(mount);
		if (now < fetch->rest_until || jobs >= CL_FETCH_ASKED_JOBS) {
			fetch_nap_locked(fetch);
			continue;
		}

		/* The first in line, and what begins it. */
		ask = fetch->asked[fetch->asked_at];
		fetch->asked_at++;
		fetch->asked_count--;
		fetch->asked_bytes -= ask.size;

		/* Until begin has made its want it is in no list, so the batch counts it here. */
		fetch->beginning = 1;
		fetch->beginning_bytes = ask.size;
		taken_back = fetch->taken_back;
		begin = fetch->begin;
		memcpy(account, fetch->account, sizeof(account));
		(void)pthread_mutex_unlock(&mount->lock);

		/* What the file is now; one gone from the tree is dropped. */
		cl_account_lock(mount->account);
		error = cl_tree_node(mount->account->tree, ask.node, &seen);
		if (error == 0)
			(void)snprintf(object, sizeof(object), "%s", seen.object);
		cl_account_unlock(mount->account);
		if (error == 0)
			error = begin(account, fetch, object);
		else
			error = 0;

		(void)pthread_mutex_lock(&mount->lock);

		/* The file has its want, or never will: whoever waits for it goes on. */
		fetch->beginning = 0;
		fetch->begun++;
		(void)pthread_cond_broadcast(&fetch->work);

		/* No room for one more file now: this one waits first in line. */
		if (error != ENOSPC && error != EMFILE && error != ENFILE)
			continue;
		fetch->rest_until = cl_account_mono_now(mount->account) + FETCH_ASKED_REST_MS;
		if (fetch->taken_back != taken_back)
			continue;
		if (fetch->asked_at != 0U) {
			fetch->asked_at--;
			fetch->asked[fetch->asked_at] = ask;
			fetch->asked_count++;
			fetch->asked_bytes += ask.size;
		} else {
			(void)fetch_ask_append_locked(fetch, &ask, 1U);
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);
	return NULL;
}

/* Waits for a change, a tenth of a second at most, with mount->lock held. */
static void
fetch_nap_locked(
	struct cl_fetch *fetch)
{
	struct timespec until;

	(void)clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_nsec += 100000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	(void)pthread_cond_timedwait(&fetch->work, &fetch->mount->lock, &until);
}

/* How many files are fetched with no program holding them open, with mount->lock held. */
size_t
cl_fetch_jobs_locked(
	const struct cl_mount *mount)
{
	const struct cl_open *job;
	size_t count;

	count = 0U;
	for (job = mount->jobs; job != NULL; job = job->next)
		count++;
	return count;
}

/* Appends the files that do not wait already, with mount->lock held. */
static int
fetch_ask_append_locked(
	struct cl_fetch *fetch,
	const struct cl_fetch_ask *asks,
	size_t count)
{
	struct cl_fetch_ask *grown;
	uint64_t *waiting;
	void *found;
	size_t waiting_count;
	size_t room;
	size_t at;

	/* The nodes that wait, in order, to be looked up. */
	waiting_count = fetch->asked_count;
	if (count > SIZE_MAX / 2U / sizeof(*fetch->asked) - waiting_count)
		return ENOMEM;
	waiting = malloc((waiting_count + 1U) * sizeof(*waiting));
	if (waiting == NULL)
		return ENOMEM;
	for (at = 0U; at < waiting_count; at++)
		waiting[at] = fetch->asked[fetch->asked_at + at].node;
	qsort(waiting, waiting_count, sizeof(*waiting), fetch_node_compare);

	/* The waiting ones at the front, and room for all, so that nothing is added when memory is short. */
	if (waiting_count != 0U && fetch->asked_at != 0U)
		memmove(fetch->asked, fetch->asked + fetch->asked_at, waiting_count * sizeof(*fetch->asked));
	fetch->asked_at = 0U;
	if (waiting_count + count > fetch->asked_room) {
		room = fetch->asked_room == 0U ? FETCH_ASKED_FIRST : fetch->asked_room;
		while (room < waiting_count + count)
			room *= 2U;
		grown = realloc(fetch->asked, room * sizeof(*grown));
		if (grown == NULL) {
			free(waiting);
			return ENOMEM;
		}
		fetch->asked = grown;
		fetch->asked_room = room;
	}
	for (at = 0U; at < count; at++) {
		found = bsearch(&asks[at].node, waiting, waiting_count, sizeof(*waiting), fetch_node_compare);
		if (found != NULL)
			continue;
		fetch->asked[fetch->asked_count] = asks[at];
		fetch->asked_count++;
		fetch->asked_bytes += asks[at].size;
	}
	free(waiting);

	/* Succeeded: they wait. */
	return 0;
}

/* The order of two node numbers. */
static int
fetch_node_compare(
	const void *left,
	const void *right)
{
	const uint64_t *one;
	const uint64_t *two;

	one = left;
	two = right;
	if (*one != *two)
		return *one < *two ? -1 : 1;
	return 0;
}

/*
 * The content to work on: the one whose program has waited longest; else, for
 * a thread but the first, the one whose whole file was asked for first, and
 * else one to read ahead.  With mount->lock held.
 */
static struct cl_open *
fetch_pick_locked(
	struct cl_fetch *fetch,
	int number)
{
	struct cl_open *lists[2];
	struct cl_open *open_content;
	struct cl_open *best;
	struct cl_fetch_want *want;
	struct cl_fetch_want *first;
	int whole;
	int free_now;
	int index;

	lists[0] = fetch->mount->opens;
	lists[1] = fetch->mount->jobs;

	/* Programs first, then whole files; the first thread takes no whole one. */
	for (whole = 0; whole < 2; whole++) {
		if (whole != 0 && number == 0)
			return NULL;
		best = NULL;
		first = NULL;
		for (index = 0; index < 2; index++) {
			for (open_content = lists[index]; open_content != NULL; open_content = open_content->next) {
				free_now = fetch_free_locked(open_content);
				if (free_now == 0)
					continue;
				want = fetch_first_locked(open_content, whole);
				if (want != NULL && (first == NULL || want->number < first->number)) {
					first = want;
					best = open_content;
				}
			}
		}
		if (best != NULL)
			return best;
	}

	/* Then reading ahead. */
	for (open_content = lists[0]; open_content != NULL; open_content = open_content->next) {
		free_now = fetch_free_locked(open_content);
		if (free_now != 0 && open_content->fetching->ahead != 0U)
			return open_content;
	}
	return NULL;
}

/* Reports 1 when a thread may work on a content now. */
static int
fetch_free_locked(
	const struct cl_open *open_content)
{
	const struct cl_fetch_state *state;

	state = open_content->fetching;
	if (state == NULL || open_content->users != 0U || open_content->released != 0)
		return 0;
	if (state->adopting != 0)
		return 0;
	return 1;
}

/* The earliest want of a program (whole 0) or for the whole file (whole 1). */
static struct cl_fetch_want *
fetch_first_locked(
	const struct cl_open *open_content,
	int whole)
{
	struct cl_fetch_want *want;

	for (want = open_content->fetching->wants; want != NULL; want = want->next) {
		if (want->whole == whole)
			return want;
	}
	return NULL;
}

/* Appends a want to a content, with mount->lock held. */
static int
fetch_queue_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content,
	uint64_t offset,
	uint64_t length,
	int whole,
	void (*done)(void *context, int error),
	void *context)
{
	struct cl_fetch_state *state;
	struct cl_fetch_want *want;
	struct cl_fetch_want **link;

	/* A closing fetcher and a released content take no more. */
	if (fetch->closing != 0 || open_content->released != 0)
		return ECANCELED;
	if (open_content->unsound != 0)
		return EIO;

	/* The content's state, made at its first want. */
	state = open_content->fetching;
	if (state == NULL) {
		state = calloc(1U, sizeof(*state));
		if (state == NULL)
			return ENOMEM;
		open_content->fetching = state;
	}

	/* Appends the want, so the earliest is served first. */
	want = calloc(1U, sizeof(*want));
	if (want == NULL)
		return ENOMEM;
	want->number = fetch->next_want++;
	want->offset = offset;
	want->length = length;
	want->first = offset / USERFS_UNIT;
	want->last = fetch_units(offset + length);
	want->done = done;
	want->context = context;
	want->whole = whole;
	for (link = &state->wants; *link != NULL; link = &(*link)->next)
		;
	*link = want;
	(void)pthread_cond_broadcast(&fetch->work);

	/* Succeeded: a thread calls done. */
	return 0;
}

/* How many units cover the first size bytes. */
static uint64_t
fetch_units(
	uint64_t size)
{
	return size / USERFS_UNIT + (size % USERFS_UNIT != 0U ? 1U : 0U);
}

/* Takes every want of a content off it, each to be told error. */
static struct cl_fetch_want *
fetch_take_locked(
	struct cl_open *open_content,
	int error)
{
	struct cl_fetch_want *wants;
	struct cl_fetch_want *want;

	if (open_content->fetching == NULL)
		return NULL;
	wants = open_content->fetching->wants;
	open_content->fetching->wants = NULL;
	for (want = wants; want != NULL; want = want->next)
		want->error = error;
	return wants;
}

/* Adds the whole wants of a list of contents: how many, their bytes and the bytes here. */
static void
fetch_count_locked(
	const struct cl_open *list,
	struct cl_fetch_batch *batch)
{
	const struct cl_open *open_content;
	const struct cl_fetch_want *want;

	/* Every want for a whole file counts, also a second one of the same content. */
	for (open_content = list; open_content != NULL; open_content = open_content->next) {
		if (open_content->fetching == NULL)
			continue;
		for (want = open_content->fetching->wants; want != NULL; want = want->next) {
			if (want->whole == 0)
				continue;
			batch->all++;
			batch->total += want->length;
			batch->done += fetch_here_locked(open_content, want->length);
		}
	}
}

/* How many of the first length bytes of a content are in its file, in whole units. */
static uint64_t
fetch_here_locked(
	const struct cl_open *open_content,
	uint64_t length)
{
	uint64_t here;

	/* A whole content keeps no list of its parts. */
	if (open_content->ranges.whole != 0U)
		return length;

	/* The last unit may reach past the end of the file. */
	here = cl_ranges_units(&open_content->ranges) * USERFS_UNIT;
	if (here > length)
		here = length;
	return here;
}

/* Makes the row of each content of a list that is asked for whole; with rows NULL only counts them. */
static size_t
fetch_rows_locked(
	const struct cl_open *list,
	struct cl_fetch_row *rows)
{
	const struct cl_open *open_content;
	const struct cl_fetch_want *want;
	size_t count;

	/* The first whole want of a content is the earliest asked: one row a content. */
	count = 0U;
	for (open_content = list; open_content != NULL; open_content = open_content->next) {
		if (open_content->fetching == NULL)
			continue;
		want = fetch_first_locked(open_content, 1);
		if (want == NULL)
			continue;
		if (rows != NULL) {
			rows[count].number = want->number;
			rows[count].node = open_content->node;
			rows[count].size = want->length;
			rows[count].done = fetch_here_locked(open_content, want->length);
		}
		count++;
	}

	/* How many rows the list has. */
	return count;
}

/* The order of two rows: by the number of their wants. */
static int
fetch_row_compare(
	const void *left,
	const void *right)
{
	const struct cl_fetch_row *one;
	const struct cl_fetch_row *two;

	one = left;
	two = right;
	if (one->number != two->number)
		return one->number < two->number ? -1 : 1;
	return 0;
}

/* Reports 1 when the units [first, last) of a content are in its file. */
static int
fetch_units_present(
	const struct cl_open *open_content,
	uint64_t first,
	uint64_t last)
{
	uint64_t missing_first;
	uint64_t missing_last;
	int error;

	if (open_content->ranges.whole != 0U)
		return 1;
	error = cl_ranges_missing(&open_content->ranges, first, last, &missing_first, &missing_last);
	if (error == ENOENT)
		return 1;
	return 0;
}

/*
 * Tells the kernel that the units of a want are in the file: some were there
 * from before the OPEN, and it has not been told of them.
 */
static void
fetch_present(
	struct cl_mount *mount,
	const struct cl_open *open_content,
	const struct cl_fetch_want *want)
{
	uint64_t offset;
	uint64_t end;

	if (open_content->content == 0U || mount->session == NULL)
		return;
	offset = want->first * USERFS_UNIT;
	end = want->last * USERFS_UNIT;
	if (end > open_content->size)
		end = open_content->size;

	/* A content the kernel has let go needs nothing. */
	(void)userfs_present(mount->session, open_content->content, offset, end - offset);
}

/*
 * Brings one chunk of the earliest want of a content (or one read ahead, when
 * nobody waits; *ahead is set), unless its units are there already.
 */
static int
fetch_step(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	int *ahead)
{
	struct cl_mount *mount;
	struct fetch_chunk chunk;
	unsigned char *bytes;
	char sha256[65];
	uint64_t node;
	uint64_t freed;
	int error;

	mount = worker->fetch->mount;
	node = open_content->node;
	memset(&chunk, 0, sizeof(chunk));
	sha256[0] = '\0';

	/* The chunk to bring; nothing when the units are there. */
	error = fetch_chunk_begin(worker, open_content, &chunk);
	*ahead = chunk.ahead;
	if (error != 0 || chunk.length == 0U) {
		fetch_chunk_end(&chunk);
		return error;
	}

	/* The chunk is received into memory first. */
	bytes = malloc((size_t)chunk.length);
	if (bytes == NULL) {
		fetch_chunk_end(&chunk);
		return EIO;
	}

	/* Bytes not sent yet come from the payload's file, with no network. */
	if (chunk.source >= 0) {
		error = fetch_from_source(&chunk, bytes);
		if (error == 0 && chunk.final != 0)
			memcpy(sha256, open_content->sha256, sizeof(sha256));
		if (error == 0)
			error = fetch_deliver(worker, open_content, &chunk, bytes, sha256);
		if (error == 0 || chunk.ahead == 0)
			fetch_note(worker->fetch, node, error);
		if (error == 0)
			fetch_brought(worker, open_content, &chunk);
		free(bytes);
		fetch_chunk_end(&chunk);
		return error;
	}

	/* The item is looked at again, room made, and the chunk read. */
	error = fetch_look(worker, open_content, &chunk);
	if (error == 0) {
		freed = 0U;
		error = cl_store_make_room(mount->account->store, (uint64_t)FETCH_CHUNK_UNITS * USERFS_UNIT, &freed);
		if (error != 0 && error != ENOSPC)
			error = EIO;
	}
	if (error == 0)
		error = fetch_read(worker, open_content, &chunk, bytes);

	/* The last missing chunk is kept back until the whole file's hash agrees. */
	if (error == 0 && chunk.final != 0)
		error = fetch_verify(worker, open_content, &chunk, bytes, sha256);
	if (error == 0)
		error = fetch_deliver(worker, open_content, &chunk, bytes, sha256);
	free(bytes);
	if (error == 0)
		fetch_brought(worker, open_content, &chunk);
	fetch_chunk_end(&chunk);

	/* Keeps the account's list of failed downloads. */
	if (error == 0 || chunk.ahead == 0)
		fetch_note(worker->fetch, node, error);
	if (error != 0)
		return error;

	/* Succeeded: the chunk is in the file. */
	return 0;
}

/*
 * Chooses the chunk of a content: for the earliest want of a program, else of
 * the whole file, else read ahead.  A chunk of length 0: nothing to bring.
 */
static int
fetch_chunk_begin(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	struct fetch_chunk *chunk)
{
	struct cl_mount *mount;
	struct cl_fetch_state *state;
	struct cl_fetch_want *want;
	uint64_t units;
	uint64_t from;
	uint64_t first;
	uint64_t last;
	uint64_t end;
	uint64_t present;
	uint64_t limit;
	int error;

	mount = worker->fetch->mount;
	chunk->source = -1;
	chunk->descriptor = -1;

	(void)pthread_mutex_lock(&mount->lock);

	if (open_content->unsound != 0) {
		(void)pthread_mutex_unlock(&mount->lock);
		return EIO;
	}
	state = open_content->fetching;
	want = fetch_first_locked(open_content, 0);
	if (want == NULL)
		want = fetch_first_locked(open_content, 1);

	/* Where to look for missing units; reading ahead is tried once. */
	from = 0U;
	if (want != NULL) {
		from = want->first;
	} else {
		from = state->ahead;
		state->ahead = 0U;
		chunk->ahead = 1;
	}
	units = fetch_units(open_content->size);
	first = 0U;
	last = 0U;
	error = ENOENT;
	if (open_content->ranges.whole == 0U && (want != NULL || from != 0U))
		error = cl_ranges_missing(&open_content->ranges, from, units, &first, &last);
	end = units;
	if (want != NULL)
		end = want->last;
	else if (from + FETCH_CHUNK_UNITS < end)
		end = from + FETCH_CHUNK_UNITS;
	if (error != 0 || first >= end) {
		(void)pthread_mutex_unlock(&mount->lock);
		return 0;
	}

	/* Small on a slow line, so that a waiting program sees parts come; nobody waits for a file no program has open. */
	limit = FETCH_CHUNK_UNITS;
	if (open_content->source < 0 && open_content->content != 0U)
		limit = worker->fetch->chunk_units;
	if (first + limit < last)
		last = first + limit;
	present = cl_ranges_units(&open_content->ranges);

	chunk->first = first;
	chunk->last = last;
	chunk->size = open_content->size;
	chunk->offset = first * USERFS_UNIT;
	chunk->length = last * USERFS_UNIT;
	if (chunk->length > open_content->size)
		chunk->length = open_content->size;
	chunk->length -= chunk->offset;
	chunk->final = present + (last - first) >= units ? 1 : 0;
	chunk->content = open_content->content;
	chunk->source = open_content->source;
	chunk->descriptor = open_content->descriptor;
	chunk->object = strdup(open_content->object);
	chunk->version = strdup(open_content->version);

	(void)pthread_mutex_unlock(&mount->lock);

	if (chunk->object == NULL || chunk->version == NULL)
		return EIO;

	/* Succeeded: the chunk is chosen. */
	return 0;
}

/*
 * Remembers where a chunk ended, and after a sequential request has the next
 * one read ahead.
 */
static void
fetch_brought(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	const struct fetch_chunk *chunk)
{
	struct cl_mount *mount;
	struct cl_fetch_state *state;

	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	state = open_content->fetching;
	state->brought_end = chunk->offset + chunk->length;
	if (chunk->ahead == 0 && state->sequential != 0) {
		state->sequential = 0;
		if (chunk->last < fetch_units(open_content->size))
			state->ahead = chunk->last;
	}

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Adds the bytes present from the start of a file to its hash, a step at a
 * time, until the next missing unit, or until a program waits for the content
 * or it is wanted back.
 */
static void
fetch_hash_ahead(
	struct fetch_worker *worker,
	struct cl_open *open_content)
{
	struct cl_fetch_state *state;
	uint64_t units;
	uint64_t first;
	uint64_t last;
	uint64_t end;
	int stop;
	int error;

	state = open_content->fetching;
	if (open_content->source >= 0 || open_content->unsound != 0 || open_content->ranges.whole != 0U)
		return;
	units = fetch_units(open_content->size);

	/* Only the unit ranges this thread changes are read, without the lock. */
	for (;;) {
		stop = fetch_hash_stop(worker, open_content);
		if (stop != 0)
			return;
		error = cl_ranges_missing(&open_content->ranges, state->hashed / USERFS_UNIT, units, &first, &last);
		end = open_content->size;
		if (error == 0 && first * USERFS_UNIT < end)
			end = first * USERFS_UNIT;
		if (end <= state->hashed)
			return;
		if (end - state->hashed > FETCH_HASH_STEP)
			end = state->hashed + FETCH_HASH_STEP;
		if (state->digest == NULL) {
			error = cl_digest_new(open_content->version[0] == 'q' && open_content->version[1] == ':' ? 'q' : 's', &state->digest);
			if (error != 0)
				return;
			state->hashed = 0U;
		}
		error = fetch_hash_file(state->digest, open_content->descriptor, state->hashed, end);
		if (error != 0) {
			cl_digest_free(state->digest);
			state->digest = NULL;
			state->hashed = 0U;
			return;
		}
		state->hashed = end;
	}
}

/* Reports 1 when hashing ahead should stop. */
static int
fetch_hash_stop(
	struct fetch_worker *worker,
	const struct cl_open *open_content)
{
	struct cl_mount *mount;
	const struct cl_fetch_want *program;
	int stop;

	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	/* A whole file asked for is no reason to stop: its chunks need the hash. */
	program = fetch_first_locked(open_content, 0);
	stop = worker->fetch->closing != 0 || open_content->released != 0 || open_content->fetching->adopting != 0 || program != NULL;

	(void)pthread_mutex_unlock(&mount->lock);

	return stop;
}

/* Frees the strings of a chunk. */
static void
fetch_chunk_end(
	struct fetch_chunk *chunk)
{
	free(chunk->object);
	free(chunk->version);
}

/* Reads a chunk from the payload's file. */
static int
fetch_from_source(
	const struct fetch_chunk *chunk,
	unsigned char *bytes)
{
	uint64_t done;
	ssize_t got;

	/* The payload holds the whole content. */
	for (done = 0U; done < chunk->length; done += (uint64_t)got) {
		got = pread(chunk->source, bytes + done, (size_t)(chunk->length - done), (off_t)(chunk->offset + done));
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got <= 0)
			return EIO;
	}

	/* Succeeded: the chunk is read. */
	return 0;
}

/*
 * Asks the service for the item, unless it was asked a short while ago, and
 * refuses bytes of another version.
 */
static int
fetch_look(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	const struct fetch_chunk *chunk)
{
	struct cl_mount *mount;
	struct cl_fetch_state *state;
	struct cl_line line;
	struct ol_outcome outcome;
	struct cl_item item;
	int64_t now;
	char *looked;
	int compared;
	int stalled;
	int same;
	int error;

	mount = worker->fetch->mount;
	state = open_content->fetching;
	now = cl_account_mono_now(mount->account);
	compared = 1;
	if (state->have_item != 0)
		compared = strcmp(state->looked, chunk->object);
	if (compared == 0 && now - state->checked < FETCH_CHECK_MS)
		return 0;

	/* Asks on a line that a release or a stall can cancel. */
	error = fetch_line_begin(worker, &line);
	if (error != 0)
		return error;
	memset(&item, 0, sizeof(item));
	memset(&outcome, 0, sizeof(outcome));
	mount->account->remote->item(mount->account->remote_ctx, &line, chunk->object, &item, &outcome);
	stalled = fetch_line_end(worker);
	error = fetch_outcome_error(&outcome, stalled);
	if (error != 0)
		fetch_tell("item", &outcome);
	ol_outcome_clear(&outcome);
	if (error != 0) {
		cl_item_clear(&item);
		return error;
	}

	/* A thing whose bytes the service does not hand over. */
	if (item.unsafe != 0) {
		cl_item_clear(&item);
		return EACCES;
	}

	/* Another version than the content was opened as: nothing more is taken. */
	same = cl_item_same(&item, chunk->version);
	if (same == 0) {
		fetch_tell(item.version != NULL && item.version[0] == chunk->version[0] ? "version" : "version-kind", NULL);
		cl_item_clear(&item);
		fetch_distrust(worker, open_content);
		return EIO;
	}
	if (item.size != chunk->size) {
		fetch_tell("size", NULL);
		cl_item_clear(&item);
		fetch_distrust(worker, open_content);
		return EIO;
	}

	/* Keeps the item for the reads and the looks that follow. */
	looked = strdup(chunk->object);
	if (looked == NULL) {
		cl_item_clear(&item);
		return EIO;
	}
	if (state->have_item != 0)
		cl_item_clear(&state->item);
	free(state->looked);
	state->looked = looked;
	state->item = item;
	state->have_item = 1;
	state->checked = now;

	/* Succeeded: the service still has this version. */
	return 0;
}

/* Reads a chunk from the service into memory. */
static int
fetch_read(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	const struct fetch_chunk *chunk,
	unsigned char *bytes)
{
	struct cl_mount *mount;
	struct cl_line line;
	struct ol_outcome outcome;
	struct fetch_sink sink;
	int64_t begun;
	int stalled;
	int error;

	mount = worker->fetch->mount;
	memset(&sink, 0, sizeof(sink));
	sink.worker = worker;
	sink.bytes = bytes;
	sink.offset = chunk->offset;
	sink.length = chunk->length;

	/* Reads on a line that a release or a stall can cancel. */
	error = fetch_line_begin(worker, &line);
	if (error != 0)
		return error;
	memset(&outcome, 0, sizeof(outcome));
	begun = cl_account_mono_now(mount->account);
	mount->account->remote->read(mount->account->remote_ctx, &line, chunk->object, &open_content->fetching->item,
	    chunk->offset, chunk->length, fetch_sink_bytes, &sink, &outcome);
	stalled = fetch_line_end(worker);
	error = fetch_outcome_error(&outcome, stalled);
	if (error != 0 || sink.received != chunk->length)
		fetch_tell("read", &outcome);
	ol_outcome_clear(&outcome);

	/* More bytes than asked, or bytes out of order, are not this version. */
	if (sink.broken != 0 || (error == 0 && sink.received != chunk->length)) {
		fetch_distrust(worker, open_content);
		return EIO;
	}
	if (error != 0)
		return error;
	fetch_learn(worker, chunk, begun);

	/* Succeeded: the chunk is in memory. */
	return 0;
}

/* Sizes the next chunks by how long this one took from the service. */
static void
fetch_learn(
	struct fetch_worker *worker,
	const struct fetch_chunk *chunk,
	int64_t begun)
{
	struct cl_fetch *fetch;
	uint64_t units;
	uint64_t fitting;
	int64_t took;

	fetch = worker->fetch;
	units = chunk->last - chunk->first;
	took = cl_account_mono_now(fetch->mount->account) - begun;
	if (took < 1)
		took = 1;

	/* What comes in the time a program may be kept waiting. */
	fitting = units * (uint64_t)FETCH_CHUNK_MS / (uint64_t)took;
	if (fitting < 1U)
		fitting = 1U;
	if (fitting > FETCH_CHUNK_UNITS)
		fitting = FETCH_CHUNK_UNITS;

	/* A chunk below the limit that came in time says nothing of the line's speed. */
	(void)pthread_mutex_lock(&fetch->mount->lock);

	if (units >= fetch->chunk_units || took > FETCH_CHUNK_MS)
		fetch->chunk_units = fitting;

	(void)pthread_mutex_unlock(&fetch->mount->lock);
}

/* Takes the bytes of a transfer as they arrive. */
static int
fetch_sink_bytes(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct fetch_sink *sink;

	sink = context;
	if (offset != sink->offset + sink->received || (uint64_t)length > sink->length - sink->received) {
		sink->broken = 1;
		return 1;
	}
	memcpy(sink->bytes + sink->received, bytes, length);
	sink->received += (uint64_t)length;
	return 0;
}

/*
 * Compares the whole file (what is there and the chunk in memory) with the
 * version the content was opened as.  A version without a hash is checked by
 * asking for the item again.  sha256 gets the SHA-256 of the whole.
 */
static int
fetch_verify(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	const struct fetch_chunk *chunk,
	const unsigned char *bytes,
	char sha256[65])
{
	struct cl_fetch_state *state;
	struct cl_digest *digest;
	char version[513];
	uint64_t start;
	uint64_t end;
	int hashed;
	int compared;
	int error;

	/* Which hash the version names, if any. */
	hashed = 0;
	if (chunk->version[0] == 'q' && chunk->version[1] == ':')
		hashed = 1;
	if (chunk->version[0] == 's' && chunk->version[1] == ':')
		hashed = 1;

	/* The file as it will be: what is there, then this chunk, then the rest. */
	state = open_content->fetching;
	digest = state->digest;
	start = state->hashed;
	state->digest = NULL;
	state->hashed = 0U;
	if (digest != NULL && start > chunk->offset) {
		cl_digest_free(digest);
		digest = NULL;
	}
	if (digest == NULL) {
		error = cl_digest_new(hashed != 0 ? chunk->version[0] : 's', &digest);
		if (error != 0)
			return EIO;
		start = 0U;
	}
	end = chunk->offset + chunk->length;
	error = fetch_hash_file(digest, chunk->descriptor, start, chunk->offset);
	if (error == 0)
		error = cl_digest_add(digest, bytes, (size_t)chunk->length);
	if (error == 0)
		error = fetch_hash_file(digest, chunk->descriptor, end, chunk->size);
	if (error != 0) {
		cl_digest_free(digest);
		return EIO;
	}
	error = cl_digest_end(digest, version, sha256);
	if (error != 0)
		return EIO;

	/* A version that is not a hash: the item must still be of this version. */
	if (hashed == 0) {
		open_content->fetching->checked = 0;
		open_content->fetching->have_item = 0;
		cl_item_clear(&open_content->fetching->item);
		error = fetch_look(worker, open_content, chunk);
		if (error != 0)
			return error;
		return 0;
	}

	/* The bytes are not this version's: none of them is trusted any more. */
	compared = strcmp(version, chunk->version);
	if (compared != 0) {
		fetch_tell("hash", NULL);
		fetch_distrust(worker, open_content);
		return EIO;
	}

	/* Succeeded: these are the version's bytes. */
	return 0;
}

/* Adds the bytes [from, to) of a file to a reading. */
static int
fetch_hash_file(
	struct cl_digest *digest,
	int descriptor,
	uint64_t from,
	uint64_t to)
{
	unsigned char *buffer;
	uint64_t offset;
	size_t want;
	ssize_t got;
	int error;

	buffer = malloc(FETCH_READ_BYTES);
	if (buffer == NULL)
		return ENOMEM;
	error = 0;
	for (offset = from; offset < to && error == 0; offset += (uint64_t)got) {
		want = FETCH_READ_BYTES;
		if (to - offset < (uint64_t)FETCH_READ_BYTES)
			want = (size_t)(to - offset);
		got = pread(descriptor, buffer, want, (off_t)offset);
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got <= 0) {
			error = EIO;
			break;
		}
		error = cl_digest_add(digest, buffer, (size_t)got);
	}
	free(buffer);
	return error;
}

/*
 * The content's bytes are not the version's: no FETCH of it succeeds again,
 * and the store's copy is given up at its RELEASE (the file the kernel has
 * must keep its links until then).
 */
static void
fetch_distrust(
	struct fetch_worker *worker,
	struct cl_open *open_content)
{
	struct cl_mount *mount;

	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	open_content->unsound = 1;

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Puts a chunk into the content's file, the kernel's through userfs_fill, and
 * counts its units.  sha256 is "" unless the chunk completes the file.
 */
static int
fetch_deliver(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	const struct fetch_chunk *chunk,
	const unsigned char *bytes,
	const char *sha256)
{
	struct cl_mount *mount;
	uint64_t done;
	ssize_t written;
	int error;

	mount = worker->fetch->mount;

	/* The kernel's file is written only by FILL. */
	if (chunk->content != 0U) {
		error = fetch_fill(worker, open_content, chunk, bytes);
		if (error != 0)
			return error;
	} else {
		for (done = 0U; done < chunk->length; done += (uint64_t)written) {
			written = pwrite(chunk->descriptor, bytes + done, (size_t)(chunk->length - done), (off_t)(chunk->offset + done));
			if (written < 0 && errno == EINTR) {
				written = 0;
				continue;
			}
			if (written <= 0)
				return EIO;
		}
	}

	/* Counts the units that are there now. */
	(void)pthread_mutex_lock(&mount->lock);

	error = cl_ranges_add(&open_content->ranges, chunk->first, chunk->last);
	if (error == 0) {
		open_content->fetching->advanced = 1;
		open_content->fetching->unrecorded += chunk->length;
		if (chunk->final != 0) {
			open_content->ranges.whole = 1U;
			if (sha256[0] != '\0')
				memcpy(open_content->sha256, sha256, sizeof(open_content->sha256));
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (error != 0)
		return EIO;

	/* Records the parts now and then, and the whole file once it is whole. */
	fetch_record(worker, open_content, chunk->final);
	return 0;
}

/*
 * Hands a chunk to the kernel.  The kernel may not have a content yet that it
 * was just given (the thread that opens it installs it after the answer), so a
 * missing content is tried again until it is let go.
 */
static int
fetch_fill(
	struct fetch_worker *worker,
	const struct cl_open *open_content,
	const struct fetch_chunk *chunk,
	const unsigned char *bytes)
{
	struct cl_mount *mount;
	int64_t deadline;
	int left;
	int error;

	mount = worker->fetch->mount;
	deadline = cl_account_mono_now(mount->account) + FETCH_STALL_MS;
	for (;;) {
		error = userfs_fill(mount->session, chunk->content, chunk->offset, bytes, (size_t)chunk->length);
		if (error == 0)
			return 0;
		if (error != ENOENT) {
			fetch_tell("fill", NULL);
			return EIO;
		}

		/* A content let go, or made a job, is not filled. */
		(void)pthread_mutex_lock(&mount->lock);

		left = open_content->released != 0 || open_content->content != chunk->content || worker->fetch->closing != 0;

		(void)pthread_mutex_unlock(&mount->lock);

		if (left != 0)
			return ECANCELED;
		if (cl_account_mono_now(mount->account) >= deadline)
			return EIO;
		(void)usleep(1000U);
	}
}

/* Tells the store which parts are there, after enough of them or at the end. */
static void
fetch_record(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	int every)
{
	struct cl_mount *mount;
	uint64_t unrecorded;

	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	unrecorded = open_content->fetching->unrecorded;

	(void)pthread_mutex_unlock(&mount->lock);

	if (every == 0 && unrecorded < FETCH_RECORD_BYTES)
		return;
	cl_mount_content_record(mount, open_content);

	(void)pthread_mutex_lock(&mount->lock);

	open_content->fetching->unrecorded = 0U;

	(void)pthread_mutex_unlock(&mount->lock);
}

/* Makes the line of one call, with a cancel of its own. */
static int
fetch_line_begin(
	struct fetch_worker *worker,
	struct cl_line *line)
{
	struct cl_mount *mount;
	struct ol_cancel *cancel;
	int closing;
	int error;

	mount = worker->fetch->mount;
	cancel = NULL;
	error = ol_cancel_new(&cancel);
	if (error != 0)
		return EIO;
	*line = worker->line;
	line->cancel = cancel;
	line->progress = fetch_heard;
	line->progress_context = worker;

	/* The watchdog and a release find the cancel here. */
	(void)pthread_mutex_lock(&mount->lock);

	closing = worker->fetch->closing;
	if (closing == 0 && worker->open != NULL && worker->open->released != 0)
		closing = 1;
	if (closing == 0 && worker->open != NULL && worker->open->fetching != NULL && worker->open->fetching->adopting != 0)
		closing = 1;
	worker->cancel = cancel;
	worker->stalled = 0;
	worker->progress = cl_account_mono_now(mount->account);
	if (closing != 0)
		ol_cancel_set(cancel);

	(void)pthread_mutex_unlock(&mount->lock);
	return 0;
}

/* Bytes of a call came, on the thread of the worker: the watchdog counts from now. */
static void
fetch_heard(
	void *context,
	uint64_t done,
	uint64_t total)
{
	struct fetch_worker *worker;
	struct cl_mount *mount;

	(void)done;
	(void)total;

	worker = context;
	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	worker->progress = cl_account_mono_now(mount->account);

	(void)pthread_mutex_unlock(&mount->lock);
}

/* Ends a call's line; reports whether the watchdog cancelled it. */
static int
fetch_line_end(
	struct fetch_worker *worker)
{
	struct cl_mount *mount;
	struct ol_cancel *cancel;
	int stalled;

	mount = worker->fetch->mount;

	(void)pthread_mutex_lock(&mount->lock);

	cancel = worker->cancel;
	worker->cancel = NULL;
	stalled = worker->stalled;

	(void)pthread_mutex_unlock(&mount->lock);

	ol_cancel_free(cancel);
	return stalled;
}

/* The errno of a call that the service did not answer well. */
static int
fetch_outcome_error(
	const struct ol_outcome *outcome,
	int stalled)
{
	if (outcome->kind == OL_DONE)
		return 0;
	if (stalled != 0)
		return ETIMEDOUT;
	switch (outcome->kind) {
	case OL_OFFLINE:
		return ENETUNREACH;
	case OL_SIGN_IN:
	case OL_DENIED:
		return EACCES;
	case OL_CANCELLED:
		return ECANCELED;
	default:
		break;
	}
	return EIO;
}

/*
 * Tells the system log the step a download failed at and the service's status,
 * and nothing that names the file.  outcome is NULL when no call failed; being
 * offline or cancelled is not told.
 */
static void
fetch_tell(
	const char *step,
	const struct ol_outcome *outcome)
{
	/* A failure that no answer of the service explains. */
	if (outcome == NULL) {
		syslog(LOG_WARNING, "a download failed: step=%s", step);
		return;
	}
	if (outcome->kind == OL_OFFLINE || outcome->kind == OL_CANCELLED)
		return;

	/* The word is a fixed one or the service's error code, cleaned. */
	syslog(LOG_WARNING, "a download failed: step=%s kind=%u status=%d word=%s",
	    step, outcome->kind, outcome->status, outcome->word[0] != '\0' ? outcome->word : "-");
}

/*
 * Keeps the account's list of files that could not be downloaded; being
 * offline or cancelled is not a fault of the file.
 */
static void
fetch_note(
	struct cl_fetch *fetch,
	uint64_t node,
	int error)
{
	struct cl_account *account;
	const char *word;

	account = fetch->mount->account;
	if (error == ENETUNREACH || error == ECANCELED)
		return;
	word = "failing";
	if (error == EACCES)
		word = "denied";
	else if (error == ENOSPC)
		word = "disk";
	else if (error == ETIMEDOUT)
		word = "stalled";

	cl_account_lock(account);
	if (error == 0)
		cl_account_clear_fetch_fail(account, node);
	else
		cl_account_record_fetch_fail(account, node, word);
	cl_account_unlock(account);
}
