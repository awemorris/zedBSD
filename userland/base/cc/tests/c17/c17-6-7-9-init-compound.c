/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: designated initializers of anonymous members.
 *
 * Clauses: 6.7.9.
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
	status = c17_finish("c17-6-7-9-init-compound");

	/* Ends with the status of the checks. */
	return status;
}
