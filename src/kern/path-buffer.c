/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scratch buffers for pathnames.
 *
 * A buffer is one allocation from the kernel heap, which never sleeps, so
 * a caller may take one while it holds a spinlock.
 */

#include "kern/path-buffer.h"
#include "kern/kmem.h"

/*
 * Takes one pathname buffer from the kernel heap.
 *
 * Returns NULL when the heap has no room.
 */
char *
kern_path_buffer_get(void)
{
	/* Allocates the buffer, reporting a short heap as NULL. */
	return kern_malloc(KERN_PATH_BUFFER_BYTES);
}

/*
 * Gives a pathname buffer back to the kernel heap.
 *
 * A NULL buffer is ignored.
 */
void
kern_path_buffer_put(
	char *buffer)
{
	/* Ignores a missing buffer, which a failed get leaves behind. */
	if (buffer == NULL)
		return;

	/* Returns the buffer to the heap. */
	kern_free(buffer);
}
