/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: _Bool and <stdbool.h>.
 *
 * Clauses: 6.2.5, 6.3.1.2, 7.16.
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
	status = c99_finish("c99-6-2-5-bool");

	/* Ends with the status of the checks. */
	return status;
}
