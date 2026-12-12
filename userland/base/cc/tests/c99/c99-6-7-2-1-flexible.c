/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: flexible array members.
 *
 * Clauses: 6.7.2.1.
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
	status = c99_finish("c99-6-7-2-1-flexible");

	/* Ends with the status of the checks. */
	return status;
}
