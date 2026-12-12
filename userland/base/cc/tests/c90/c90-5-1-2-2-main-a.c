/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the hosted environment: main's arguments and status (first unit).
 *
 * Clauses: 5.1.2.2, 6.7.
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
	status = c90_finish("c90-5-1-2-2-main-a");

	/* Ends with the status of the checks. */
	return status;
}
