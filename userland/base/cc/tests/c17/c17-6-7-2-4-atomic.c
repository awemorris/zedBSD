/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Atomic and <stdatomic.h>.
 *
 * Clauses: 6.7.2.4, 6.2.6.1, 7.17.
 */

#include "c17check.h"

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-2-4-atomic");

	/* Ends with the status of the checks. */
	return status;
}
