/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C99 conformance: long long and the integer conversion rank.
 *
 * Clauses: 6.2.5, 6.4.4.1, 6.3.1.1.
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
	status = c99_finish("c99-6-2-5-longlong");

	/* Ends with the status of the checks. */
	return status;
}
