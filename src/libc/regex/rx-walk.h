/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table that finds the groups of a match whose ends are known, when there
 * is only one way to divide it.
 */

#ifndef SRC_LIBC_REGEX_RX_WALK_H
#define SRC_LIBC_REGEX_RX_WALK_H

#include "src/libc/regex/rx-scan.h"

/* The most positions of a match whose sets a walk keeps on the stack. */
#ifndef ZED_RX_WALK_LOCAL
#define ZED_RX_WALK_LOCAL 128
#endif

/* The most places and groups of a table; the sets of places are two words. */
#define ZED_RX_WALK_PLACES_MAX 64
#define ZED_RX_WALK_GROUPS_MAX 15

/* The most edges and operations of a table. */
#ifndef ZED_RX_WALK_EDGES_MAX
#define ZED_RX_WALK_EDGES_MAX 1024U
#endif
#ifndef ZED_RX_WALK_OPS_MAX
#define ZED_RX_WALK_OPS_MAX 4096U
#endif

/* A set of places: bit p of the two words is place p. */
struct zed_rx_places {
	uint32_t word[2];
};

/* What is written into the groups on the way of an edge. */
struct zed_rx_walk_op {
	unsigned char mark;    /* zed_rx_mark */
	uint32_t low;          /* the group; UNSET: the first group */
	uint32_t high;         /* UNSET: one past the last group */
};

/* One way from a place (or from the start) to the next place or the end. */
struct zed_rx_walk_edge {
	uint32_t to;           /* place number, or ZED_RX_SCAN_MATCH */
	uint32_t op_first;
	uint32_t op_count;
};

/*
 * The table of a forward program, made by regcomp and only read by regexec.
 * A table that was not made has count 0.
 */
struct zed_rx_walk {
	size_t count;                      /* places; 0: no table */
	struct zed_rx_places last;         /* the places a match can end after */
	struct zed_rx_places *takes;       /* 128: the places that take each character below 128; owned */
	struct zed_rx_places *previous;    /* per place, the places that lead to it; owned */
	uint32_t *first;                   /* count + 2: the edges of each place, then of the start; owned */
	struct zed_rx_walk_edge *edge;     /* owned */
	struct zed_rx_walk_op *op;         /* owned */
};

/*
 * Makes the table from the forward program that scan's table was made of.  An
 * expression it cannot describe leaves count 0 and returns REG_OK; a failed
 * allocation returns REG_ESPACE and count 0.  walk must not hold a table; the
 * caller checks the number of groups and that there is no back reference.
 */
int __zed_rx_walk_make(struct zed_rx_walk *walk, const struct zed_rx_scan *scan, const struct zed_rx_pool *pool);

/* Frees a table; it is then empty.  walk may be empty. */
void __zed_rx_walk_free(struct zed_rx_walk *walk);

/*
 * For the match known to run from start to end, writes the byte offsets of
 * groups 1 .. group_count (ZED_RX_UNSET for those that did not take part) into
 * group_start and group_end and stores 1 in decided, when there is only one way
 * to divide the match; else stores 0.  walk->count is not 0.  Returns REG_OK
 * or REG_ESPACE.
 */
int __zed_rx_walk_run(const struct zed_rx_walk *walk, const struct zed_rx_scan *scan, const struct zed_rx_pool *pool, const struct zed_rx_set *sets, const struct zed_rx_subject *subject, size_t start, size_t end, size_t *group_start, size_t *group_end, size_t group_count, int *decided);

#endif
