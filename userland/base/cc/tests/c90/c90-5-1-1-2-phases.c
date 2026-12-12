/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: translation phases, line splicing, comments and trigraphs.
 *
 * Clauses: 5.1.1.2, 5.2.1.1.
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
	status = c90_finish("c90-5-1-1-2-phases");

	/* Ends with the status of the checks. */
	return status;
}
