/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What an application reads of its accounts: the account directories a kind
 * has, and the changes of one account that wait to reach its service.
 *
 * An application never writes these.  A change moves from incoming/ (put by
 * the application) to q/ (taken by the daemon) to done, and the daemon may
 * move it while the application reads, so the order of reading matters:
 * ol_pending_read() owns it, and every application reads through it.
 */

#ifndef LIBONLINE_PENDING_H
#define LIBONLINE_PENDING_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The changes of an account that wait, as an application sees them: those
 * the daemon took, in the order of its queue, then those it has not taken.
 * A change of an object made since it was put names the object's key.
 */
struct ol_pending {
	struct ol_change *changes;
	size_t count;
	uint64_t serial;	/* of the table they were read with */
};

/*
 * Reads incoming/, then what the daemon wrote to the table, then its queue,
 * in this order: a change that moves on meanwhile is seen at least once, and
 * is told once.  db is a reader's handle and is refreshed here.
 */
int ol_pending_read(struct ol_db *db, const char *directory, struct ol_pending *pending);	/* pending is empty on an error */
int ol_pending_same(const struct ol_pending *a, const struct ol_pending *b);			/* 1: the same changes in the same states, and the same serial */
void ol_pending_clear(struct ol_pending *pending);

/* An account a daemon keeps, as its directory tells it. */
struct ol_card {
	char id[33];		/* the name of the directory */
	unsigned service;	/* KL_ONLINE_SERVICE_* */
	int extra;		/* one of the kind's own, unknown to accountd */
	char address[321];
};

/* The accounts under a kind's directory (ol_kind_directory), by id; at most 64. */
int ol_cards_read(const char *kind_directory, struct ol_card **cards, size_t *count);	/* no such directory: none, and 0 */

#endif
