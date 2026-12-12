/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: mixed declarations and code, for declarations.
 *
 * Clauses: 6.8.2, 6.8.5.
 */

#include "c99check.h"

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Reports the checks of this program. */
	status = c99_finish("c99-6-8-2-mixed-decl");

	/* Ends with the status of the checks. */
	return status;
}
