/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the bit-precise integer types _BitInt(N).
 *
 * Clauses: 6.7.3.1, 6.2.5, 6.3.1.1, 6.4.4.2.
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
	status = c23_finish("c23-6-7-3-1-bitint");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
