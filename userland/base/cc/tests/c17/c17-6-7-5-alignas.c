/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Alignas, _Alignof and <stdalign.h>.
 *
 * Clauses: 6.7.5, 6.5.3.4, 7.15.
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
	status = c17_finish("c17-6-7-5-alignas");

	/* Ends with the status of the checks. */
	return status;
}
