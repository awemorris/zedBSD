/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud synchronization engine connecting cl_account, cl_remote, ol_sync_run,
 * and ol_queue_run (engine.h).
 */

#ifndef CLOUDSYNC_ENGINE_H
#define CLOUDSYNC_ENGINE_H

#include <stdint.h>

struct cl_account;
struct cl_edit;
struct cl_line;
struct ol_change;
struct ol_outcome;
struct ol_queue_ops;

/*
 * A whole list of the service as far as it is committed or being committed:
 * how far the first fetch of an account, or a fetch of everything again, is.
 */
struct cl_list_state {
	int open;		/* 1: not through */
	int64_t done;
	int64_t total;		/* the items of the whole list before; -1: there was none */
};

const struct ol_queue_ops *cl_engine_queue_ops(void);
void cl_engine_set_line(struct cl_line *line);

int cl_engine_add(struct cl_account *account, struct ol_change *change, struct cl_edit *edit, uint64_t *seq);
int cl_engine_link(struct cl_account *account, const char *payload, uint64_t size, char uuid[37]);	/* a new uuid, and payload/<uuid> is the same file as payload/<payload>; the directory is on the disk */
int cl_engine_round(struct cl_account *account, struct cl_line *line, int *again, struct ol_outcome *outcome);
int cl_engine_sender_step(struct cl_account *account, struct cl_line *line, int64_t *next_time, int *again);
int cl_engine_sender_loop(struct cl_account *account, struct cl_line *line);
uint64_t cl_engine_confirmed(const struct cl_account *account, uint64_t seq);	/* the bytes of a change's upload the service has, 0 while none is known; with the account locked */
int cl_engine_list_load(struct cl_account *account);	/* reads the table's record once the account is open; 0 or an errno */
void cl_engine_list(const struct cl_account *account, struct cl_list_state *list);	/* with the account locked */
void cl_engine_conflict_name(const struct cl_account *account, const char *base_name, int folder, unsigned index, char out[256]);

#endif
