/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: structure and union members.
 *
 * Clauses: 6.3.2.3.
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
	status = c90_finish("c90-6-3-2-3-members");

	/* Ends with the status of the checks. */
	return status;
}
