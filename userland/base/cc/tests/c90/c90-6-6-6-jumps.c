/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: continue, break and return.
 *
 * Clauses: 6.6.6.2, 6.6.6.3, 6.6.6.4.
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
	status = c90_finish("c90-6-6-6-jumps");

	/* Ends with the status of the checks. */
	return status;
}
