/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C23 conformance: the u8 character constants and the u and U character constants.
 *
 * Clauses: 6.4.4.5.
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
	status = c23_finish("c23-6-4-4-5-utf8-char");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
