/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Taking an open file description when the table is full.
 *
 * Only the decision lives here, so that a host test can check it without a
 * kernel: a full table first asks the page cache to give back one of the
 * file handles it keeps open, and tries again.
 */

#ifndef KERN_FILE_ALLOC_RETRY_H
#define KERN_FILE_ALLOC_RETRY_H

#include <stddef.h>

struct file;
struct mount;

/*
 * Takes a file description, giving back cached ones to make room.
 *
 * alloc takes a description, or reports NULL when the table is full.  evict
 * gives back one idle handle of the page cache and reports nonzero when it
 * did, or zero when none could be given; it may be NULL when the page cache
 * is not part of the kernel.  Up to limit handles are given back, one at a
 * time, each followed by a new attempt.  Reports the description, or NULL when
 * the table stays full.
 */
static inline struct file *
file_alloc_retry(
	struct file *(*alloc)(void),
	int (*evict)(struct mount *),
	unsigned limit)
{
	struct file *file;
	unsigned evicted;
	int gave_back;

	/* Takes a description from the table as it is. */
	file = alloc();
	if (file != NULL)
		return file;

	/* Without a page cache nothing can be given back. */
	if (evict == NULL)
		return NULL;

	/* Gives back one cached handle at a time and tries again. */
	for (evicted = 0;
	     evicted < limit;
	     evicted++) {
		gave_back = evict(NULL);
		if (gave_back == 0)
			break;

		file = alloc();
		if (file != NULL)
			return file;
	}

	/* Reports that the table stays full. */
	return NULL;
}

#endif
