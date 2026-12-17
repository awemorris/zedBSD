/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsblk command: lists the block devices as a tree of whole disks and
 * their partitions, with their sizes, identities and mount points.
 */

#include "userland/base/common/lstable.h"
#include "userland/base/lsblk/collect.h"

#include <stdio.h>
#include <stdlib.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Lists the block devices as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	UNUSED_PARAMETER(argc);
	UNUSED_PARAMETER(argv);

	/* Not implemented yet. */
	fprintf(stderr, "lsblk: not implemented\n");
	return EXIT_FAILURE;
}
