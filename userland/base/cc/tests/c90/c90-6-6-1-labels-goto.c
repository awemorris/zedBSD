/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: labeled statements and goto.
 *
 * Clauses: 6.6.1, 6.6.6.1.
 */

#include "c90check.h"

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-6-1-labels-goto");

	/* Ends with the status of the checks. */
	return status;
}
