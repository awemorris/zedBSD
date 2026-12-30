/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The network thread of one connection: it carries bytes between a socket and
 * an engine that does no I/O, and lets the callers wait for what the engine
 * finishes.  It knows no protocol; SFTP and SMB both sit on it
 * (docs/architecture/remote-files.md).
 *
 * One connection has one thread and one lock.  Every function of the engine
 * is called with the lock held, so an engine needs no lock of its own.  A
 * caller takes the lock, queues its request with the engine and waits on a
 * struct rf_wait; the engine's events finishes it.
 */

#ifndef REMOTEFILES_LINK_H
#define REMOTEFILES_LINK_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"

struct rf_link;

/*
 * What turns requests into bytes and bytes into answers: SSH with SFTP, or
 * SMB.  Every function is called with the link's lock held, none may wait.
 * None may call rf_link_stop or rf_link_close.  input may take fewer bytes
 * than given (the rest is given again after events); an errno from input or
 * events ends the connection.
 */
struct rf_engine {
	int (*input)(void *engine, const uint8_t *bytes, size_t size, size_t *taken);	/* size 0: the connection's end */
	const uint8_t *(*output)(void *engine, size_t *size);
	void (*written)(void *engine, size_t size);
	void (*tick)(void *engine, int64_t now_ms, int64_t *wake_ms);			/* wake_ms: when to call again at the latest */
	int (*events)(void *engine, struct rf_link *link);	/* takes what is finished and tells its waiters; an errno: the connection is over */
};

/*
 * Connects to host.  Waits on the calling thread, until call ends at the
 * latest; detail of call says why it failed.  Each address has each_ms to
 * answer.  Returns 0 with a connected socket that does not block, or
 * EADDRNOTAVAIL (the name has no address), ETIMEDOUT, ECANCELED,
 * ECONNREFUSED or the errno of the first address.
 */
int rf_link_dial(const char *host, unsigned port, int64_t each_ms, struct rf_call *call, int *descriptor);

/* The thread that carries bytes between the socket and the engine.  Takes the descriptor also when it fails. */
int rf_link_open(int descriptor, const struct rf_engine *functions, void *engine, struct rf_link **link);
void rf_link_stop(struct rf_link *link);	/* everybody who waits returns ENOTCONN; from any thread, more than once */
void rf_link_close(struct rf_link *link);	/* joins the thread; nobody waits any more; the engine is not touched after it */
int rf_link_state(struct rf_link *link);	/* 0, or why the connection ended; takes the lock itself */

void rf_link_lock(struct rf_link *link);
void rf_link_unlock(struct rf_link *link);

/*
 * One thing somebody waits for.  The maker keeps it in place while it waits;
 * the engine finishes it.  Everything below is called with the lock held.
 */
struct rf_wait {
	int done;
	int error;
	pthread_cond_t ready;
	struct rf_wait *next;
	struct rf_wait *previous;
};
int rf_wait_begin(struct rf_wait *wait);	/* 0 or an errno */
void rf_wait_end(struct rf_wait *wait);		/* nobody waits on it */
void rf_wait_finish(struct rf_wait *wait, int error);
/* Sends what the engine has to send, then waits until wait is done: its error, ENOTCONN, or what rf_call_ended said. */
int rf_link_wait(struct rf_link *link, struct rf_wait *wait, struct rf_call *call);
void rf_link_send(struct rf_link *link);	/* the engine has output; without waiting */

#endif
