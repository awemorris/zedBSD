/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the limits of <limits.h> and <float.h>.
 *
 * Clauses: 5.2.4.2.1, 5.2.4.2.2.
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
	status = c90_finish("c90-5-2-4-limits");

	/* Ends with the status of the checks. */
	return status;
}
