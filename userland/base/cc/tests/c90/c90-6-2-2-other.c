/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: lvalues, void and pointers.
 *
 * Clauses: 6.2.2.1, 6.2.2.2, 6.2.2.3.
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
	status = c90_finish("c90-6-2-2-other");

	/* Ends with the status of the checks. */
	return status;
}
