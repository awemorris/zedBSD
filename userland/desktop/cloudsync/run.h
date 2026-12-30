/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One account put together for the daemon: the service it is at, its table's
 * tree, its store, its mount, and the threads that serve them.  The daemon's
 * functions of one account (ol_daemon_kind) are here; main.c puts them in the
 * kind's table.
 */

#ifndef CLOUDSYNC_RUN_H
#define CLOUDSYNC_RUN_H

#include "userland/desktop/libonline/daemon.h"

#include <stddef.h>
#include <stdint.h>

struct cl_account;
struct cl_fetch;
struct cl_line;
struct cl_mount;
struct cl_store;
struct ol_queue;
struct cl_run;

/* The most work of the control's that may wait for one account's sending thread. */
#define CL_RUN_JOBS		64U

/* One mounted account, as the control's answers see it; good while cl_run_each's function runs. */
struct cl_run_view {
	struct cl_account *account;
	struct cl_mount *mount;
	struct cl_fetch *fetch;
	struct cl_store *store;
	struct ol_queue *queue;
	const char *id;			/* the account's */
	const char *path;		/* the mount's directory */
	struct cl_run *run;		/* run.c's */
};

const struct ol_service *cl_services(size_t *count);	/* services.c: where each service is */

int cl_run_begin(struct ol_worker *worker);		/* a kind's functions; see ol_daemon_kind */
void cl_run_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
void cl_run_end(struct ol_worker *worker);
int cl_run_forget(struct ol_worker *worker);		/* EBUSY while anything of the user's is only here, or the mount is in use */
const struct ol_queue_ops *cl_run_queue_ops(void);
int cl_run_mounts(struct mj_value *answer);		/* {"mounts":[...]}: from any thread, without the disk */

/*
 * Calls each once for every account that is mounted, from any thread; an
 * account does not end while its call runs.  Stops at the first call that
 * answers other than 0 and returns that.
 */
int cl_run_each(int (*each)(void *context, struct cl_run_view *view), void *context);

/*
 * Has job done on the account's sending thread, with its line.  A job that
 * is dropped because the account ends is called with view and line NULL, to
 * free its context.  EAGAIN when CL_RUN_JOBS wait already.
 */
int cl_run_job(struct cl_run_view *view, void (*job)(void *context, struct cl_run_view *view, struct cl_line *line), void *context);

/* Copies the files left without a record into the rescue folder; on the sending thread (a job's). */
void cl_run_rescue(struct cl_run_view *view);

/*
 * Where this account's files not synced are moved to in the home, and the name
 * of one (number) whose own name was lost, in the screen's language.  The
 * folder is kept in the table, so that another language later uses it again.
 */
int cl_run_local_names(struct cl_run_view *view, uint64_t number, char *folder, size_t folder_room, char *unnamed, size_t unnamed_room);

#endif
