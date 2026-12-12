/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: linkages of identifiers (second unit).
 *
 * Clauses: 6.1.2.2.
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
	status = c90_finish("c90-6-1-2-2-linkage-b");

	/* Ends with the status of the checks. */
	return status;
}
