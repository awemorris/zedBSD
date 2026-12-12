/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: u8, u and U literals and <uchar.h>.
 *
 * Clauses: 6.4.5, 6.4.4.4, 7.28.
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
	status = c17_finish("c17-6-4-5-utf-strings");

	/* Ends with the status of the checks. */
	return status;
}
