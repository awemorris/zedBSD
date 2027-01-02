/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread of one connection of the stream socket (stream-peer.h): it takes
 * one request after another, answers an OPEN from the tree and the service, a
 * READ and a LOOK from the service, and writes the answers.  It takes a turn
 * at the service (cl_stream_enter) and then holds the account
 * (cl_run_stream_begin) only during one call, never while it writes.
 *
 * A call is cancelled by the listener for a new READ or LOOK, a CANCEL or the
 * end of the connection, when the request's limit passes (answered
 * ETIMEDOUT), and by the account's end; only the first kind is answered
 * ECANCELED.  A request marked CL_STREAM_AGAIN ends a wait for the network
 * that the session keeps after a failure, at most once in CL_STREAM_AGAIN_MS;
 * a wait the service asked for is kept, and answered EBUSY without asking.
 */

#include "userland/desktop/cloudsync/stream-peer.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/control.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/tls.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The times are the tests' to shorten. */
#ifndef CL_STREAM_CHECK_MS
#define CL_STREAM_CHECK_MS	60000		/* how long a look at the item counts */
#endif
#ifndef CL_STREAM_WRITE_MS
#define CL_STREAM_WRITE_MS	30000		/* an answer of which not a byte goes out */
#endif
#ifndef CL_STREAM_LIMIT_MS
#define CL_STREAM_LIMIT_MS	30000		/* one request, from its turn at the service on */
#endif
#ifndef CL_STREAM_AGAIN_MS
#define CL_STREAM_AGAIN_MS	5000		/* between two CL_STREAM_AGAIN of a connection that count */
#endif

#define STREAM_WRITE_STEP_MS	1000		/* a blocked write looks for the end this often */

/* What a connection's thread has taken up. */
enum stream_work {
	STREAM_END,		/* the connection closes */
	STREAM_DROPPED,		/* a reading to be answered ECANCELED without being done */
	STREAM_REQUEST
};

/* What an OPEN finds in the tree of the account its path is under. */
struct stream_look {
	struct stream_peer *peer;
	int found;		/* the path is under a mount */
	int error;
	int local;		/* read through the file system */
	uint64_t size;		/* the tree's */
};

/* The bytes a READ receives from the service. */
struct stream_sink {
	unsigned char *bytes;
	uint64_t offset;	/* of the first byte */
	uint64_t length;	/* wanted */
	uint64_t received;
	int broken;		/* bytes came out of order or too many */
};

static enum stream_work stream_take(struct stream_peer *peer, struct cl_stream_request *request);
static int stream_open(struct stream_peer *peer, const struct cl_stream_request *request);
static int stream_look_each(void *context, struct cl_run_view *view);
static int stream_look_file(struct cl_run_view *view, struct stream_look *look, const struct cl_seen *seen, const char *object);
static int stream_open_ask(struct stream_peer *peer, struct stream_look *look, uint32_t flags);
static int stream_call_begin(struct stream_peer *peer, uint32_t flags);
static int stream_call_end(struct stream_peer *peer, int error);
static void stream_turn_end(struct stream_peer *peer);
static uint64_t stream_version_mark(const char *version);
static int stream_read(struct stream_peer *peer, const struct cl_stream_request *request);
static int stream_read_tree(struct stream_peer *peer);
static int stream_check(struct stream_peer *peer);
static int stream_read_bytes(struct stream_peer *peer, uint64_t offset, uint64_t length, unsigned char *bytes);
static int stream_sink_bytes(void *context, uint64_t offset, const void *bytes, size_t length);
static int stream_ask_item(struct stream_peer *peer, struct cl_item *item);
static void stream_note_wait(struct stream_peer *peer, const struct ol_outcome *outcome);
static int stream_outcome(const struct ol_outcome *outcome);
static int stream_call_error(struct stream_peer *peer, int error);
static int stream_closing(struct stream_peer *peer);
static int stream_answer(struct stream_peer *peer, struct cl_stream_answer *answer, const unsigned char *bytes);
static int stream_write(struct stream_peer *peer, const void *bytes, size_t length);

/* The thread of one connection: does one request after another until the connection closes. */
void *
cl_stream_serve(
	void *argument)
{
	struct stream_peer *peer;
	struct cl_stream_request request;
	struct cl_stream_answer answer;
	enum stream_work work;
	int goes_on;

	peer = argument;
	for (;;) {
		work = stream_take(peer, &request);
		if (work == STREAM_END)
			break;

		/* The request, and its answer. */
		if (work == STREAM_DROPPED) {
			memset(&answer, 0, sizeof(answer));
			answer.error = ECANCELED;
			answer.serial = request.serial;
			goes_on = stream_answer(peer, &answer, NULL);
		} else if (request.op == CL_STREAM_OPEN) {
			goes_on = stream_open(peer, &request);
		} else {
			goes_on = stream_read(peer, &request);
		}

		/* The idle time counts from the answer. */
		(void)pthread_mutex_lock(&peer->lock);
		peer->busy = 0;
		peer->serial = 0U;
		peer->since = ol_clock_ms();
		(void)pthread_mutex_unlock(&peer->lock);
		cl_stream_wake_listener();
		if (goes_on == 0)
			break;
	}

	/* The listener joins and frees. */
	cl_run_stream_close(&peer->use);
	(void)pthread_mutex_lock(&peer->lock);
	peer->done = 1;
	(void)pthread_mutex_unlock(&peer->lock);
	cl_stream_wake_listener();

	return NULL;
}

/* Waits for the next thing to do: a dropped reading is answered before the request waiting. */
static enum stream_work
stream_take(
	struct stream_peer *peer,
	struct cl_stream_request *request)
{
	enum stream_work work;

	(void)pthread_mutex_lock(&peer->lock);

	while (peer->closing == 0 && peer->dropped == 0U && peer->next.op == 0U)
		(void)pthread_cond_wait(&peer->wake, &peer->lock);
	memset(request, 0, sizeof(*request));
	if (peer->closing != 0) {
		work = STREAM_END;
	} else if (peer->dropped != 0U) {
		work = STREAM_DROPPED;
		request->serial = peer->dropped;
		peer->dropped = 0U;
		peer->busy = 1;
	} else {
		/* A cancel of before is gone; one from now on is this request's. */
		work = STREAM_REQUEST;
		*request = peer->next;
		peer->next.op = 0U;
		ol_cancel_reset(peer->cancel);
		peer->asked = 0;
		peer->late = 0;
		peer->busy = 1;
		if (request->op == CL_STREAM_READ || request->op == CL_STREAM_LOOK)
			peer->serial = request->serial;
	}

	/* The listener may hold a request there was no place for. */
	(void)pthread_mutex_unlock(&peer->lock);
	cl_stream_wake_listener();

	/* Reports what was taken up. */
	return work;
}

/*
 * Answers an OPEN: LOCAL when the file is read through the file system, REMOTE
 * with the service's size and version, or the reason it cannot be read.  1
 * when readings follow.
 */
static int
stream_open(
	struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	struct cl_stream_answer answer;
	struct stream_look look;
	int closing;
	int error;
	int goes_on;

	/* What the path names in a mounted account. */
	memset(&look, 0, sizeof(look));
	look.peer = peer;
	error = cl_stream_home_path(peer->path);
	if (error == 0) {
		(void)cl_run_each(stream_look_each, &look);
		error = look.error;
		if (look.found == 0)
			error = ENOENT;
	}

	/* The service's version, for a file not on this computer. */
	if (error == 0 && look.local == 0)
		error = stream_open_ask(peer, &look, request->flags);
	closing = stream_closing(peer);
	if (closing != 0)
		return 0;

	/* The answer; only REMOTE keeps the connection. */
	memset(&answer, 0, sizeof(answer));
	answer.error = error;
	if (error == 0 && look.local != 0) {
		answer.how = CL_STREAM_LOCAL;
	} else if (error == 0) {
		answer.how = CL_STREAM_REMOTE;
		answer.size = peer->item.size;
		answer.modified = peer->item.modified;
		answer.version = stream_version_mark(peer->item.version);
	}
	goes_on = stream_answer(peer, &answer, NULL);
	if (error != 0 || look.local != 0)
		return 0;

	/* Reports whether readings can follow. */
	return goes_on;
}

/* Looks the path up in one account, when it is under its mount. */
static int
stream_look_each(
	void *context,
	struct cl_run_view *view)
{
	struct stream_look *look;
	struct cl_seen seen;
	char object[CL_ID_MAX + 1U];
	int error;

	look = context;
	cl_account_lock(view->account);

	error = cl_control_resolve(view, look->peer->path, &seen, object, sizeof(object));
	if (error == EINVAL) {
		cl_account_unlock(view->account);

		return 0;
	}
	look->found = 1;
	if (error == 0)
		error = stream_look_file(view, look, &seen, object);
	else if (error == ENAMETOOLONG)
		error = ENOENT;

	cl_account_unlock(view->account);
	look->error = error;

	/* Found: no other account is asked. */
	return 1;
}

/*
 * Decides for a file of the tree whether it is read through the file system or
 * from the service, and keeps what the service is asked about; the account is
 * locked.
 */
static int
stream_look_file(
	struct cl_run_view *view,
	struct stream_look *look,
	const struct cl_seen *seen,
	const char *object)
{
	struct cl_write write;
	struct stream_peer *peer;
	int differs;
	int present;
	int error;

	if (seen->kind == CL_FOLDER)
		return EISDIR;

	/*
	 * Read here: what has no bytes to fetch, what is not at the service yet
	 * or is being written (the user's bytes must be the ones read), and what
	 * has no version to check against.
	 */
	differs = strncmp(object, "new-", 4U);
	if (seen->kind != CL_FILE ||
	    seen->size == 0U ||
	    seen->waiting != 0U ||
	    differs == 0 ||
	    seen->version == NULL ||
	    seen->version[0] == '\0') {
		look->local = 1;
		return 0;
	}
	error = cl_store_write_of(view->store, object, &write);
	if (error == 0) {
		cl_write_clear(&write);
		look->local = 1;
		return 0;
	}
	if (error != ENOENT)
		return error;

	/* The whole of this version is here already, and read without the network. */
	present = cl_control_present(view, object, seen->version, seen->size);
	if (present != 0) {
		look->local = 1;
		return 0;
	}

	/* The service is asked once the account's lock is given back. */
	peer = look->peer;
	peer->object = strdup(object);
	if (peer->object == NULL)
		return ENOMEM;
	peer->opened_version = strdup(seen->version);
	if (peer->opened_version == NULL)
		return ENOMEM;
	(void)snprintf(peer->account, sizeof(peer->account), "%s", view->id);
	look->size = seen->size;

	/* Succeeded: to be asked of the service. */
	return 0;
}

/*
 * Asks the service for the item of an OPEN; its size and version are the
 * connection's from now on, and a round is woken when the tree has another.
 */
static int
stream_open_ask(
	struct stream_peer *peer,
	struct stream_look *look,
	uint32_t flags)
{
	struct cl_item fresh;
	int same;
	int error;

	error = stream_call_begin(peer, flags);
	if (error != 0)
		return error;

	/* What the service has now. */
	memset(&fresh, 0, sizeof(fresh));
	error = stream_ask_item(peer, &fresh);
	if (error == 0 && fresh.kind != CL_FILE) {
		error = ESTALE;
	} else if (error == 0 && fresh.unsafe != 0) {
		error = EACCES;
	} else if (error == 0 && (fresh.version == NULL || fresh.version[0] == '\0')) {
		/* Nothing to tell one version from another by. */
		look->local = 1;
	} else if (error == 0) {
		peer->item = fresh;
		peer->have_item = 1;
		peer->looked = ol_clock_ms();
		memset(&fresh, 0, sizeof(fresh));
		same = cl_item_same(&peer->item, peer->opened_version);
		if (same == 0 || peer->item.size != look->size)
			cl_run_stream_changed(&peer->use);
	}
	if (error == ESTALE)
		cl_run_stream_changed(&peer->use);
	cl_item_clear(&fresh);
	error = stream_call_end(peer, error);
	if (error != 0)
		return error;

	/* Succeeded: REMOTE, or LOCAL as look says. */
	return 0;
}

/*
 * Waits for a turn at the service, starts the request's limit and holds the
 * account for one call; 0, then stream_call_end ends it.  ECANCELED while
 * waiting is the connection's own wish, as nothing else cancels it then.
 */
static int
stream_call_begin(
	struct stream_peer *peer,
	uint32_t flags)
{
	int64_t now;
	int error;

	error = cl_stream_enter(peer->cancel);
	if (error != 0)
		return error;

	/* The limit runs from the turn on, the wait of the session's gate within it. */
	(void)pthread_mutex_lock(&peer->lock);
	peer->due = ol_clock_ms() + CL_STREAM_LIMIT_MS;
	(void)pthread_mutex_unlock(&peer->lock);
	cl_stream_wake_listener();

	error = cl_run_stream_begin(&peer->use, peer->account);
	if (error != 0) {
		stream_turn_end(peer);
		return error;
	}

	/* The user asked again: a wait for the network ends, and it is tried at once. */
	if ((flags & CL_STREAM_AGAIN) != 0U) {
		now = ol_clock_ms();
		if (peer->again_at == 0 || now - peer->again_at >= CL_STREAM_AGAIN_MS) {
			peer->again_at = now;
			cl_run_stream_again(&peer->use);
		}
	}

	/* Succeeded: the account is held and the limit runs. */
	return 0;
}

/* Ends a call stream_call_begin allowed, and reports what it is answered with. */
static int
stream_call_end(
	struct stream_peer *peer,
	int error)
{
	cl_run_stream_end(&peer->use);
	stream_turn_end(peer);

	/* Puts the account's end and the limit before what the call said. */
	error = stream_call_error(peer, error);
	if (error != 0)
		return error;

	/* Succeeded: the call's success stands. */
	return 0;
}

/* Stops the request's limit and gives its turn back. */
static void
stream_turn_end(
	struct stream_peer *peer)
{
	(void)pthread_mutex_lock(&peer->lock);
	peer->due = 0;
	(void)pthread_mutex_unlock(&peer->lock);

	cl_stream_leave();
}

/* Reports the 64-bit FNV-1a of a version's text, which is compared but never handed out. */
static uint64_t
stream_version_mark(
	const char *version)
{
	const unsigned char *at;
	uint64_t mark;

	mark = 14695981039346656037ULL;
	for (at = (const unsigned char *)version; *at != '\0'; at++)
		mark = (mark ^ *at) * 1099511628211ULL;

	/* Reports the mark. */
	return mark;
}

/*
 * Answers a READ, or a LOOK, which asks the service whether the file is still
 * the one opened and brings no bytes.  The account is held only while the
 * service is asked, not while the answer is written.
 */
static int
stream_read(
	struct stream_peer *peer,
	const struct cl_stream_request *request)
{
	struct cl_stream_answer answer;
	unsigned char *bytes;
	uint64_t size;
	int64_t now;
	int looking;
	int closing;
	int error;
	int goes_on;

	/* A LOOK has no range and brings no bytes. */
	looking = 0;
	if (request->op == CL_STREAM_LOOK)
		looking = 1;

	/* A range inside the file, not longer than one answer may be; not before the service may be asked. */
	bytes = NULL;
	size = peer->item.size;
	now = ol_clock_ms();
	error = 0;
	if (request->serial == 0U)
		error = EINVAL;
	else if (looking == 0 &&
		 (request->length == 0U ||
		  request->length > CL_STREAM_READ_MAX ||
		  request->offset > size ||
		  request->length > size - request->offset))
		error = EINVAL;
	else if (peer->stale != 0)
		error = ESTALE;
	else if (now < peer->busy_until)
		error = EBUSY;

	/* The bytes, if the file is still the one opened. */
	if (error == 0 && looking == 0) {
		bytes = malloc(request->length);
		if (bytes == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		error = stream_call_begin(peer, request->flags);
		if (error == 0) {
			error = stream_read_tree(peer);

			/* A LOOK asks the service at once, a READ once the last look is old. */
			now = ol_clock_ms();
			if (error == 0 &&
			    (looking != 0 || now - peer->looked >= CL_STREAM_CHECK_MS))
				error = stream_check(peer);
			if (error == 0 && looking == 0)
				error = stream_read_bytes(peer, request->offset, request->length, bytes);
			error = stream_call_end(peer, error);
		}
		if (error == ESTALE)
			peer->stale = 1;
	}
	closing = stream_closing(peer);
	if (closing != 0) {
		free(bytes);
		return 0;
	}

	/* The answer and, when there is no error, the bytes. */
	memset(&answer, 0, sizeof(answer));
	answer.error = error;
	answer.serial = request->serial;
	if (error == 0 && looking == 0)
		answer.length = request->length;
	goes_on = stream_answer(peer, &answer, bytes);
	free(bytes);

	/* Reports whether the connection goes on. */
	return goes_on;
}

/* Refuses a file the tree shows another version of, or none; no network. */
static int
stream_read_tree(
	struct stream_peer *peer)
{
	struct cl_account *account;
	struct cl_seen seen;
	const char *version;
	int differs;
	int same;
	int error;

	account = peer->use.view.account;
	cl_account_lock(account);

	error = cl_tree_get(account->tree, peer->object, &seen);
	if (error == ENOENT) {
		error = ESTALE;
	} else if (error == 0 && seen.waiting != 0U) {
		error = ESTALE;
	} else if (error == 0) {
		/* The tree's version of the OPEN, or the service's once a round took it. */
		version = seen.version != NULL ? seen.version : "";
		differs = strcmp(version, peer->opened_version);
		same = cl_item_same(&peer->item, version);
		if (differs != 0 && same == 0)
			error = ESTALE;
	}

	cl_account_unlock(account);
	if (error != 0)
		return error;

	/* Succeeded: still the file opened. */
	return 0;
}

/* Asks the service for the item again, refuses another version, and counts the look. */
static int
stream_check(
	struct stream_peer *peer)
{
	struct cl_item fresh;
	int same;
	int error;

	memset(&fresh, 0, sizeof(fresh));
	error = stream_ask_item(peer, &fresh);
	if (error == 0 && fresh.kind != CL_FILE) {
		error = ESTALE;
	} else if (error == 0 && fresh.unsafe != 0) {
		error = EACCES;
	} else if (error == 0) {
		same = cl_item_same(&fresh, peer->item.version);
		if (same == 0 || fresh.size != peer->item.size)
			error = ESTALE;
		else
			peer->looked = ol_clock_ms();
	}
	cl_item_clear(&fresh);
	if (error == ESTALE)
		cl_run_stream_changed(&peer->use);
	if (error != 0)
		return error;

	/* Succeeded: the service still has this version. */
	return 0;
}

/* Fetches a range of the connection's version into memory. */
static int
stream_read_bytes(
	struct stream_peer *peer,
	uint64_t offset,
	uint64_t length,
	unsigned char *bytes)
{
	struct cl_account *account;
	struct ol_outcome outcome;
	struct stream_sink sink;
	int error;

	account = peer->use.view.account;
	memset(&sink, 0, sizeof(sink));
	sink.bytes = bytes;
	sink.offset = offset;
	sink.length = length;
	memset(&outcome, 0, sizeof(outcome));
	account->remote->read(account->remote_ctx, &peer->use.line, peer->object, &peer->item, offset, length,
			      stream_sink_bytes, &sink, &outcome);
	stream_note_wait(peer, &outcome);
	error = stream_outcome(&outcome);
	ol_outcome_clear(&outcome);
	if (error != 0)
		return error;

	/* Fewer or other bytes than asked are not this version. */
	if (sink.broken != 0 || sink.received != length)
		return EIO;

	/* Succeeded: the bytes are in memory. */
	return 0;
}

/* Takes the bytes of a transfer in order. */
static int
stream_sink_bytes(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t length)
{
	struct stream_sink *sink;

	sink = context;
	if (offset != sink->offset + sink->received || (uint64_t)length > sink->length - sink->received) {
		sink->broken = 1;
		return 1;
	}
	memcpy(sink->bytes + sink->received, bytes, length);
	sink->received += (uint64_t)length;

	/* Taken: go on. */
	return 0;
}

/* Asks the service for the connection's object; ESTALE when it has it no more.  Between begin and end. */
static int
stream_ask_item(
	struct stream_peer *peer,
	struct cl_item *item)
{
	struct cl_account *account;
	struct ol_outcome outcome;
	int error;

	account = peer->use.view.account;
	memset(&outcome, 0, sizeof(outcome));
	account->remote->item(account->remote_ctx, &peer->use.line, peer->object, item, &outcome);
	stream_note_wait(peer, &outcome);
	error = stream_outcome(&outcome);
	if (outcome.kind == OL_MISSING)
		error = ESTALE;
	ol_outcome_clear(&outcome);
	if (error != 0)
		return error;

	/* Succeeded: the item as the service has it. */
	return 0;
}

/* Keeps until when the service asked to wait, so that it is not asked again before; else forgets it. */
static void
stream_note_wait(
	struct stream_peer *peer,
	const struct ol_outcome *outcome)
{
	peer->busy_until = 0;
	if (outcome->kind == OL_WAIT || outcome->kind == OL_SERVER)
		peer->busy_until = outcome->retry_at;
}

/* Reports the errno value of a call of the service. */
static int
stream_outcome(
	const struct ol_outcome *outcome)
{
	switch (outcome->kind) {
	case OL_DONE:
		return 0;
	case OL_OFFLINE:
		return ENETUNREACH;
	case OL_SIGN_IN:
	case OL_DENIED:
		return EACCES;
	case OL_WAIT:
	case OL_SERVER:
		return EBUSY;
	case OL_CANCELLED:
		return ECANCELED;
	default:
		break;
	}

	/* Anything else. */
	return EIO;
}

/*
 * Reports what a call of one account is answered with, after its end: a call
 * cancelled that the connection did not ask to cancel was cancelled by its
 * limit or else by the account's end (its session stops before its threads),
 * not by the program.
 */
static int
stream_call_error(
	struct stream_peer *peer,
	int error)
{
	int asked;
	int late;

	/* Whether the connection itself, or the limit, set the cancel of this request. */
	(void)pthread_mutex_lock(&peer->lock);
	asked = peer->asked;
	late = peer->late;
	(void)pthread_mutex_unlock(&peer->lock);

	/* The account's end comes before what the call said. */
	if (peer->use.ended != 0)
		return ENETDOWN;
	if (error == ECANCELED && asked == 0) {
		if (late != 0)
			return ETIMEDOUT;
		return ENETDOWN;
	}
	if (error != 0)
		return error;

	/* Succeeded: the call's success stands. */
	return 0;
}

/* Reports whether the connection is closing, so that nothing is answered. */
static int
stream_closing(
	struct stream_peer *peer)
{
	int closing;

	(void)pthread_mutex_lock(&peer->lock);
	closing = peer->closing;
	(void)pthread_mutex_unlock(&peer->lock);

	/* Reports whether it closes. */
	return closing;
}

/* Writes an answer and the bytes it says follow; 0 when the connection is of no more use. */
static int
stream_answer(
	struct stream_peer *peer,
	struct cl_stream_answer *answer,
	const unsigned char *bytes)
{
	int error;

	answer->magic = CL_STREAM_MAGIC;
	error = stream_write(peer, answer, sizeof(*answer));
	if (error == 0 && answer->length != 0U)
		error = stream_write(peer, bytes, answer->length);
	if (error != 0)
		return 0;

	/* Written: the connection goes on. */
	return 1;
}

/* Writes all of some bytes, giving up when the connection closes or takes nothing for too long. */
static int
stream_write(
	struct stream_peer *peer,
	const void *bytes,
	size_t length)
{
	struct pollfd polled;
	const unsigned char *at;
	int64_t progress;
	int64_t now;
	size_t sent;
	ssize_t written;
	int closing;

	at = bytes;
	sent = 0U;
	progress = ol_clock_ms();
	while (sent < length) {
		closing = stream_closing(peer);
		if (closing != 0)
			return ECANCELED;
		written = write(peer->fd, at + sent, length - sent);
		if (written > 0) {
			sent += (size_t)written;
			progress = ol_clock_ms();
			continue;
		}
		if (written < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
			return errno;

		/* A peer that takes nothing for too long is given up. */
		now = ol_clock_ms();
		if (now - progress >= CL_STREAM_WRITE_MS)
			return ETIMEDOUT;

		/* Waits for room, looking for the end now and then. */
		polled.fd = peer->fd;
		polled.events = POLLOUT;
		polled.revents = 0;
		(void)poll(&polled, 1U, STREAM_WRITE_STEP_MS);
	}

	/* Succeeded: all is written. */
	return 0;
}
