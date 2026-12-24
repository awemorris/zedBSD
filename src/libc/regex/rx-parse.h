/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parser of basic and extended regular expressions.
 */

#ifndef SRC_LIBC_REGEX_RX_PARSE_H
#define SRC_LIBC_REGEX_RX_PARSE_H

#include "src/libc/regex/rx-tree.h"

/*
 * Parses pattern under cflags (REG_EXTENDED, REG_ICASE, REG_NEWLINE,
 * REG_MINIMAL) into tree, which must be empty (from __zed_rx_tree_init with
 * the same cflags).  On success sets root and group_count and returns REG_OK;
 * __zed_rx_tree_finish is not yet called.  On failure returns the error value
 * of regcomp and the tree still owns what was made (the caller frees it).
 * Reads collating names with __zed_collate_symbol and __zed_collate_equiv of
 * the locale in use.  Any byte string ends in finite time.
 */
int __zed_rx_parse(struct zed_rx_tree *tree, const char *pattern);

#endif
