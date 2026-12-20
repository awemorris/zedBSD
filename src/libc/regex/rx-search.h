/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search of design 6.6, for trees with back references.
 */

#ifndef SRC_LIBC_REGEX_RX_SEARCH_H
#define SRC_LIBC_REGEX_RX_SEARCH_H

#include "src/libc/regex/rx-resolve.h"

/*
 * Looks for a match of the root from start ending in targets, choosing in the
 * order of the resolver and going back on failure.  On success stores the end,
 * sets every group and returns REG_OK.  Returns REG_NOMATCH when there is
 * none, and REG_ESPACE when memory runs out or the depth or the steps pass
 * ZED_RX_SEARCH_DEPTH_MAX or ZED_RX_SEARCH_STEPS_MAX.
 */
int __zed_rx_search(struct zed_rx_context *context, size_t start, const struct zed_rx_bits *targets, size_t *end);

#endif
