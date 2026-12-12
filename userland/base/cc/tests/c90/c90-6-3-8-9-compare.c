/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: relational and equality operators.
 *
 * Clauses: 6.3.8, 6.3.9.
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
	status = c90_finish("c90-6-3-8-9-compare");

	/* Ends with the status of the checks. */
	return status;
}
