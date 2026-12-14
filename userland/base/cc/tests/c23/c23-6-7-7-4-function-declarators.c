/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: function declarators: empty parentheses, a lone ellipsis and
 * unnamed parameters.
 *
 * Clauses: 6.7.7.4, 6.9.2, 7.16.1.4.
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
	status = c23_finish("c23-6-7-7-4-function-declarators");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
