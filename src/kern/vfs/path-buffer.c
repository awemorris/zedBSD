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
 * a caller may take one while it holds a spinlock.  A few buffers given
 * back are kept for the next take: every open and stat takes one or more,
 * and a page-sized block from the small fixed heap, or the whole pages it
 * falls back to, cost more than the rest of a lookup the name cache
 * answers.
 */

#include "kern/path-buffer.h"
#include "kern/kmem.h"
#include "kern/lock.h"

/*
 * How many given-back buffers are kept: about three for each processor
 * that is in a lookup at once, fewer on a machine of little memory.
 */
#if defined(CONFIG_KERN_SMALL_MEMORY) && CONFIG_KERN_SMALL_MEMORY
#define PATH_BUFFER_CACHE_MAX	4U
#else
#define PATH_BUFFER_CACHE_MAX	16U
#endif

/*
 * The kept buffers, the first path_buffer_cache_count of them in use.
 * Both are kept under path_buffer_cache_lock.
 */
static char *path_buffer_cache[PATH_BUFFER_CACHE_MAX];
static unsigned path_buffer_cache_count;

/*
 * Protects the kept buffers.  A leaf: nothing is called while it is held.
 */
static struct spinlock path_buffer_cache_lock = {
	{ 0 }, LOCK_RANK_PATH_BUFFER, "path buffer cache", 0, 0
};

/*
 * Takes one pathname buffer, a kept one when there is one.
 *
 * Returns NULL when the heap has no room.
 */
char *
kern_path_buffer_get(void)
{
	char *buffer;
	unsigned long irq;

	buffer = NULL;

	/* Takes the most recently kept buffer, if any is kept. */
	irq = spin_lock_irqsave(&path_buffer_cache_lock);

	if (path_buffer_cache_count != 0U) {
		path_buffer_cache_count--;
		buffer = path_buffer_cache[path_buffer_cache_count];
		path_buffer_cache[path_buffer_cache_count] = NULL;
	}

	spin_unlock_irqrestore(&path_buffer_cache_lock, irq);

	/* Hands out the kept buffer. */
	if (buffer != NULL)
		return buffer;

	/* Allocates a new buffer, reporting a short heap as NULL. */
	buffer = kern_malloc(KERN_PATH_BUFFER_BYTES);

	/* Reports the new buffer, or none. */
	return buffer;
}

/*
 * Gives a pathname buffer back, keeping it when there is room.
 *
 * A NULL buffer is ignored.
 */
void
kern_path_buffer_put(
	char *buffer)
{
	unsigned long irq;

	/* Ignores a missing buffer, which a failed get leaves behind. */
	if (buffer == NULL)
		return;

	/* Keeps the buffer for the next take when the cache has room. */
	irq = spin_lock_irqsave(&path_buffer_cache_lock);

	if (path_buffer_cache_count < PATH_BUFFER_CACHE_MAX) {
		path_buffer_cache[path_buffer_cache_count] = buffer;
		path_buffer_cache_count++;
		buffer = NULL;
	}

	spin_unlock_irqrestore(&path_buffer_cache_lock, irq);

	/* A kept buffer is not freed. */
	if (buffer == NULL)
		return;

	/* Returns the buffer the cache had no room for to the heap. */
	kern_free(buffer);
}
