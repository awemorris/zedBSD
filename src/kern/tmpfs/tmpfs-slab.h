/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The slab that packs tmpfs nodes and directory entries into pages.
 *
 * A tmpfs file costs an inode with its node and a directory entry.  Taken
 * one by one from the kernel heap they fill its fixed area and then each
 * take a whole physical page, so a file cost about twelve KiB.  A cache
 * here hands out objects of one size from pages that hold several of them,
 * with the free slots of each page in a mask (kern/buf-slab.h), so a file
 * costs about one KiB.
 */

#ifndef KERN_TMPFS_SLAB_H
#define KERN_TMPFS_SLAB_H

#include "kern/buf-slab.h"
#include "kern/lock.h"
#include <stddef.h>

/*
 * The objects of one size, in pages of slots.
 *
 * One cache stands for one kind of object (the tmpfs inode, the directory
 * entry).  It lives as long as the kernel: the pages come and go with the
 * demand, but the cache itself is never torn down.  The lock protects the
 * index and the page count; it is a leaf, taken for a few steps and never
 * held across a call out of the cache.  object_size, header_size and slots
 * are fixed by tmpfs_slab_init() and read without the lock afterwards.
 */
struct tmpfs_slab_cache {
	struct buf_slab_index index;
	struct spinlock lock;
	const char *name;
	size_t object_size;
	size_t header_size;
	unsigned slots;
	unsigned pages;
};

int
tmpfs_slab_init(
	struct tmpfs_slab_cache *cache,
	size_t object_size,
	const char *name);

void *
tmpfs_slab_alloc(
	struct tmpfs_slab_cache *cache);

void
tmpfs_slab_free(
	struct tmpfs_slab_cache *cache,
	void *object);

size_t
tmpfs_slab_object_cost(
	const struct tmpfs_slab_cache *cache);

unsigned
tmpfs_slab_page_count(
	struct tmpfs_slab_cache *cache);

#endif
