/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scratch buffers for pathnames.
 *
 * A pathname may be as long as the kernel's limit, which is too large to
 * keep several of on a kernel stack.  A system call or a pathname lookup
 * takes a buffer here for each pathname it holds and gives it back before
 * it returns.
 */

#ifndef KERN_KERN_PATH_BUFFER_H
#define KERN_KERN_PATH_BUFFER_H

#include "kern/namei.h"

/* The bytes of one buffer: the longest pathname with its terminating NUL. */
#define KERN_PATH_BUFFER_BYTES	KERN_PATH_MAX

/*
 * Takes one buffer of KERN_PATH_BUFFER_BYTES bytes, its contents
 * undefined.
 *
 * Never sleeps and takes no lock the caller could hold, so it may be
 * called with a spinlock held.  Returns NULL when memory is short; the
 * caller fails its operation with ENOMEM.
 */
char *
kern_path_buffer_get(void);

/*
 * Gives back a buffer kern_path_buffer_get() returned.  NULL is ignored.
 * The buffer must not be used afterwards.
 */
void
kern_path_buffer_put(
	char *buffer);

#endif
