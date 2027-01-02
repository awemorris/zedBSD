/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One account put together for the daemon: the service it is at, its table's
 * tree, its store, its mount, and the threads that serve them.  The daemon's
 * functions of one account (ol_daemon_kind) are here and in leave.c (taking
 * an account away); main.c puts them in the kind's table.
 */

#ifndef CLOUDSYNC_RUN_H
#define CLOUDSYNC_RUN_H

#include "userland/desktop/cloudsync/remote.h"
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
	int paused;			/* the account was paused when the view was taken */
};

/* One call for the stream's: the account held against its end while the service is asked. */
struct cl_run_stream {
	struct cl_run_view view;
	struct cl_line line;		/* cancel: made and freed by the caller before the first begin and after close; http: made by the first begin, freed by close */
	struct cl_run_stream *next;
	int ended;			/* the account ends: the call was cancelled for it */
};

const struct ol_service *cl_services(size_t *count);	/* services.c: where each service is */

int cl_run_begin(struct ol_worker *worker);		/* a kind's functions; see ol_daemon_kind */
void cl_run_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
void cl_run_end(struct ol_worker *worker);
const struct ol_queue_ops *cl_run_queue_ops(void);
int cl_leave_unsent(struct ol_worker *worker, struct ol_unsent *unsent);	/* leave.c: a kind's functions for taking an account away */
int cl_leave_hold(struct ol_worker *worker, int on);
int cl_leave_keep(struct ol_worker *worker, char *parent, size_t parent_room, char *name, size_t name_room);
int cl_leave_forget(struct ol_worker *worker);		/* EAGAIN while anything here was not counted, EBUSY while the mount is in use */
int cl_run_mounts(struct mj_value *answer);		/* {"mounts":[...]}: from any thread, without the disk */

/*
 * Calls each once for every account that is mounted, from any thread; an
 * account does not end while its call runs.  Stops at the first call that
 * answers other than 0 and returns that.
 */
int cl_run_each(int (*each)(void *context, struct cl_run_view *view), void *context);
int cl_run_leaving(const struct cl_run_view *view);	/* 1 once the account is being taken away or ends */

int cl_run_stream_begin(struct cl_run_stream *use, const char *id);	/* ENETDOWN: no such account now, or its fetches are closed */
void cl_run_stream_end(struct cl_run_stream *use);
void cl_run_stream_close(struct cl_run_stream *use);			/* not between begin and end */
void cl_run_stream_changed(struct cl_run_stream *use);			/* between begin and end: the service has another version than the tree, so a round is wanted */
void cl_run_stream_again(struct cl_run_stream *use);			/* between begin and end: a wait for the network, not one the service asked for, is over */
void cl_run_no_room(const struct cl_run_view *view, int no_room);	/* STATUS says a fetch stopped for want of room, or no more */

/*
 * Has job done on the account's sending thread, with its line.  A job that
 * is dropped because the account ends is called with view and line NULL, to
 * free its context.  EAGAIN when CL_RUN_JOBS wait already.
 */
int cl_run_job(struct cl_run_view *view, void (*job)(void *context, struct cl_run_view *view, struct cl_line *line), void *context);

/*
 * Taking an account away (leave.c), on the account's thread.  hold_begin stops
 * the writing (EBUSY while files are being moved into the home; view zeroed for
 * an account not mounted), hold_quiet then the sending and the fetching, and
 * hold_end lets it go on.  leave_open gives the mounted account, or its table
 * and store opened without a mount (mounted 0).
 */
int cl_run_hold_begin(struct ol_worker *worker, struct cl_run_view *view);
void cl_run_hold_quiet(struct ol_worker *worker);
void cl_run_hold_end(struct ol_worker *worker);
int cl_run_leave_open(struct ol_worker *worker, struct cl_run_view *view, int *mounted);
void cl_run_leave_close(struct cl_run_view *view, int mounted);
void cl_run_leave_remove_place(struct ol_worker *worker);	/* the empty directory of a mount no program uses */
void cl_run_leave_remove_numbers(struct ol_worker *worker);	/* the table of the folders' numbers */

/* Around files moved into the home for the control: EBUSY while the account is being taken away. */
int cl_run_move_begin(struct cl_run_view *view);
void cl_run_move_end(struct cl_run_view *view);

/* The names of the folder kept files go into and of a file whose own name was lost, in the screen's language. */
void cl_run_kept_name(struct cl_run_view *view, const char *date, char *name, size_t room);
void cl_run_unnamed_name(uint64_t number, char *name, size_t room);

int cl_run_commit_text(struct ol_db *db, const char *key, const char *text);	/* one value, on the disk */

/* Copies the files left without a record into the rescue folder; on the sending thread (a job's). */
void cl_run_rescue(struct cl_run_view *view);

/*
 * Where this account's files not synced are moved to in the home, and the name
 * of one (number) whose own name was lost, in the screen's language.  The
 * folder is kept in the table, so that another language later uses it again.
 */
int cl_run_local_names(struct cl_run_view *view, uint64_t number, char *folder, size_t folder_room, char *unnamed, size_t unnamed_room);

#endif
