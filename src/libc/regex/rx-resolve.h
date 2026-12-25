/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Choosing the parts of a match: the context of one match, the sets of ends
 * and starts, and the resolver for expressions without back references.
 */

#ifndef SRC_LIBC_REGEX_RX_RESOLVE_H
#define SRC_LIBC_REGEX_RX_RESOLVE_H

#include "src/libc/regex/rx-compiled.h"
#include "src/libc/regex/rx-nfa.h"

/* A group that did not take part. */
#define ZED_RX_UNSET ((size_t)-1)

/* What one match works with; made by __zed_rx_context_init, freed by __zed_rx_context_free. */
struct zed_rx_context {
	const struct zed_rx_compiled *compiled;
	const struct zed_rx_subject *subject;
	const struct zed_rx_window *window;

	/* Window positions of each group 0 .. group_count (ZED_RX_UNSET when it did not take part); owned. */
	size_t *group_start;
	size_t *group_end;

	/* The tables of every sweep of this match. */
	struct zed_rx_sweep_work work;
};

/* Makes a context with every group unset.  Returns REG_OK or REG_ESPACE (the context is then empty). */
int __zed_rx_context_init(struct zed_rx_context *context, const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, const struct zed_rx_window *window);

/* Frees a context; it may be empty. */
void __zed_rx_context_free(struct zed_rx_context *context);

/* Unsets the groups low .. high - 1. */
void __zed_rx_context_unset(struct zed_rx_context *context, size_t low, size_t high);

/*
 * Stores in ends (window count + 1 positions, cleared first) the positions k,
 * start <= k <= high, where node matches start .. k, with the forward program
 * from the node's entry to its exit.  *reached is the last position the
 * program got to: below high no way was left to go on.  Returns REG_OK or
 * REG_ESPACE.
 */
int __zed_rx_ends(struct zed_rx_context *context, const struct zed_rx_node *node, size_t start, size_t high, struct zed_rx_bits *ends, size_t *reached);

/*
 * Stores in starts (cleared first) the positions p >= low where node matches
 * p .. t for some t in targets, with the backward program from the node's
 * entry to its exit.  No target is above high.  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_starts(struct zed_rx_context *context, const struct zed_rx_node *node, const struct zed_rx_bits *targets, size_t low, size_t high, struct zed_rx_bits *starts);

/*
 * The resolver for a tree without back references: given that the root
 * matches start .. t for some t in targets, chooses the end and sets every
 * group.  Stores the end.  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_resolve(struct zed_rx_context *context, size_t start, const struct zed_rx_bits *targets, size_t *end);

#endif
