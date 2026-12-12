/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: common definitions <stddef.h>.
 *
 * Clauses: 7.1.6.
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
	status = c90_finish("c90-7-1-6-stddef");

	/* Ends with the status of the checks. */
	return status;
}
