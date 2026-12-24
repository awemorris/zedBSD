/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running the programs over the subject and over a window.
 */

#include "src/libc/regex/rx-nfa.h"

#include <string.h>

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_leftmost(const struct zed_rx_pool *pool, size_t number,
		const struct zed_rx_set *sets, const struct zed_rx_subject *subject,
		size_t from, enum zed_rx_find find, size_t *start, size_t *end,
		zed_rx_code *before)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
	(void)number;
	(void)sets;
	(void)subject;
	(void)from;
	(void)find;
	(void)start;
	(void)end;
	(void)before;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_sweep_work_init(struct zed_rx_sweep_work *work)
{
	/* Empty tables have no room. */
	memset(work, 0, sizeof *work);
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_sweep_work_free(struct zed_rx_sweep_work *work)
{
	/* The tables are left empty. */
	memset(work, 0, sizeof *work);
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_sweep(const struct zed_rx_pool *pool, size_t number, size_t entry,
		size_t exit, const struct zed_rx_set *sets,
		const struct zed_rx_window *window, const struct zed_rx_subject *subject,
		const struct zed_rx_bits *seeds, size_t low, size_t high,
		struct zed_rx_bits *accept, size_t *reached,
		struct zed_rx_sweep_work *work)
{
	/* The arguments are not used until the function is written. */
	(void)pool;
	(void)number;
	(void)entry;
	(void)exit;
	(void)sets;
	(void)window;
	(void)subject;
	(void)seeds;
	(void)low;
	(void)high;
	(void)accept;
	(void)reached;
	(void)work;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}
