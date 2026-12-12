/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: generic selection.
 *
 * Clauses: 6.5.1.1.
 */

#include "c17check.h"

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-5-1-1-generic");

	/* Ends with the status of the checks. */
	return status;
}
