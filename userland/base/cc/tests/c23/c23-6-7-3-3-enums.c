/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: enumerations with a fixed underlying type and values beyond int.
 *
 * Clauses: 6.7.3.3.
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
	status = c23_finish("c23-6-7-3-3-enums");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
