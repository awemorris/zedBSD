/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The descriptors of shared images (share.h) on the POSIX systems: the memory
 * of an image is named by a file descriptor.
 */

#include "gpu/share-fd.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

/*
 * Duplicates a descriptor into one that is closed across an exec; 0 or the
 * system's error.
 */
int
gpu_share_duplicate(
	int descriptor,
	int *duplicate)
{
	int copy;

	/* The copy, at the lowest number that is free. */
	copy = fcntl(descriptor, F_DUPFD_CLOEXEC, 0);
	if (copy < 0)
		return errno;

	/* Succeeded: the caller owns the copy. */
	*duplicate = copy;
	return 0;
}

/*
 * Closes a descriptor of a shared image.
 */
void
gpu_share_discard(
	int descriptor)
{
	/* A descriptor that was never made has nothing to close. */
	if (descriptor < 0)
		return;
	(void)close(descriptor);
}
