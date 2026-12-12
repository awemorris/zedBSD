/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: keywords and identifiers.
 *
 * Clauses: 6.1.1, 6.1.2.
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
	status = c90_finish("c90-6-1-1-keywords");

	/* Ends with the status of the checks. */
	return status;
}
