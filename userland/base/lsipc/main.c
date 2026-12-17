/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsipc command: shows the limits and the use of the System V IPC
 * facilities, their objects, and the POSIX shared memory objects and
 * named semaphores.
 */

#include "userland/base/common/lstable.h"
#include "userland/base/lsipc/lsipc.h"

#include <stdio.h>
#include <stdlib.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Shows the IPC facilities as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	UNUSED_PARAMETER(argc);
	UNUSED_PARAMETER(argv);

	/* Not implemented yet. */
	fprintf(stderr, "lsipc: not implemented\n");
	return EXIT_FAILURE;
}
