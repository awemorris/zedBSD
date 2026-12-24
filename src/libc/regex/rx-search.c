/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search for matches with back references.
 */

#include "src/libc/regex/rx-search.h"

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_search(struct zed_rx_context *context, enum zed_rx_want want,
		size_t *start, size_t *end)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)want;
	(void)start;
	(void)end;

	/* Reports that nothing matches, as the function is not written yet. */
	return REG_NOMATCH;
}
