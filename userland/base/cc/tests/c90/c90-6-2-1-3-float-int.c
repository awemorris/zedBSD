/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: floating and integral conversions.
 *
 * Clauses: 6.2.1.3, 6.2.1.4.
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
	status = c90_finish("c90-6-2-1-3-float-int");

	/* Ends with the status of the checks. */
	return status;
}
