/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the pragma and null directives.
 *
 * Clauses: 6.8.6, 6.8.7.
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
	status = c90_finish("c90-6-8-6-pragma");

	/* Ends with the status of the checks. */
	return status;
}
