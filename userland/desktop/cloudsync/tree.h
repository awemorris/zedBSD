/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pure visible cloud hierarchy derived from remote items, pending queue edits,
 * and active local writes.
 */

#ifndef CLOUDSYNC_TREE_H
#define CLOUDSYNC_TREE_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/cloudsync/item.h"

/*
 * Pending queue entry as supplied to the tree and order modules.
 *
 * held: 0 continues normally, 1 blocked with an auto-retried word,
 * 2 blocked with a word requiring user action or non-auto error.
 */
struct cl_change {
	uint64_t seq;
	const char *object;
	const struct cl_edit *edit;
	uint64_t size;
	int sending;
	unsigned held;
};

/*
 * Resolved visible directory entry exposed by the cloud tree.
 */
struct cl_seen {
	uint64_t node;			/* its number for as long as the program runs; 1: the top */
	const char *object;
	const char *parent;
	const char *name;		/* name: as shown */
	unsigned kind;
	uint64_t size;
	int64_t modified;
	const char *version;
	const char *url;
	int read_only;
	unsigned waiting;		/* changes and a write: not at the service yet */
};

struct cl_tree;

int cl_tree_new(const char *root, uint64_t start, struct cl_tree **tree);	/* root: the id of the service's top folder; start: how many times this account was begun, the high half of every number */
int cl_tree_put(struct cl_tree *tree, const char *object, const struct cl_item *item, const struct cl_change *changes, size_t count, const struct cl_write *write);	/* all that is known of one object now; item NULL: not at the service. An object that became another: nothing is done, ask about the other */
int cl_tree_find(struct cl_tree *tree, const char *parent, const char *name, struct cl_seen *seen);	/* ENOENT; the bytes of the name as they are */
int cl_tree_get(struct cl_tree *tree, const char *object, struct cl_seen *seen);			/* ENOENT: not to be seen */
int cl_tree_node(struct cl_tree *tree, uint64_t node, struct cl_seen *seen);				/* ENOENT */
int cl_tree_renumber(struct cl_tree *tree, const char *object);		/* a new number for the name; the old one stays with the program that has it open */
int cl_tree_take(struct cl_tree *tree, const char *object, uint64_t node);	/* the name goes on under a number given before, which a program still has open; EEXIST: another name has it */
int cl_tree_became(struct cl_tree *tree, const char *from, const char *to);	/* a new thing got its id: "to" takes the number, and from now on "from" means "to" wherever it is said. Callers rebuilding from store must apply all became mappings before calling cl_tree_put */
int cl_tree_forked(struct cl_tree *tree, const char *object, const char *fresh);	/* a conflict: the user's bytes go on as another thing, which takes the number; object, still at the service, gets a new one. Nothing else is remembered */
int cl_tree_each(struct cl_tree *tree, const char *parent, size_t *at, struct cl_seen *seen);		/* in the order of the shown names */
int cl_tree_below(struct cl_tree *tree, const char *object, const char *folder);			/* 1: object is folder or under it */
int cl_tree_path(struct cl_tree *tree, const char *object, char *path, size_t room);			/* from the top, with '/' */
uint64_t cl_tree_changed(struct cl_tree *tree, const char *parent);	/* grows when what a folder shows changed */
size_t cl_tree_count(const struct cl_tree *tree);
void cl_tree_again(struct cl_tree *tree);	/* begin: every object is to be put again; became mappings are kept (on startup, load all became mappings before putting objects) */
int cl_tree_again_end(struct cl_tree *tree);	/* what was not put is gone; the numbers of the others stay */
void cl_tree_free(struct cl_tree *tree);

int cl_tree_service_at(void *context, const char *object, const char **parent, const char **name);
int cl_tree_service_holder(void *context, const char *parent, const char *name, size_t *at, const char **object);	/* each that has the name there, in no order; *at: 0 first, then as it was left, while the tree does not change */
int cl_tree_service_inside(void *context, const char *folder, size_t *at, const char **object);	/* the same for all in a folder */

#endif
