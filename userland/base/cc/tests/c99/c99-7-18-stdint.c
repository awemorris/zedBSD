/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: <stdint.h> and <inttypes.h>.
 *
 * Clauses: 7.18, 7.8.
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
	status = c99_finish("c99-7-18-stdint");

	/* Ends with the status of the checks. */
	return status;
}
