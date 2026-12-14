/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the standard attributes and __has_c_attribute.
 *
 * Clauses: 6.7.13, 6.10.2.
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
	status = c23_finish("c23-6-7-13-attributes");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
