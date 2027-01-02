/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Common synchronization daemon loop, per-account worker lifecycle, account
 * adoption, pause persistence, and IPC dispatch for external online services.
 */

#ifndef LIBONLINE_DAEMON_H
#define LIBONLINE_DAEMON_H

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <keiland/keiland_system.h>

#include <stddef.h>
#include <stdint.h>

struct ol_worker;	/* one account's thread: what a kind's functions get */
struct ol_daemon;

/*
 * One category of unsent local changes counted by kind->unsent.
 */
struct ol_unsent_item {
	char word[16];
	uint32_t count;
	int copy;	/* copy: keep can write it */
};

/*
 * Kind-collected summary of local changes and out-of-queue drafts not yet at
 * the service, gathered without network requests.
 */
struct ol_unsent {
	struct ol_unsent_item items[7];
	size_t count;
	uint64_t bytes;
	uint64_t mark;	/* made from all it counted outside the queue, another value when any of it changed */
};

/*
 * Additional account configured outside accountd (such as manual IMAP).
 *
 * settings holds malloc'd kind-specific connection settings (never a password).
 */
struct ol_extra {
	struct ol_account account;
	char *settings;
};	/* settings: malloc'd text of all it takes to talk to the server (hosts, ports, user names, pins), in the kind's own form; never a password */

/*
 * Kind descriptor table driving the common synchronization daemon.
 */
struct ol_daemon_kind {
	const char *name;			/* "mail", "calendar", "cloud" */
	unsigned use;				/* KL_ONLINE_USE_* */
	const struct ol_service *services;	/* the table of addresses; tests link another */
	size_t service_count;
	unsigned parallel;
	unsigned (*budget)(unsigned service);
	const struct ol_queue_ops *queue;
	int (*begin)(struct ol_worker *worker);				/* the thread's start: 0, or errno (phase broken) */
	void (*round)(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
	void (*end)(struct ol_worker *worker);
	int (*command)(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);	/* on a thread of the account's own for these, one at a time in their order; begin, round, hold and end may run meanwhile, so the kind keeps what it uses from going, but nothing runs after the last end; one that names no account goes to any account running */
	int64_t front_ms, back_ms, battery_ms;
	const char *background;			/* a settings key: 1 keeps the daemon although no account needs it; NULL: none */
	const char *program;			/* started when a notification is pressed and notified is NULL */
	struct ol_extra *(*extra)(size_t *count);	/* accounts accountd does not know (IMAP by hand), one malloc'd block; the daemon frees the block and each settings; NULL: none */
	int (*urgent)(struct ol_worker *worker, unsigned op, struct mj_value *json, struct mj_value **answer);	/* a kind's op, on the main thread and at once; ENOTSUP: goes to command (naming no account: NULL worker) */
	int64_t (*tick)(struct ol_daemon *daemon, struct kl_system *system, int64_t now);	/* on the main thread, no account needed; returns when to be called next */
	void (*notified)(struct ol_daemon *daemon, const struct kl_notify_event *event);	/* on the main thread */
	int (*unsent)(struct ol_worker *worker, struct ol_unsent *unsent);	/* gathered without network */
	int (*keep)(struct ol_worker *worker, char *parent, size_t parent_room, char *name, size_t name_room);	/* NULL: nothing of this kind can be kept */
	int (*forget)(struct ol_worker *worker);				/* NULL: no out-of-queue state to verify */
	int (*hold)(struct ol_worker *worker, int on);				/* NULL: stop with end/begin instead */
};

int ol_daemon_main(const struct ol_daemon_kind *kind, int argc, char **argv);

/* For a kind's functions: */
struct ol_db *ol_worker_db(struct ol_worker *worker);
struct ol_queue *ol_worker_queue(struct ol_worker *worker);
struct ol_session *ol_worker_session(struct ol_worker *worker);
struct ol_http *ol_worker_http(struct ol_worker *worker);
struct ol_cancel *ol_worker_cancel(struct ol_worker *worker);
const struct ol_account *ol_worker_account(const struct ol_worker *worker);
const char *ol_worker_settings(const struct ol_worker *worker);	/* the copy taken when this worker began; NULL: not one of extra's */
const char *ol_worker_directory(const struct ol_worker *worker);
int ol_worker_front(const struct ol_worker *worker, const char *stream);
void ol_worker_progress(struct ol_worker *worker, int64_t done, int64_t total);
void ol_worker_work(struct ol_worker *worker, int64_t done, int64_t total, const struct ol_work *work);	/* ol_worker_progress with the work, in one status */
void ol_worker_notify(struct ol_worker *worker, const struct kl_notification *notification);	/* on the main thread */
int ol_worker_damaged(const struct ol_worker *worker);	/* 1: the table was found damaged when this worker opened it (also a table lost); the same until end */
int ol_worker_paused(const struct ol_worker *worker);
void ol_worker_wake(struct ol_worker *worker, const char *stream);	/* from any thread: a round of this stream (NULL: all) at once */
void ol_worker_reason(struct ol_worker *worker, const char *word);	/* why the begin or round about to fail does: a word of words.h; the worker's thread */
void ol_worker_on_main(struct ol_worker *worker, void (*run)(struct kl_system *system, void *context), void *context);
void ol_daemon_accounts_changed(struct ol_daemon *daemon);		/* extra has changed; it is read every 60 s too */
int ol_daemon_notify(struct ol_daemon *daemon, const struct kl_notification *notification, uint32_t *request);	/* tick's; main thread */
void ol_daemon_tick_soon(void);		/* from any thread: the running daemon's tick is called at once */

#endif
