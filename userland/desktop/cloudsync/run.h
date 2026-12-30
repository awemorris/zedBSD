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

const struct ol_service *cl_services(size_t *count);	/* services.c: where each service is */

int cl_run_begin(struct ol_worker *worker);		/* a kind's functions; see ol_daemon_kind */
void cl_run_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
void cl_run_end(struct ol_worker *worker);
int cl_run_forget(struct ol_worker *worker);		/* EBUSY while anything of the user's is only here, or the mount is in use */
const struct ol_queue_ops *cl_run_queue_ops(void);
int cl_run_mounts(struct mj_value *answer);		/* {"mounts":[...]}: from any thread, without the disk */

#endif
