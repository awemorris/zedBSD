/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the places where characters are taken, and the scan that finds
 * the leftmost match with it.
 */

#ifndef SRC_LIBC_REGEX_RX_SCAN_H
#define SRC_LIBC_REGEX_RX_SCAN_H

#include "src/libc/regex/rx-nfa.h"

/* The number of the end of the program, where a place number is expected. */
#define ZED_RX_SCAN_MATCH 0xffffffffU

/* The most places of a table; an expression with more is scanned without one. */
#ifndef ZED_RX_SCAN_PLACES_MAX
#define ZED_RX_SCAN_PLACES_MAX 4096U
#endif

/* The most places whose lists a scan keeps on the stack. */
#ifndef ZED_RX_SCAN_LOCAL
#define ZED_RX_SCAN_LOCAL 48
#endif

/*
 * The most edges of the start that the runs of the places are worked out
 * against; with more, no place has a run.
 */
#ifndef ZED_RX_SCAN_STAY_ENTRIES_MAX
#define ZED_RX_SCAN_STAY_ENTRIES_MAX 1024U
#endif

/* One way from a place (or from the start) to the next place or to the end, taking no character. */
struct zed_rx_scan_edge {
	uint32_t to;       /* place number, or ZED_RX_SCAN_MATCH */
	uint32_t needs;    /* bit (assertion - 1) for each assertion on the way */
};

/*
 * One instruction of the forward program that takes a character, and what can
 * come after the character it takes.  The number of a place is the order of
 * its instruction, and is also written into the instruction's other field.
 */
struct zed_rx_scan_place {
	uint32_t inst;          /* the instruction, an index into the pool */
	uint32_t ascii[4];      /* the characters below 128 it takes */
	uint32_t stay[4];       /* characters it can take again and again while it is alone */
	uint32_t covered_by;    /* a place that does all this one does, or ZED_RX_SCAN_MATCH */
	uint32_t first;         /* its edges */
	uint32_t count;
	int matches;            /* 1: an edge to the end needs nothing */
};

/*
 * The table of a forward program, made by regcomp and only read by regexec.
 * A table that was not made has place NULL.
 */
struct zed_rx_scan {
	struct zed_rx_scan_place *place;    /* NULL: no table, use __zed_rx_leftmost; owned */
	size_t count;
	struct zed_rx_scan_edge *edge;      /* owned */
	size_t edge_count;
	uint32_t entry_first;
	uint32_t entry_count;
	uint32_t kinds;         /* every assertion some edge needs */
	uint32_t first[4];      /* the characters below 128 a match can begin with */
	int first_wide;         /* 1: it can begin with another character */
	int always;             /* 1: an entry edge goes to the end, so a match may be empty anywhere */
};

/*
 * Makes the table of the forward program of pool (number ZED_RX_FORWARD), and
 * writes the place numbers into the instructions.  sets is the tree's set
 * table, newline tells whether REG_NEWLINE was given to regcomp.  An expression
 * too large for a table gives an empty one (place NULL) and REG_OK; a failed
 * allocation gives REG_ESPACE and an empty table.  scan must not hold a table.
 */
int __zed_rx_scan_make(struct zed_rx_scan *scan, struct zed_rx_pool *pool, const struct zed_rx_set *sets, int newline);

/* Frees a table; it is then empty.  scan may be empty. */
void __zed_rx_scan_free(struct zed_rx_scan *scan);

/*
 * The same answer as __zed_rx_leftmost of the forward program from the
 * subject's start, found with the table (scan->place is not NULL).  Returns
 * REG_OK, REG_NOMATCH, or REG_ESPACE.
 */
int __zed_rx_scan_run(const struct zed_rx_scan *scan, const struct zed_rx_pool *pool, const struct zed_rx_set *sets, const struct zed_rx_subject *subject, enum zed_rx_find find, size_t *start, size_t *end, zed_rx_code *before);

#endif
