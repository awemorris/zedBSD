/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: variadic macros and empty arguments.
 *
 * Clauses: 6.10.3, 6.10.3.1.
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
	status = c99_finish("c99-6-10-3-variadic-macro");

	/* Ends with the status of the checks. */
	return status;
}
