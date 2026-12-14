/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the keywords bool, true, false, alignas, alignof, static_assert and
 * thread_local, and their older spellings.
 *
 * Clauses: 6.4.1.
 */

#include "c23check.h"

/*
 * Runs every group of checks and reports the result.
 */
int
main(void)
{
	int status;

	/* Prints the summary line and gives the exit status. */
	status = c23_finish("c23-6-4-1-keywords");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
