/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: operators and punctuators.
 *
 * Clauses: 6.1.5, 6.1.6.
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
	status = c90_finish("c90-6-1-5-6-punct");

	/* Ends with the status of the checks. */
	return status;
}
