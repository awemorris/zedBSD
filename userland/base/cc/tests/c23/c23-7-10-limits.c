/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: BITINT_MAXWIDTH of <limits.h>.
 *
 * Clauses: 5.2.5.3.2.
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
	status = c23_finish("c23-7-10-limits");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
