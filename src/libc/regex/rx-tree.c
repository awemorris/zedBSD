/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree a pattern is parsed into, and the expansion of repetitions.
 */

#include "src/libc/regex/rx-tree.h"

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_tree_init(struct zed_rx_tree *tree, int cflags)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
	(void)cflags;
}

/*
 * Stands in for the function until it is written.
 */
struct zed_rx_node *
__zed_rx_node_new(struct zed_rx_tree *tree, enum zed_rx_kind kind)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
	(void)kind;

	/* Reports that no object is made, as the function is not written yet. */
	return NULL;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_node_add_child(struct zed_rx_node *parent, struct zed_rx_node *child)
{
	/* The arguments are not used until the function is written. */
	(void)parent;
	(void)child;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_tree_add_set(struct zed_rx_tree *tree, struct zed_rx_set *set,
		size_t *number)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
	(void)set;
	(void)number;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
struct zed_rx_node *
__zed_rx_node_copy(struct zed_rx_tree *tree, const struct zed_rx_node *node)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
	(void)node;

	/* Reports that no object is made, as the function is not written yet. */
	return NULL;
}

/*
 * Stands in for the function until it is written.
 */
struct zed_rx_node *
__zed_rx_repeat(struct zed_rx_tree *tree, struct zed_rx_node *body, int min,
		int max, int minimal)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
	(void)body;
	(void)min;
	(void)max;
	(void)minimal;

	/* Reports that no object is made, as the function is not written yet. */
	return NULL;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_tree_finish(struct zed_rx_tree *tree)
{
	/* The arguments are not used until the function is written. */
	(void)tree;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_tree_free(struct zed_rx_tree *tree)
{
	/* The arguments are not used until the function is written. */
	(void)tree;
}
