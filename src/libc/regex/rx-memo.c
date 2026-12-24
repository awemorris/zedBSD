/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the search for back references remembers: its goals, visited states and sets.
 */

#include "src/libc/regex/rx-memo.h"

#include <string.h>

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_goals_init(struct zed_rx_goals *goals)
{
	/* An empty table holds nothing. */
	memset(goals, 0, sizeof *goals);
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_goals_intern(struct zed_rx_goals *goals,
		const struct zed_rx_goal *goal, uint32_t *number)
{
	/* The arguments are not used until the function is written. */
	(void)goals;
	(void)goal;
	(void)number;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_goals_free(struct zed_rx_goals *goals)
{
	/* The table is left empty. */
	memset(goals, 0, sizeof *goals);
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_visited_init(struct zed_rx_visited *visited, size_t width)
{
	/* The width is not used until the function is written. */
	(void)width;

	/* An empty set holds nothing. */
	memset(visited, 0, sizeof *visited);
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_visited_add(struct zed_rx_visited *visited, const uint32_t *state,
		enum zed_rx_known *known)
{
	/* The arguments are not used until the function is written. */
	(void)visited;
	(void)state;
	(void)known;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_visited_pass(struct zed_rx_visited *visited, const uint32_t *state)
{
	/* The arguments are not used until the function is written. */
	(void)visited;
	(void)state;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_visited_clear(struct zed_rx_visited *visited)
{
	/* The arguments are not used until the function is written. */
	(void)visited;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_visited_free(struct zed_rx_visited *visited)
{
	/* The set is left empty. */
	memset(visited, 0, sizeof *visited);
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_memo_init(struct zed_rx_memo *memo, struct zed_rx_context *context)
{
	/* The context is not used until the function is written. */
	(void)context;

	/* Leaves the memo empty. */
	memset(memo, 0, sizeof *memo);

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_memo_ends(struct zed_rx_memo *memo, const struct zed_rx_node *node,
		size_t start, const struct zed_rx_bits **ends)
{
	/* The arguments are not used until the function is written. */
	(void)memo;
	(void)node;
	(void)start;
	(void)ends;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_memo_starts(struct zed_rx_memo *memo, const struct zed_rx_node *node,
		size_t child, size_t end, const struct zed_rx_bits **starts)
{
	/* The arguments are not used until the function is written. */
	(void)memo;
	(void)node;
	(void)child;
	(void)end;
	(void)starts;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_memo_free(struct zed_rx_memo *memo)
{
	/* The memo is left empty. */
	memset(memo, 0, sizeof *memo);
}
