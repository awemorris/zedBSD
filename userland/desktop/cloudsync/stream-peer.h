/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two halves of the stream socket share: one connection, and the
 * functions that go from one half to the other.  stream.c is the listener's
 * thread (the socket, the connections' lives and their requests);
 * stream-serve.c is the thread of one connection (what it asks of the account
 * and the service, and what it writes).  The turns at the service are the
 * listener's half.
 */

#ifndef CLOUDSYNC_STREAM_PEER_H
#define CLOUDSYNC_STREAM_PEER_H

#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/run.h"
#include "userland/desktop/cloudsync/stream-wire.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

/*
 * One connection.  The listener makes it, and frees it once its thread has
 * ended.
 */
struct stream_peer {
	int fd;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;

	/* The listener's own. */
	unsigned char head[sizeof(struct cl_stream_request)];
	size_t headed;			/* bytes of head here */
	size_t pathed;			/* bytes of path here */
	int held;			/* a whole request waits until the thread takes one */
	int dead;			/* told to close: no more is read */

	/* Guarded by lock. */
	struct cl_stream_request next;	/* the request waiting; op 0: none */
	uint32_t dropped;		/* a reading to be answered ECANCELED without being done; 0: none */
	uint32_t serial;		/* of the reading under way; 0: none */
	int busy;			/* a request is being done or answered */
	int asked;			/* the cancel was set by this peer's wish since the request was taken */
	int64_t due;			/* when the request being done is given up; 0: no limit runs */
	int late;			/* its limit passed since the request was taken */
	int opened;			/* an OPEN came: another is refused */
	int64_t since;			/* when the last bytes or answer were */
	int closing;
	int done;			/* the thread has ended: the listener joins it */

	/* Written before the thread is made. */
	struct ol_cancel *cancel;	/* the same as use.line.cancel, for the listener */

	/* The listener's until the OPEN is handed over, then the peer's thread's. */
	char path[CL_STREAM_PATH_MAX + 1U];

	/* The peer's thread's own. */
	struct cl_run_stream use;
	char account[33];
	char *object;
	char *opened_version;		/* the tree's at the OPEN */
	struct cl_item item;		/* the service's: size and version are this connection's */
	int have_item;
	int64_t looked;
	int stale;			/* ESTALE for every later reading */
	int64_t again_at;		/* when a CL_STREAM_AGAIN last counted; 0: never */
	int64_t busy_until;		/* the service asked to wait until then: EBUSY without asking it */
};

void *cl_stream_serve(void *argument);		/* stream-serve.c: a connection's thread; argument is its stream_peer */
void cl_stream_wake_listener(void);		/* stream.c: wakes the listener from its poll */
int cl_stream_home_path(char *path);		/* stream.c: a program's path as the mounts are named, in place */
int cl_stream_enter(struct ol_cancel *cancel);	/* stream.c: waits for a turn at the service; ECANCELED, then none is held */
void cl_stream_leave(void);			/* stream.c: gives the turn back */

#endif
