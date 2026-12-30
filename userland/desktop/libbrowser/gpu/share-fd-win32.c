/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The descriptors of shared images (share.h) on Windows: there are none.  A
 * Windows device offers no file descriptor of its memory, so the maker of
 * shared images reports that they cannot be shared and nothing comes to
 * hold a descriptor.
 */

#include "gpu/share-fd.h"

#include <errno.h>

/*
 * Refuses to duplicate a descriptor; ENOTSUP.
 */
int
gpu_share_duplicate(
	int descriptor,
	int *duplicate)
{
	/* No descriptor of memory exists here. */
	(void)descriptor;
	*duplicate = -1;
	return ENOTSUP;
}

/*
 * Passes over a descriptor: none was ever made.
 */
void
gpu_share_discard(
	int descriptor)
{
	(void)descriptor;
}
