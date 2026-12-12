/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: postfix increment and decrement.
 *
 * Clauses: 6.3.2.4.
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
	status = c90_finish("c90-6-3-2-4-postfix");

	/* Ends with the status of the checks. */
	return status;
}
