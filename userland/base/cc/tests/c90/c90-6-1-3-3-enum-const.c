/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: enumeration constants.
 *
 * Clauses: 6.1.3.3, 6.5.2.2.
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
	status = c90_finish("c90-6-1-3-3-enum-const");

	/* Ends with the status of the checks. */
	return status;
}
