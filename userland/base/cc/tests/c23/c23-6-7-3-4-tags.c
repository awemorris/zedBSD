/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: redeclared tags and tag compatibility across scopes.
 *
 * Clauses: 6.7.3.4, 6.2.7.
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
	status = c23_finish("c23-6-7-3-4-tags");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
