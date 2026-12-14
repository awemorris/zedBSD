/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the element type of u8 string literals and char8_t.
 *
 * Clauses: 6.4.5, 7.30.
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
	status = c23_finish("c23-6-4-5-utf8-strings");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
