/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Choosing the parts of a match without back references.
 */

#include "src/libc/regex/rx-resolve.h"

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_context_init(struct zed_rx_context *context,
		const struct zed_rx_compiled *compiled,
		const struct zed_rx_subject *subject, const struct zed_rx_window *window)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)compiled;
	(void)subject;
	(void)window;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_context_free(struct zed_rx_context *context)
{
	/* The arguments are not used until the function is written. */
	(void)context;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_context_unset(struct zed_rx_context *context, size_t low,
		size_t high)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)low;
	(void)high;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_ends(struct zed_rx_context *context, const struct zed_rx_node *node,
		size_t start, size_t high, struct zed_rx_bits *ends)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)node;
	(void)start;
	(void)high;
	(void)ends;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_starts(struct zed_rx_context *context,
		const struct zed_rx_node *node, const struct zed_rx_bits *targets,
		size_t low, size_t high, struct zed_rx_bits *starts)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)node;
	(void)targets;
	(void)low;
	(void)high;
	(void)starts;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_resolve(struct zed_rx_context *context, size_t start,
		const struct zed_rx_bits *targets, size_t *end)
{
	/* The arguments are not used until the function is written. */
	(void)context;
	(void)start;
	(void)targets;
	(void)end;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}
