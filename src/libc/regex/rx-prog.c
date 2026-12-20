/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The programs made from the tree.
 */

#include "src/libc/regex/rx-prog.h"

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_pool_init(struct zed_rx_pool *pool)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_compile(struct zed_rx_pool *pool, struct zed_rx_tree *tree,
		int backward, int relaxed, size_t *number)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
	(void)tree;
	(void)backward;
	(void)relaxed;
	(void)number;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_plan(struct zed_rx_pool *pool, struct zed_rx_tree *tree)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
	(void)tree;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_pool_free(struct zed_rx_pool *pool)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
}
