/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The threads that make the calls into a backend, and the queue of what they
 * are to do.  A job waits in one of two lanes: the short questions about one
 * name, and the long ones.  Some threads take only the short lane, so that a
 * large list or read never keeps a name waiting.
 */

#ifndef REMOTEFILES_WORK_H
#define REMOTEFILES_WORK_H

/* Which queue a job waits in. */
enum rf_lane {
	RF_LANE_NAME,		/* short: one name's attributes; two threads take only these */
	RF_LANE_BULK		/* a list, or bytes */
};

/* One thing a worker is to do; the maker embeds it in what the job works on. */
struct rf_job {
	void (*run)(struct rf_job *job);	/* may free the job */
	enum rf_lane lane;
	struct rf_job *next;			/* the work's own */
};

struct rf_work;

int rf_work_open(unsigned threads, unsigned names_only, struct rf_work **work);	/* 0 or an errno */
int rf_work_add(struct rf_work *work, struct rf_job *job);	/* 0, or ECANCELED once closing: the job is not run */
void rf_work_close(struct rf_work *work);			/* runs what waits, then joins the threads */

#endif
