/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree of the names one mount has told the kernel about.  Each node has a
 * number the kernel holds it by, which is never used again while the mount
 * lasts, and can be found by that number or by its folder and name.
 *
 * The tree takes no lock: the caller holds one around every call, the same one
 * that guards what it keeps about the nodes.
 *
 * The tree keeps at most about `most` nodes.  rf_tree_settle lets go of the
 * least recently used ones that nothing holds; a number that was let go of is
 * ESTALE, and the kernel looks the name up again.  Nothing is refused for
 * being over the limit.
 */

#ifndef REMOTEFILES_NODE_H
#define REMOTEFILES_NODE_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"

struct rf_tree;

/*
 * One name of the server.  It lives until it is let go of by rf_tree_settle or
 * rf_tree_close; a node taken out of the tree stays while uses or pinned is
 * not 0.
 */
struct rf_node {
	uint64_t number;
	struct rf_node *parent;		/* NULL: the top, or one that is out of the tree */
	char *name;
	enum rf_kind kind;
	unsigned uses;			/* files and folders open on it; the caller counts */
	unsigned pinned;		/* what is not sent yet holds it; the caller counts */
	void *data;			/* the caller's, released with release */

	/* what follows is the tree's own */
	struct rf_node *first_child;
	struct rf_node *next_sibling;
	struct rf_node *previous_sibling;
	struct rf_node *number_next;
	struct rf_node *name_next;
	struct rf_node *older;
	struct rf_node *newer;
};

int rf_tree_open(uint64_t boot_seconds, size_t most, void (*release)(void *data), struct rf_tree **tree);	/* 0 or ENOMEM */
void rf_tree_close(struct rf_tree *tree);
struct rf_node *rf_tree_top(struct rf_tree *tree);
int rf_tree_find(struct rf_tree *tree, uint64_t number, struct rf_node **node);	/* 0 or ESTALE; counts as a use for the order */
struct rf_node *rf_tree_child(struct rf_tree *tree, struct rf_node *folder, const char *name);	/* NULL: not known */
/* The node of a name in a folder, made if it is new; one of another kind under the name is dropped first. */
int rf_tree_add(struct rf_tree *tree, struct rf_node *folder, const char *name, enum rf_kind kind, struct rf_node **node);
int rf_tree_path(const struct rf_tree *tree, const struct rf_node *node, char *path, size_t size);	/* 0, ENAMETOOLONG or ENOENT (out of the tree) */
/* Renames a node, dropping what had the new name; EINVAL under itself or for the top. */
int rf_tree_move(struct rf_tree *tree, struct rf_node *node, struct rf_node *folder, const char *name);
void rf_tree_drop(struct rf_tree *tree, struct rf_node *node);	/* out of the tree with all below; gone when nothing uses it */
void rf_tree_settle(struct rf_tree *tree);			/* lets go of the oldest beyond most, and of the dropped that nothing uses */
size_t rf_tree_count(const struct rf_tree *tree);		/* every node held, the top and the dropped included */

#endif
