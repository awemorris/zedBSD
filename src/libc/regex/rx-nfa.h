/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running the programs: the leftmost match over the subject, and the sets of
 * positions over a window.
 */

#ifndef SRC_LIBC_REGEX_RX_NFA_H
#define SRC_LIBC_REGEX_RX_NFA_H

#include "src/libc/regex/rx-prog.h"
#include "src/libc/regex/rx-text.h"

/* What __zed_rx_leftmost looks for. */
enum zed_rx_find {
	ZED_RX_FIND_ANY,      /* whether there is a match at all (start and end are one match) */
	ZED_RX_FIND_START,    /* the leftmost start (end is that of some match from it) */
	ZED_RX_FIND_LONGEST   /* the leftmost start and the longest end from it */
};

/*
 * Runs program number over the subject, starting threads at every character
 * start from from (subject start <= from <= end) on, as design 6.3.  sets is
 * the tree's set table.  Stores the match's byte offsets and the character
 * before the start (ZED_RX_CODE_NONE at the subject's start).  Returns REG_OK,
 * REG_NOMATCH, or REG_ESPACE.  Time O(characters x instructions), memory
 * O(instructions).
 */
int __zed_rx_leftmost(const struct zed_rx_pool *pool, size_t number, const struct zed_rx_set *sets, const struct zed_rx_subject *subject, size_t from, enum zed_rx_find find, size_t *start, size_t *end, zed_rx_code *before);

/*
 * Runs program number over the window positions low .. high (low <= high <=
 * window count), upward for a forward program and downward for a backward
 * one, starting a thread at entry at every position in seeds, and sets in
 * accept the positions where a thread reaches exit (a thread at exit goes no
 * further; exit may be the program's MATCH).  The run stops early when no
 * thread is alive and no seed is left ahead; *reached is the last position
 * processed.  accept is cleared over low .. *reached (upward) or *reached ..
 * high (downward) only; the caller looks only there.  seeds and accept have
 * window count + 1 positions.  When work is not NULL, the sum over the
 * processed positions of the threads alive there is added to it (design
 * 6.6).  Returns REG_OK or REG_ESPACE.
 */
int __zed_rx_sweep(const struct zed_rx_pool *pool, size_t number, size_t entry, size_t exit, const struct zed_rx_set *sets, const struct zed_rx_window *window, const struct zed_rx_subject *subject, const struct zed_rx_bits *seeds, size_t low, size_t high, struct zed_rx_bits *accept, size_t *reached, unsigned long *work);

#endif
