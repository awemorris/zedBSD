/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: hexadecimal floating constants.
 *
 * Clauses: 6.4.4.2.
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
	status = c99_finish("c99-6-4-4-2-hexfloat");

	/* Ends with the status of the checks. */
	return status;
}
