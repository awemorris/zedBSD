/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: integer division truncating toward zero.
 *
 * Clauses: 6.5.5.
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
	status = c99_finish("c99-6-5-integer-division");

	/* Ends with the status of the checks. */
	return status;
}
