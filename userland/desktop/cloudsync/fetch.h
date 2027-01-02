/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The transfers of one account: bytes from the service (or from a payload not
 * sent yet) into the files the mount has handed over.
 */

#ifndef CLOUDSYNC_FETCH_H
#define CLOUDSYNC_FETCH_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/remote.h"

/* How many files may be being fetched while more of those asked for (cl_fetch_ask) still wait. */
#define CL_FETCH_ASKED_JOBS	8U

struct cl_mount;
struct cl_open;

/*
 * The transfers of one account: three threads, one kept for what a program
 * waits for.
 */
struct cl_fetch;

/*
 * What cl_fetch_open is given.
 */
struct cl_fetch_options {
	struct cl_mount *mount;
	struct cl_line lines[3];		/* one thread's each */
};

/*
 * One file to bring, asked for by the user.
 */
struct cl_fetch_ask {
	uint64_t node;			/* its number in the tree */
	uint64_t size;
};

/* The files asked for with cl_fetch_whole since none waited. */
struct cl_fetch_batch {
	uint64_t files;			/* that came */
	uint64_t all;			/* and that wait, in the queue too */
	uint64_t done;			/* bytes here of all of them */
	uint64_t total;
};

/* One file asked for whose fetch has begun; the ones in the queue have no row. */
struct cl_fetch_row {
	uint64_t number;		/* grows with each asked */
	uint64_t node;
	uint64_t size;
	uint64_t done;
};

int cl_fetch_open(const struct cl_fetch_options *options, struct cl_fetch **fetch);
void cl_fetch_close(struct cl_fetch *fetch);	/* cancels, ends every wait with ECANCELED, joins the threads */
int cl_fetch_want(struct cl_fetch *fetch, struct cl_open *open, uint64_t offset, uint64_t length, void (*done)(void *context, int error), void *context);	/* 0: done is called once, on a thread of fetch; else it is not */
int cl_fetch_whole(struct cl_fetch *fetch, const char *object, void (*done)(void *context, int error), void *context);	/* the user asked for it; the file need not be open; not with the account locked */
int cl_fetch_ask(struct cl_fetch *fetch, const struct cl_fetch_ask *asks, size_t count, int (*begin)(void *context, struct cl_fetch *fetch, const char *object), const char *account);	/* queued behind the ones there; begin asks cl_fetch_whole for one, on a thread of fetch, with the account id; not with the account locked */
void cl_fetch_unask(struct cl_fetch *fetch, const uint64_t *nodes, size_t count);	/* takes them off the queue; nodes NULL: every one */
void cl_fetch_hold(struct cl_fetch *fetch, int held);		/* 1: no queued file begins (the account is paused) */
void cl_fetch_rest(struct cl_fetch *fetch, int64_t milliseconds);	/* none begins for that long (no network) */
void cl_fetch_settle(struct cl_fetch *fetch);	/* waits until the file being begun now has its want; nothing may be held */
size_t cl_fetch_jobs_locked(const struct cl_mount *mount);	/* files fetched that no program holds open; with mount->lock held */
void cl_fetch_batch(struct cl_fetch *fetch, struct cl_fetch_batch *batch);	/* starts over once none waits; the account's keeper alone calls it; not with the account locked */
int cl_fetch_rows(struct cl_fetch *fetch, struct cl_fetch_row **rows, size_t *count);	/* malloc'd, by number; not with the account locked */

#endif
