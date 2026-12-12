/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the character set and character display semantics.
 *
 * Clauses: 5.2.1, 5.2.2.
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
	status = c90_finish("c90-5-2-1-charset");

	/* Ends with the status of the checks. */
	return status;
}
