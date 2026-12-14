/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: labels before declarations and at the end of a compound statement.
 *
 * Clauses: 6.8.2, 6.8.3.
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
	status = c23_finish("c23-6-8-labels");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
