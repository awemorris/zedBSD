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
 * one transfer at once.  The first thread works only for programs that wait.
 * A chunk is at most 8 MiB on unit boundaries.
 *
 * The last chunk a file still lacks is never handed over before the whole
 * file (the parts already there and that chunk) has the hash of the version the
 * content was opened as; a program that reads the whole file therefore gets
 * the bytes of one version, or an error.  A version without a hash is checked
 * by asking the service once more.
 *
 * Every line a call is made on carries a cancel of its own, so that a release,
 * a stall (a watchdog thread; 60 seconds without a byte) or the closing of the
 * account ends a transfer.  All state is guarded by mount->lock; no lock is
 * held over the network, a hash, userfs_fill or a done callback.
 */

#include "userland/desktop/cloudsync/fetch.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/tls.h"

#define FETCH_THREADS		3
#define FETCH_CHUNK_UNITS	128U			/* 8 MiB */
#define FETCH_CHECK_MS		60000LL			/* how long a look at the item counts */
#define FETCH_STALL_MS		60000LL			/* a transfer without a byte for longer is cancelled */
#define FETCH_RECORD_BYTES	(64ULL * 1024ULL * 1024ULL)	/* how often the present parts are recorded */
#define FETCH_READ_BYTES	65536U			/* the pieces a file is read in for its hash */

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
	int closing;
	int started;			/* how many threads run */
	int watching;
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
static struct cl_open *fetch_pick_locked(struct cl_fetch *fetch, int number);
static struct cl_fetch_want *fetch_take_locked(struct cl_open *open_content, int error);
static int fetch_units_present(const struct cl_open *open_content, uint64_t first, uint64_t last);
static void fetch_present(struct cl_mount *mount, const struct cl_open *open_content, const struct cl_fetch_want *want);
static int fetch_step(struct fetch_worker *worker, struct cl_open *open_content);
static int fetch_chunk_begin(struct fetch_worker *worker, struct cl_open *open_content, struct fetch_chunk *chunk);
static void fetch_chunk_end(struct fetch_chunk *chunk);
static int fetch_from_source(const struct fetch_chunk *chunk, unsigned char *bytes);
static int fetch_look(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk);
static int fetch_read(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, unsigned char *bytes);
static int fetch_sink_bytes(void *context, uint64_t offset, const void *bytes, size_t length);
static int fetch_verify(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, const unsigned char *bytes, char sha256[65]);
static int fetch_hash_file(struct cl_digest *digest, int descriptor, uint64_t from, uint64_t to);
static void fetch_distrust(struct fetch_worker *worker, struct cl_open *open_content);
static int fetch_deliver(struct fetch_worker *worker, struct cl_open *open_content, const struct fetch_chunk *chunk, const unsigned char *bytes, const char *sha256);
static void fetch_record(struct fetch_worker *worker, struct cl_open *open_content, int every);
static int fetch_line_begin(struct fetch_worker *worker, struct cl_line *line);
static int fetch_line_end(struct fetch_worker *worker);
static int fetch_outcome_error(const struct ol_outcome *outcome, int stalled);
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

	/* Whatever still waits is told it was cancelled. */
	for (;;) {
		(void)pthread_mutex_lock(&mount->lock);

		wants = NULL;
		for (open_content = mount->opens; open_content != NULL && wants == NULL; open_content = open_content->next)
			wants = fetch_take_locked(open_content, ECANCELED);
		if (mount->fetch == fetch)
			mount->fetch = NULL;

		(void)pthread_mutex_unlock(&mount->lock);

		if (wants == NULL)
			break;
		cl_fetch_fail(wants, ECANCELED);
	}

	(void)pthread_cond_destroy(&fetch->work);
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
 * cl_fetch_want for a caller that holds mount->lock.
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
	struct cl_fetch_want *want;
	struct cl_fetch_want **link;

	/* A closing fetcher and a released content take no more. */
	if (fetch->closing != 0 || open_content->released != 0)
		return ECANCELED;
	if (open_content->unsound != 0)
		return EIO;
	if (length == 0U || offset >= open_content->size || length > open_content->size - offset)
		return EINVAL;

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
	want->last = (offset + length - 1U) / USERFS_UNIT + 1U;
	want->done = done;
	want->context = context;
	for (link = &state->wants; *link != NULL; link = &(*link)->next)
		;
	*link = want;
	(void)pthread_cond_broadcast(&fetch->work);

	/* Succeeded: a thread calls done. */
	return 0;
}

/*
 * A content is released: its wants are taken from it and its transfer, if
 * any, is cancelled.  Called with mount->lock held; the caller fails the
 * returned wants without it.
 */
struct cl_fetch_want *
cl_fetch_release_locked(
	struct cl_fetch *fetch,
	struct cl_open *open_content)
{
	struct cl_fetch_want *wants;
	int index;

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
	if (state->have_item != 0)
		cl_item_clear(&state->item);
	free(state->looked);
	free(state);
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
	struct cl_fetch_want *finished;
	struct cl_fetch_want *want;
	struct cl_fetch_want **link;
	int released;
	int present;
	int error;

	worker = argument;
	fetch = worker->fetch;
	mount = fetch->mount;
	(void)pthread_mutex_lock(&mount->lock);

	while (fetch->closing == 0) {
		/* The content whose want came first, if any is free. */
		open_content = fetch_pick_locked(fetch, worker->number);
		if (open_content == NULL) {
			(void)pthread_cond_wait(&fetch->work, &mount->lock);
			continue;
		}
		open_content->users++;
		worker->open = open_content;
		(void)pthread_mutex_unlock(&mount->lock);

		/* One chunk, or nothing to move when the parts are there. */
		error = fetch_step(worker, open_content);

		/* Takes off the wants that are answered now. */
		(void)pthread_mutex_lock(&mount->lock);
		worker->open = NULL;
		finished = NULL;
		if (error != 0) {
			if (open_content->released == 0 && fetch->closing == 0)
				finished = fetch_take_locked(open_content, error);
		} else {
			link = &open_content->fetching->wants;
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

		/* The last user of a released content lets it go. */
		(void)pthread_mutex_lock(&mount->lock);
		open_content->users--;
		released = open_content->released != 0 && open_content->users == 0U;
		(void)pthread_cond_broadcast(&fetch->work);
		if (released != 0) {
			(void)pthread_mutex_unlock(&mount->lock);
			cl_mount_content_finish(mount, open_content);
			(void)pthread_mutex_lock(&mount->lock);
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
	struct timespec until;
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

		/* Looks again in a tenth of a second, or when woken. */
		(void)clock_gettime(CLOCK_MONOTONIC, &until);
		until.tv_nsec += 100000000L;
		if (until.tv_nsec >= 1000000000L) {
			until.tv_sec++;
			until.tv_nsec -= 1000000000L;
		}
		(void)pthread_cond_timedwait(&fetch->work, &mount->lock, &until);
	}

	(void)pthread_mutex_unlock(&mount->lock);
	return NULL;
}

/*
 * The free content whose earliest want came first, or NULL.  Every thread may
 * take a waiting program's want; with mount->lock held.
 */
static struct cl_open *
fetch_pick_locked(
	struct cl_fetch *fetch,
	int number)
{
	struct cl_open *open_content;
	struct cl_open *best;

	(void)number;
	best = NULL;
	for (open_content = fetch->mount->opens; open_content != NULL; open_content = open_content->next) {
		if (open_content->users != 0U || open_content->released != 0 || open_content->fetching == NULL)
			continue;
		if (open_content->fetching->wants == NULL)
			continue;
		if (best == NULL || open_content->fetching->wants->number < best->fetching->wants->number)
			best = open_content;
	}
	return best;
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
 * Brings one chunk of the earliest want of a content, unless its units are
 * there already.
 */
static int
fetch_step(
	struct fetch_worker *worker,
	struct cl_open *open_content)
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
		if (error != 0)
			fetch_note(worker->fetch, node, error);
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
	fetch_chunk_end(&chunk);

	/* Keeps the account's list of failed downloads. */
	fetch_note(worker->fetch, node, error);
	if (error != 0)
		return error;

	/* Succeeded: the chunk is in the file. */
	return 0;
}

/*
 * Chooses the chunk of the earliest want of a content.  A chunk of length 0:
 * its units are there already.
 */
static int
fetch_chunk_begin(
	struct fetch_worker *worker,
	struct cl_open *open_content,
	struct fetch_chunk *chunk)
{
	struct cl_mount *mount;
	struct cl_fetch_want *want;
	uint64_t units;
	uint64_t first;
	uint64_t last;
	uint64_t end;
	uint64_t present;
	int error;

	mount = worker->fetch->mount;
	chunk->source = -1;
	chunk->descriptor = -1;

	(void)pthread_mutex_lock(&mount->lock);

	if (open_content->unsound != 0) {
		(void)pthread_mutex_unlock(&mount->lock);
		return EIO;
	}
	want = open_content->fetching->wants;
	if (want == NULL || open_content->ranges.whole != 0U) {
		(void)pthread_mutex_unlock(&mount->lock);
		return 0;
	}

	/* The first missing units of the want, at most a chunk of them. */
	units = open_content->size / USERFS_UNIT;
	if (open_content->size % USERFS_UNIT != 0U)
		units++;
	error = cl_ranges_missing(&open_content->ranges, want->first, units, &first, &last);
	if (error != 0 || first >= want->last) {
		(void)pthread_mutex_unlock(&mount->lock);
		return 0;
	}
	end = first + FETCH_CHUNK_UNITS;
	if (end < last)
		last = end;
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
		cl_item_clear(&item);
		fetch_distrust(worker, open_content);
		return EIO;
	}
	if (item.size != chunk->size) {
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
	mount->account->remote->read(mount->account->remote_ctx, &line, chunk->object, &open_content->fetching->item,
	    chunk->offset, chunk->length, fetch_sink_bytes, &sink, &outcome);
	stalled = fetch_line_end(worker);
	error = fetch_outcome_error(&outcome, stalled);
	ol_outcome_clear(&outcome);

	/* More bytes than asked, or bytes out of order, are not this version. */
	if (sink.broken != 0 || (error == 0 && sink.received != chunk->length)) {
		fetch_distrust(worker, open_content);
		return EIO;
	}
	if (error != 0)
		return error;

	/* Succeeded: the chunk is in memory. */
	return 0;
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
	struct cl_mount *mount;

	sink = context;
	if (offset != sink->offset + sink->received || (uint64_t)length > sink->length - sink->received) {
		sink->broken = 1;
		return 1;
	}
	memcpy(sink->bytes + sink->received, bytes, length);
	sink->received += (uint64_t)length;

	/* Bytes came: the watchdog counts from now. */
	mount = sink->worker->fetch->mount;
	(void)pthread_mutex_lock(&mount->lock);

	sink->worker->progress = cl_account_mono_now(mount->account);

	(void)pthread_mutex_unlock(&mount->lock);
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
	struct cl_digest *digest;
	char version[513];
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
	error = cl_digest_new(hashed != 0 ? chunk->version[0] : 's', &digest);
	if (error != 0)
		return EIO;
	end = chunk->offset + chunk->length;
	error = fetch_hash_file(digest, chunk->descriptor, 0U, chunk->offset);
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

	/* The kernel's file is written only by FILL; it may have let the content go. */
	if (chunk->content != 0U) {
		error = userfs_fill(mount->session, chunk->content, chunk->offset, bytes, (size_t)chunk->length);
		if (error == ENOENT)
			return ECANCELED;
		if (error != 0)
			return EIO;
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

	/* The watchdog and a release find the cancel here. */
	(void)pthread_mutex_lock(&mount->lock);

	closing = worker->fetch->closing;
	if (closing == 0 && worker->open != NULL && worker->open->released != 0)
		closing = 1;
	worker->cancel = cancel;
	worker->stalled = 0;
	worker->progress = cl_account_mono_now(mount->account);
	if (closing != 0)
		ol_cancel_set(cancel);

	(void)pthread_mutex_unlock(&mount->lock);
	return 0;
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
