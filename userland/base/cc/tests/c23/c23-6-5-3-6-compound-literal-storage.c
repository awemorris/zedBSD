/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: storage-class specifiers of compound literals.
 *
 * Clauses: 6.5.3.6.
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
	status = c23_finish("c23-6-5-3-6-compound-literal-storage");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
