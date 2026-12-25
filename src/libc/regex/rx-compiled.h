/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What regcomp makes and regexec reads; regex_t's __compiled points to it.
 */

#ifndef SRC_LIBC_REGEX_RX_COMPILED_H
#define SRC_LIBC_REGEX_RX_COMPILED_H

#include "src/libc/regex/rx-prog.h"
#include "src/libc/regex/rx-chain.h"
#include "src/libc/regex/rx-scan.h"
#include "src/libc/regex/rx-text.h"
#include "src/libc/regex/rx-walk.h"

#include <regex.h>

struct zed_rx_compiled {
	/* The tree (finished), with its sets. */
	struct zed_rx_tree tree;

	/* The programs ZED_RX_FORWARD (also the scan program) and ZED_RX_BACKWARD. */
	struct zed_rx_pool pool;

	/* The table the scan of the forward program uses; empty when it has none. */
	struct zed_rx_scan scan;

	/* The table that divides a match into its groups; empty when it has none. */
	struct zed_rx_walk walk;

	/* The line of an expression with back references; empty when it is not one. */
	struct zed_rx_chain chain;

	/* The cflags of regcomp. */
	int cflags;
};

/*
 * The match of regexec over a subject: fills pmatch[0 .. nmatch - 1] as
 * POSIX.1-2024 XSH regcomp describes and returns REG_OK, or returns
 * REG_NOMATCH or REG_ESPACE with pmatch unchanged.  nmatch is already 0 for
 * REG_NOSUB.  force_search 1 uses the search of rx-search.h even without back
 * references (for tests).
 */
int __zed_rx_match(const struct zed_rx_compiled *compiled, const struct zed_rx_subject *subject, size_t nmatch, regmatch_t *pmatch, int force_search);

#endif
