/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search for a match of an expression with back references.
 */

#ifndef SRC_LIBC_REGEX_RX_SEARCH_H
#define SRC_LIBC_REGEX_RX_SEARCH_H

#include "src/libc/regex/rx-memo.h"

/* What __zed_rx_search is asked for. */
enum zed_rx_want {
	ZED_RX_WANT_ANY,      /* whether there is a match (start and end are one match) */
	ZED_RX_WANT_RANGE,    /* where the match is */
	ZED_RX_WANT_GROUPS    /* where the match and its groups are */
};

/*
 * Looks in the window of the context for the leftmost match of the root,
 * making the choices of __zed_rx_resolve in the same order and going back
 * when a back reference does not match.  On success stores the window
 * positions of the match, sets every group with ZED_RX_WANT_GROUPS, and
 * returns REG_OK.  Returns REG_NOMATCH when there is none, and REG_ESPACE
 * only when memory runs out.  A tree without back references gives what
 * __zed_rx_resolve gives.  The window ends where the subject ends.
 */
int __zed_rx_search(struct zed_rx_context *context, enum zed_rx_want want, size_t *start, size_t *end);

#endif
