/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keeper of one mount's connection (docs/architecture/remote-files.md,
 * "The connection").  It connects with a thread of its own, notices that the
 * connection ended or that the server stopped answering, and tries again.
 * Every call into the backend but open and close is made between
 * rf_server_enter and rf_server_leave, on the connection that stands then.
 */

#ifndef REMOTEFILES_SERVER_H
#define REMOTEFILES_SERVER_H

#include <stdatomic.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"

/* Where the connection is. */
enum rf_phase {
	RF_PHASE_CONNECTING,
	RF_PHASE_CONNECTED,
	RF_PHASE_OFFLINE,
	RF_PHASE_QUESTION,
	RF_PHASE_FAILED
};

/* The texts of target and what asker points to outlive the server. */
struct rf_server_options {
	const struct rf_backend *backend;
	struct rf_target target;
	struct rf_asker asker;
	/* The phase changed.  Called from one thread, without a lock; must not call rf_server_stop or rf_server_close. */
	void (*changed)(void *context, enum rf_phase phase, int error, const char *detail);
	void *context;
	int64_t open_ms;		/* one try to connect; 60000 */
	int64_t retry_ms;		/* the first wait between tries, doubled up to 30 times itself; 1000 */
	int64_t offline_ms;		/* 600000 */
	int64_t grace_ms;		/* 10000 */
	int64_t silence_ms;		/* 5000 */
	int64_t probe_ms;		/* what a call after a silence may take; 20000 */
	int64_t wake_ms;		/* what a call after the machine slept may take; 3000 */
};
void rf_server_defaults(struct rf_server_options *options);	/* the times above; the rest zero */

/* One call into the backend, from rf_server_enter to rf_server_leave; on the caller's stack. */
struct rf_turn {
	void *object;			/* the backend's server, to pass to it */
	struct rf_call call;
	uint64_t generation;		/* of the connection; an rf_file of another one is gone */
	atomic_int given_up;
	int patient;			/* a change: its slowness is no silence */
	int64_t started_ms;		/* the server's own from here on */
	struct rf_turn *next;
	struct rf_turn *previous;
};

struct rf_server;
int rf_server_open(const struct rf_server_options *options, struct rf_server **server);	/* starts connecting; 0 or an errno */

/*
 * Ends every call and every enter with ECANCELED or ENOTCONN, and returns when
 * none is under way.  An asker that is waiting for an answer is not ended by
 * this: its owner makes it return ECANCELED first, then calls this.
 */
void rf_server_stop(struct rf_server *server);
void rf_server_close(struct rf_server *server);		/* after rf_server_stop and after the last call of any function here */
const struct rf_backend *rf_server_backend(const struct rf_server *server);	/* the one it was opened with */

/*
 * Waits for a connection as long as the grace allows, and starts a call.
 * Returns 0, ENETUNREACH (no connection), ETIMEDOUT (timeout_ms passed while
 * waiting) or ECANCELED (stopped).  After 0, rf_server_leave follows.
 */
int rf_server_enter(struct rf_server *server, struct rf_turn *turn, int64_t timeout_ms, int64_t patience_ms, int patient);
void rf_server_leave(struct rf_server *server, struct rf_turn *turn, int error);	/* error: what the backend answered */
void rf_server_give_up(struct rf_server *server, struct rf_turn *turn);	/* the call returns ECANCELED soon; between enter and leave, from any thread */
void rf_server_heard(struct rf_server *server);		/* something arrived in the middle of a call; cheap */

/* 0: a call may be made (connected, or in the grace; *connected says which); ENETUNREACH; ETIMEDOUT: the server is silent. */
int rf_server_ready(struct rf_server *server, int *connected);
/* When the calls under way become a silence, CLOCK_MONOTONIC in ms; INT64_MAX: nothing is waited for.  1: it is one now. */
int rf_server_silent(struct rf_server *server, int64_t now_ms, int64_t *until_ms);
void rf_server_retry(struct rf_server *server);		/* the network changed, or the user said so: tries now, or checks a connection that stands */
int rf_server_abilities(struct rf_server *server, struct rf_abilities *abilities);	/* 0, or ENOTCONN before the first connection; the last ones while it is gone */
enum rf_phase rf_server_phase(struct rf_server *server);

#endif
