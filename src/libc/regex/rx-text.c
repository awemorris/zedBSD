/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The subject of a match, its window of characters, and the conditions of the anchors.
 */

#include "src/libc/regex/rx-text.h"

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_window_load(struct zed_rx_window *window,
		const struct zed_rx_subject *subject, size_t from, size_t to,
		zed_rx_code before)
{
	/* The arguments are not used until the function is written. */
	(void)window;
	(void)subject;
	(void)from;
	(void)to;
	(void)before;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_window_free(struct zed_rx_window *window)
{
	/* The arguments are not used until the function is written. */
	(void)window;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_assert_holds(int assertion, zed_rx_code previous, zed_rx_code next,
		int at_start, int at_end, const struct zed_rx_subject *subject)
{
	/* The arguments are not used until the function is written. */
	(void)assertion;
	(void)previous;
	(void)next;
	(void)at_start;
	(void)at_end;
	(void)subject;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}
