/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsmem command: shows the memory the system runs on, as ranges when
 * they are known and as totals.
 */

#include "userland/base/common/lstable.h"

#include <stdio.h>
#include <stdlib.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Shows the memory as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	UNUSED_PARAMETER(argc);
	UNUSED_PARAMETER(argv);

	/* Not implemented yet. */
	fprintf(stderr, "lsmem: not implemented\n");
	return EXIT_FAILURE;
}
