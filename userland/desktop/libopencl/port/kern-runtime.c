/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Userland C-library implementations of the kernel allocation and memory
 * copy routines referenced by the shared GPU compiler sources.
 */

#define KERN_KCRT_NO_STANDARD_NAMES

#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <stdlib.h>
#include <string.h>

/*
 * Allocates an uninitialized block from the C library heap.
 *
 * Matches the <kern/kmem.h> allocation contract for the shared GPU compiler
 * modules linked into libOpenCL.
 */
void *
kern_malloc(
	size_t size)
{
	void *block;

	/* Reserves the requested number of bytes from the C library heap. */
	block = malloc(size);
	if (block == NULL)
		return NULL;

	/* Succeeded: returns the newly allocated block. */
	return block;
}

/*
 * Allocates a zero-initialized array from the C library heap.
 *
 * Matches the <kern/kmem.h> allocation contract for the shared GPU compiler
 * modules linked into libOpenCL.
 */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *block;

	/* Reserves and clears the requested array from the C library heap. */
	block = calloc(count, size);
	if (block == NULL)
		return NULL;

	/* Succeeded: returns the zero-initialized block. */
	return block;
}

/*
 * Releases a heap block obtained from kern_malloc() or kern_calloc().
 *
 * Passing NULL is a no-op, matching standard free().
 */
void
kern_free(
	void *pointer)
{
	/* Ignores a null pointer safely. */
	if (pointer == NULL)
		return;

	/* Returns the block to the C library heap. */
	free(pointer);
}

#if defined(__ZEDBSD__) || defined(KERN_KCRT_NATIVE)

/*
 * Copies non-overlapping bytes using the C library memcpy().
 *
 * Defined when <kern/kcrt.h> declares external runtime symbols instead of
 * host inline wrappers.
 */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	void *copied;

	/* Avoids passing zero length to memcpy() with possibly null pointers. */
	if (count == 0)
		return destination;

	/* Copies the requested range into destination. */
	copied = memcpy(destination, source, count);

	/* Succeeded: returns the destination pointer. */
	return copied;
}

/*
 * Copies possibly overlapping bytes using the C library memmove().
 *
 * Defined when <kern/kcrt.h> declares external runtime symbols instead of
 * host inline wrappers.
 */
void *
kern_memmove(
	void *destination,
	const void *source,
	size_t count)
{
	void *moved;

	/* Avoids passing zero length to memmove() with possibly null pointers. */
	if (count == 0)
		return destination;

	/* Moves the requested range safely across overlapping buffers. */
	moved = memmove(destination, source, count);

	/* Succeeded: returns the destination pointer. */
	return moved;
}

/*
 * Fills a byte range using the C library memset().
 *
 * Defined when <kern/kcrt.h> declares external runtime symbols instead of
 * host inline wrappers.
 */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	void *filled;

	/* Avoids passing zero length to memset() with a possibly null pointer. */
	if (count == 0)
		return destination;

	/* Fills destination with the requested byte value. */
	filled = memset(destination, value, count);

	/* Succeeded: returns the destination pointer. */
	return filled;
}

#endif
