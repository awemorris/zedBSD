/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lscpu command: shows the processors' architecture, identity,
 * topology, rates, flags and caches.
 */

#include "userland/base/common/lstable.h"
#include "userland/base/lscpu/lscpu.h"
#include "userland/base/lscpu/x86-cpuid.h"

#include <stdio.h>
#include <stdlib.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Shows the processors as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	UNUSED_PARAMETER(argc);
	UNUSED_PARAMETER(argv);

	/* Not implemented yet. */
	fprintf(stderr, "lscpu: not implemented\n");
	return EXIT_FAILURE;
}
