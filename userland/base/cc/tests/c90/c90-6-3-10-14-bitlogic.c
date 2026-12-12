/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: bitwise and logical operators.
 *
 * Clauses: 6.3.10, 6.3.11, 6.3.12, 6.3.13, 6.3.14.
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
	status = c90_finish("c90-6-3-10-14-bitlogic");

	/* Ends with the status of the checks. */
	return status;
}
