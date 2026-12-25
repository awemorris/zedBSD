/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The matcher of an expression with back references that is one straight line:
 * atoms, repeated atoms, assertions, groups and back references one after
 * another.
 */

#ifndef SRC_LIBC_REGEX_RX_CHAIN_H
#define SRC_LIBC_REGEX_RX_CHAIN_H

#include "src/libc/regex/rx-scan.h"
#include "src/libc/regex/rx-tree.h"

/* The most items of a line, and the most groups and depth of its tree. */
#define ZED_RX_CHAIN_ITEMS_MAX 32
#define ZED_RX_CHAIN_GROUPS_MAX 9
#define ZED_RX_CHAIN_DEPTH_MAX 8

/* The steps one start may take before the search takes over. */
#ifndef ZED_RX_CHAIN_STEPS
#define ZED_RX_CHAIN_STEPS 4096U
#endif

/* The steps all the starts may take: this many, and ZED_RX_CHAIN_RATE more for each byte passed. */
#ifndef ZED_RX_CHAIN_TOTAL
#define ZED_RX_CHAIN_TOTAL 16384U
#endif
#ifndef ZED_RX_CHAIN_RATE
#define ZED_RX_CHAIN_RATE 128U
#endif

/* The most repetitions of a run without a limit. */
#define ZED_RX_CHAIN_UNLIMITED 0xffffffffU

/* What an item of the line is. */
enum zed_rx_chain_kind {
	ZED_RX_CHAIN_ATOM,      /* one character of a place */
	ZED_RX_CHAIN_RUN,       /* up to max characters of a place */
	ZED_RX_CHAIN_REF,       /* the text of group value again */
	ZED_RX_CHAIN_ASSERT,    /* the assertion value holds */
	ZED_RX_CHAIN_OPEN,      /* group value begins */
	ZED_RX_CHAIN_CLOSE      /* group value ends */
};

/* One item: value is the place (ATOM, RUN), the group, or the assertion. */
struct zed_rx_chain_item {
	int kind;
	uint32_t value;
	uint32_t max;
};

/* The line of a compiled expression; count 0 when it is not one. */
struct zed_rx_chain {
	size_t count;
	struct zed_rx_chain_item item[ZED_RX_CHAIN_ITEMS_MAX];
};

/*
 * Fills the line of the tree's root, or leaves count 0 when the expression has
 * no back reference, is not a line, or has no scan table.  Allocates nothing.
 */
void __zed_rx_chain_make(struct zed_rx_chain *chain, const struct zed_rx_tree *tree, const struct zed_rx_pool *pool, const struct zed_rx_scan *scan);

/*
 * Tries the starts from *from on.  Returns REG_OK with the match in start and
 * end (with want ZED_RX_WANT_GROUPS also the byte offsets of groups
 * 1 .. ZED_RX_CHAIN_GROUPS_MAX in group_start and group_end, ZED_RX_UNSET for
 * those that did not take part), REG_NOMATCH, or ZED_RX_SEARCH_LONG with *from
 * the start still to be tried when the line costs too much.  want is an enum
 * zed_rx_want.  group_start and group_end have ZED_RX_CHAIN_GROUPS_MAX + 1
 * entries.
 */
int __zed_rx_chain_run(const struct zed_rx_chain *chain, const struct zed_rx_scan *scan, const struct zed_rx_pool *pool, const struct zed_rx_set *sets, int icase, const struct zed_rx_subject *subject, size_t *from, int want, size_t *start, size_t *end, size_t *group_start, size_t *group_end);

#endif
