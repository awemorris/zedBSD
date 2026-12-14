/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: nullptr_t and unreachable of <stddef.h>.
 *
 * Clauses: 7.21.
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
	status = c23_finish("c23-7-21-stddef");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
