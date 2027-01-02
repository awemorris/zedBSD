/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Dependency ordering and patch coalescing for queued cloud changes.
 */

#ifndef CLOUDSYNC_ORDER_H
#define CLOUDSYNC_ORDER_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/cloudsync/tree.h"

#define CL_JOIN_STUCK	1U	/* the earlier one is blocked, or about to be */
#define CL_JOIN_SENT	2U	/* an earlier try of it may have been accepted */

#define CL_KEEP_BASE	1U
#define CL_KEEP_BYTES	2U

struct cl_order;	/* a copy of every change that is not settled, found by its number, object, parent and name */

/*
 * Read-only view of the service's own item list without queued local edits.
 */
struct cl_order_view {
	int (*at)(void *context, const char *object, const char **parent, const char **name);		/* ENOENT: not at the service */
	int (*holder)(void *context, const char *parent, const char *name, size_t *at, const char **object);	/* who has this name there; ENOENT: no more */
	int (*inside)(void *context, const char *folder, size_t *at, const char **object);			/* straight inside; ENOENT: no more */
	void *context;
};

int cl_order_new(const struct cl_order_view *view, struct cl_order **order);
int cl_order_put(struct cl_order *order, const struct cl_change *change);	/* new, or as it is now; ENOMEM: the index is as before and answers "cannot tell" until it is made anew */
void cl_order_drop(struct cl_order *order, uint64_t seq);
int cl_order_look(struct cl_order *order, const char *object);	/* its place at the service may have changed: its changes are put under the parent and the name of now; none waiting: nothing */
void cl_order_clear(struct cl_order *order);	/* the changes; what became what is kept (on startup, load all became mappings before putting changes) */
int cl_order_became(struct cl_order *order, const char *from, const char *to);	/* callers rebuilding from store must apply all became mappings before putting changes */
int cl_order_of(struct cl_order *order, const char *object, size_t *at, const struct cl_change **change);	/* its changes, the earliest first, under the old name and the new; ENOENT: no more */
uint64_t cl_order_waits(struct cl_order *order, uint64_t seq);	/* the seq of an earlier change it must wait for; 0: none; UINT64_MAX: cannot tell */
int cl_order_early(struct cl_order *order, const char *object, const struct cl_edit *edit);	/* what goes into edit->early, asked under the account's lock just before the change is added */
int cl_order_taken(struct cl_order *order, const char *id, const char *self);	/* 1: id, found at the service by its name, is not self's: a waiting change of another object is about it or replaces it, or another "new-" became it */
uint64_t cl_order_replaced(struct cl_order *order, const char *object);	/* the seq of a change whose "replaces" is this object; 0: none */
int cl_order_join(struct cl_edit *earlier, unsigned how, const struct cl_edit *later, unsigned *keep);	/* 1: earlier now is both; keep: CL_KEEP_BASE, CL_KEEP_BYTES of the earlier one, or neither */
void cl_order_free(struct cl_order *order);

#endif
